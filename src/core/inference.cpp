#include "inference.hpp"
#include "util.hpp"

#include "llama.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace dd {

namespace {

std::once_flag g_backend_once;

std::string piece_to_string(const llama_vocab* vocab, llama_token token) {
    char buf[256];
    int n = llama_token_to_piece(vocab, token, buf, static_cast<int>(sizeof(buf)), 0, true);
    if (n >= 0) return std::string(buf, static_cast<size_t>(n));
    // Token piece longer than buffer: retry with required length (-n).
    int need = -n;
    if (need <= 0 || need > (1 << 20)) return std::string();
    std::string out(static_cast<size_t>(need), '\0');
    int got = llama_token_to_piece(vocab, token, out.data(), need, 0, true);
    if (got < 0) return std::string();
    out.resize(static_cast<size_t>(got));
    return out;
}

// Holds back incomplete UTF-8 sequences at the end of a piece so streamed text is valid UTF-8.
class Utf8Streamer {
public:
    explicit Utf8Streamer(const std::function<void(const std::string&)>& cb) : cb_(cb) {}

    void feed(const std::string& piece) {
        pending_ += piece;
        size_t i = 0;
        while (i < pending_.size()) {
            unsigned char c = static_cast<unsigned char>(pending_[i]);
            size_t need = 1;
            if ((c & 0x80) == 0) need = 1;
            else if ((c & 0xE0) == 0xC0) need = 2;
            else if ((c & 0xF0) == 0xE0) need = 3;
            else if ((c & 0xF8) == 0xF0) need = 4;
            else need = 1; // invalid byte: pass through
            if (i + need > pending_.size()) break;
            i += need;
        }
        if (i > 0) {
            std::string complete = pending_.substr(0, i);
            pending_.erase(0, i);
            if (cb_) cb_(complete);
        }
    }
    void flush() {
        if (!pending_.empty()) {
            std::string rest;
            rest.swap(pending_);
            if (cb_) cb_(rest);
        }
    }

private:
    const std::function<void(const std::string&)>& cb_;
    std::string pending_;
};

void quiet_log(ggml_log_level level, const char* text, void* /*user_data*/) {
    // Keep stdout clean for streaming. Only warnings and errors go to stderr.
    if (level >= GGML_LOG_LEVEL_WARN && text) {
        std::fputs(text, stderr);
    }
}

} // namespace

std::string llama_runtime_version() {
    return llama_version() ? llama_version() : "unknown";
}

std::string format_chat_prompt(const std::string& tmpl, const std::vector<ChatMessage>& messages, bool& used_template) {
    used_template = false;
    std::vector<llama_chat_message> msgs;
    msgs.reserve(messages.size());
    for (const auto& m : messages) {
        if (m.role == "system" || m.role == "user" || m.role == "assistant") {
            msgs.push_back(llama_chat_message{m.role.c_str(), m.content.c_str()});
        }
    }
    if (!tmpl.empty() && !msgs.empty()) {
        int32_t need = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, nullptr, 0);
        if (need > 0 && need < (1 << 24)) {
            std::vector<char> buf(static_cast<size_t>(need) + 1, '\0');
            int32_t got = llama_chat_apply_template(tmpl.c_str(), msgs.data(), msgs.size(), true, buf.data(), need);
            if (got > 0) {
                used_template = true;
                return std::string(buf.data(), static_cast<size_t>(got));
            }
        }
    }
    // Fallback: ChatML, used by many instruction-tuned models. Works without any model metadata.
    std::string out;
    for (const auto& m : msgs) {
        out += "<|im_start|>";
        out += m.role;
        out += "\n";
        out += m.content;
        out += "<|im_end|>\n";
    }
    out += "<|im_start|>assistant\n";
    return out;
}

struct LlamaEngine::Impl {
    llama_model* model = nullptr;
    llama_context* ctx = nullptr;
    const llama_vocab* vocab = nullptr;
    std::string path;
    uint32_t n_ctx = 0;
    uint32_t train_ctx = 0;
    std::string tmpl;
    bool loaded = false;
};

LlamaEngine::LlamaEngine() : impl_(std::make_unique<Impl>()) {}

LlamaEngine::~LlamaEngine() { unload(); }

bool LlamaEngine::is_loaded() const { return impl_->loaded; }
const std::string& LlamaEngine::model_path() const { return impl_->path; }
uint32_t LlamaEngine::n_ctx() const { return impl_->n_ctx; }
uint32_t LlamaEngine::train_ctx() const { return impl_->train_ctx; }
std::string LlamaEngine::chat_template() const { return impl_->tmpl; }

int LlamaEngine::count_tokens(const std::string& text) const {
    if (!impl_->loaded || !impl_->vocab) return -1;
    int32_t n = -llama_tokenize(impl_->vocab, text.c_str(), static_cast<int32_t>(text.size()), nullptr, 0, true, true);
    return n > 0 ? static_cast<int>(n) : 0;
}

void LlamaEngine::unload() {
    if (impl_->ctx) {
        llama_free(impl_->ctx);
        impl_->ctx = nullptr;
    }
    if (impl_->model) {
        llama_model_free(impl_->model);
        impl_->model = nullptr;
    }
    impl_->vocab = nullptr;
    impl_->loaded = false;
    impl_->n_ctx = 0;
    impl_->train_ctx = 0;
    impl_->path.clear();
    impl_->tmpl.clear();
}

bool LlamaEngine::load(const std::string& model_path, const LoadOptions& opts, std::string* err) {
    unload();
    std::call_once(g_backend_once, []() {
        llama_log_set(quiet_log, nullptr);
        llama_backend_init();
    });

    llama_model_params mp = llama_model_default_params();
    mp.n_gpu_layers = opts.gpu_layers;
    mp.check_tensors = false;

    llama_model* model = llama_model_load_from_file(model_path.c_str(), mp);
    if (!model) {
        if (err) *err = "failed to load model: " + model_path + " (unsupported architecture, corrupt file, or not enough memory)";
        return false;
    }

    const llama_vocab* vocab = llama_model_get_vocab(model);
    uint32_t train = static_cast<uint32_t>(std::max(0, llama_model_n_ctx_train(model)));
    uint32_t want = opts.n_ctx;
    if (want == 0) want = train > 0 ? std::min<uint32_t>(train, 8192) : 2048;

    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = want;
    uint32_t batch = std::min<uint32_t>(want, 512);
    if (batch == 0) batch = 1;
    cp.n_batch = batch;
    cp.n_ubatch = batch;
    int threads = opts.threads > 0 ? opts.threads : hardware_threads();
    cp.n_threads = threads;
    cp.n_threads_batch = threads;
    cp.no_perf = true;

    llama_context* ctx = llama_init_from_model(model, cp);
    if (!ctx) {
        llama_model_free(model);
        if (err) {
            *err = "failed to create context for " + model_path + " with n_ctx=" + std::to_string(want) +
                   " (try a smaller context or fewer threads; memory may be insufficient)";
        }
        return false;
    }

    impl_->model = model;
    impl_->ctx = ctx;
    impl_->vocab = vocab;
    impl_->path = model_path;
    impl_->n_ctx = llama_n_ctx(ctx);
    impl_->train_ctx = train;
    const char* t = llama_model_chat_template(model, nullptr);
    impl_->tmpl = t ? t : "";
    impl_->loaded = true;
    return true;
}

GenerateOutput LlamaEngine::generate(const std::string& prompt, const GenParams& params,
                                     const std::function<void(const std::string&)>& on_piece,
                                     const std::atomic<bool>* cancel) {
    GenerateOutput out;
    if (!impl_->loaded || !impl_->ctx || !impl_->vocab) {
        out.error = "no model is loaded";
        return out;
    }
    const auto t_start = std::chrono::steady_clock::now();
    llama_context* ctx = impl_->ctx;
    const llama_vocab* vocab = impl_->vocab;

    // Tokenize the prompt.
    int32_t n_prompt = -llama_tokenize(vocab, prompt.c_str(), static_cast<int32_t>(prompt.size()), nullptr, 0, true, true);
    if (n_prompt <= 0) {
        out.error = "failed to tokenize prompt or prompt is empty";
        return out;
    }
    std::vector<llama_token> tokens(static_cast<size_t>(n_prompt));
    int32_t got = llama_tokenize(vocab, prompt.c_str(), static_cast<int32_t>(prompt.size()), tokens.data(), n_prompt, true, true);
    if (got < 0) {
        out.error = "failed to tokenize prompt";
        return out;
    }
    tokens.resize(static_cast<size_t>(got));
    out.prompt_tokens = static_cast<int>(tokens.size());
    const uint32_t n_ctx = impl_->n_ctx;
    if (static_cast<uint32_t>(tokens.size()) >= n_ctx) {
        out.context_exhausted = true;
        out.error = "prompt is too long: " + std::to_string(tokens.size()) + " tokens, context limit is " +
                    std::to_string(n_ctx) + " tokens (raise n_ctx or shorten the conversation)";
        return out;
    }

    const uint32_t n_batch = std::max<uint32_t>(1, std::min<uint32_t>(n_ctx, 512));

    // Build sampler chain.
    llama_sampler_chain_params sp = llama_sampler_chain_default_params();
    sp.no_perf = true;
    llama_sampler* smpl = llama_sampler_chain_init(sp);
    const int32_t n_vocab = llama_vocab_n_tokens(vocab);
    if (params.repeat_penalty > 1.0 && params.repeat_last_n > 0) {
        llama_sampler_chain_add(smpl, llama_sampler_init_penalties(n_vocab, params.repeat_last_n, params.repeat_penalty, 0.0f, 0.0f));
    }
    const bool greedy = params.temperature <= 0.0;
    if (greedy) {
        llama_sampler_chain_add(smpl, llama_sampler_init_greedy());
    } else {
        if (params.top_k > 0) llama_sampler_chain_add(smpl, llama_sampler_init_top_k(params.top_k));
        if (params.top_p > 0.0 && params.top_p < 1.0) llama_sampler_chain_add(smpl, llama_sampler_init_top_p(static_cast<float>(params.top_p), 1));
        if (params.min_p > 0.0) llama_sampler_chain_add(smpl, llama_sampler_init_min_p(static_cast<float>(params.min_p), 1));
        llama_sampler_chain_add(smpl, llama_sampler_init_temp(static_cast<float>(params.temperature)));
        llama_sampler_chain_add(smpl, llama_sampler_init_dist(params.seed));
    }

    // Context abort callback, used for cancellation during prompt processing.
    llama_memory_clear(llama_get_memory(ctx), true);
    llama_set_abort_callback(ctx, [](void* data) -> bool {
        const std::atomic<bool>* c = static_cast<const std::atomic<bool>*>(data);
        return c != nullptr && c->load();
    }, const_cast<std::atomic<bool>*>(cancel));

    struct BatchGuard {
        llama_batch_ext* b;
        ~BatchGuard() { if (b) llama_batch_ext_free(b); }
    } batch_guard{llama_batch_ext_init(ctx)};
    if (!batch_guard.b) {
        llama_sampler_free(smpl);
        out.error = "failed to allocate batch";
        return out;
    }

    auto is_cancelled = [&]() { return cancel != nullptr && cancel->load(); };

    // Process the prompt in chunks.
    int32_t n_past = 0;
    const int32_t n_total = static_cast<int32_t>(tokens.size());
    while (n_past < n_total) {
        if (is_cancelled()) {
            out.cancelled = true;
            out.error = "cancelled";
            llama_sampler_free(smpl);
            out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
            return out;
        }
        int32_t chunk = std::min<int32_t>(static_cast<int32_t>(n_batch), n_total - n_past);
        llama_batch_ext_clear(batch_guard.b);
        for (int32_t i = 0; i < chunk; ++i) {
            int32_t idx = llama_batch_ext_add_token(batch_guard.b, 0, tokens[static_cast<size_t>(n_past + i)]);
            if (idx < 0) {
                llama_sampler_free(smpl);
                out.error = "failed to add token to batch";
                return out;
            }
            llama_pos pos = n_past + i;
            llama_batch_ext_set_pos(batch_guard.b, idx, &pos);
            if (n_past + i == n_total - 1) llama_batch_ext_set_output_logits(batch_guard.b, idx, true);
        }
        int32_t rc = llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch_guard.b);
        if (rc != 0) {
            llama_sampler_free(smpl);
            if (rc == 2 || is_cancelled()) {
                out.cancelled = true;
                out.error = "cancelled";
            } else if (rc == 1) {
                out.context_exhausted = true;
                out.error = "context is full: could not fit the prompt batch (reduce context or prompt size)";
            } else {
                out.error = "llama_process failed with code " + std::to_string(rc);
            }
            return out;
        }
        n_past += chunk;
    }

    Utf8Streamer streamer(on_piece);
    int generated = 0;
    int32_t n_generated_pos = n_total;
    while (params.max_tokens <= 0 || generated < params.max_tokens) {
        if (is_cancelled()) {
            out.cancelled = true;
            break;
        }
        llama_token token = llama_sampler_sample(smpl, ctx, -1);
        if (token == LLAMA_TOKEN_NULL || llama_vocab_is_eog(vocab, token)) break;

        std::string piece = piece_to_string(vocab, token);
        if (!piece.empty()) {
            out.text += piece;
            streamer.feed(piece);
        }
        ++generated;

        if (params.max_tokens > 0 && generated >= params.max_tokens) break;
        if (static_cast<uint32_t>(n_generated_pos) >= n_ctx) {
            out.context_exhausted = true;
            break;
        }

        llama_batch_ext_clear(batch_guard.b);
        int32_t idx = llama_batch_ext_add_token(batch_guard.b, 0, token);
        llama_pos pos = n_generated_pos++;
        llama_batch_ext_set_pos(batch_guard.b, idx, &pos);
        llama_batch_ext_set_output_logits(batch_guard.b, idx, true);
        int32_t rc = llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch_guard.b);
        if (rc != 0) {
            if (rc == 2 || is_cancelled()) {
                out.cancelled = true;
            } else {
                if (rc == 1) out.context_exhausted = true;
                out.error = "decoding failed with code " + std::to_string(rc);
            }
            break;
        }
    }
    streamer.flush();
    llama_sampler_free(smpl);

    out.generated_tokens = generated;
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
    if (out.seconds > 0) out.tokens_per_second = generated / out.seconds;
    out.ok = out.error.empty() || out.cancelled;
    return out;
}

namespace {
std::string build_prompt_text(bool use_template, const std::string& tmpl, const std::string& system,
                              const std::vector<ChatMessage>& history, const std::string& user_text, bool& used) {
    used = false;
    if (!use_template) return user_text;
    std::vector<ChatMessage> msgs;
    if (!system.empty()) msgs.push_back(ChatMessage{"system", system, ""});
    for (const auto& m : history) msgs.push_back(m);
    msgs.push_back(ChatMessage{"user", user_text, ""});
    return format_chat_prompt(tmpl, msgs, used);
}

std::string normalize_context_strategy(const std::string& s) {
    std::string v = to_lower(trim(s));
    if (v == "new" || v == "new-conversation") return "new_conversation";
    if (v == "compact" || v == "omit_older" || v == "omit-older" || v == "omit_older_messages" ||
        v == "drop_older" || v == "truncate")
        return "omit_older";
    if (v == "stop" || v == "omit_older" || v == "new_conversation") return v;
    return "stop";
}
}

bool prepare_prompt_with_context_strategy(
    LlamaEngine& engine, const std::string& tmpl, bool use_chat_template,
    const std::string& system_prompt, const std::vector<ChatMessage>& history,
    const std::string& user_text, const std::string& strategy_in,
    bool& used_template, std::string& full_prompt, std::string& report,
    bool& started_new_conversation, std::string& error) {
    started_new_conversation = false;
    bool used = false;
    full_prompt = build_prompt_text(use_chat_template, tmpl, system_prompt, history, user_text, used);
    used_template = used;
    int tokens = engine.count_tokens(full_prompt);
    uint32_t limit = engine.n_ctx();
    if (tokens >= 0 && static_cast<uint32_t>(tokens) < limit) return true;

    std::string strategy = normalize_context_strategy(strategy_in);
    auto exhausted_msg = [&](const std::string& detail) {
        return "context exhausted: prompt " + std::to_string(tokens) + " tokens, context limit is " +
               std::to_string(limit) + " tokens; strategy=" + strategy + "; " + detail;
    };
    if (strategy == "stop") {
        error = exhausted_msg("stopped without changing the conversation history");
        return false;
    }
    if (strategy == "omit_older") {
        for (size_t drop = 1; drop <= history.size(); ++drop) {
            std::vector<ChatMessage> sub(history.begin() + static_cast<std::ptrdiff_t>(drop), history.end());
            bool u2 = false;
            std::string p2 = build_prompt_text(use_chat_template, tmpl, system_prompt, sub, user_text, u2);
            int t2 = engine.count_tokens(p2);
            if (t2 >= 0 && static_cast<uint32_t>(t2) < limit) {
                full_prompt = p2;
                used_template = u2;
                report = "[context: omitted " + std::to_string(drop) +
                         " oldest stored message(s) from the model input only; conversation history is unchanged]";
                return true;
            }
        }
        bool u2 = false;
        std::string p2 = build_prompt_text(use_chat_template, tmpl, system_prompt, {}, user_text, u2);
        int t2 = engine.count_tokens(p2);
        error = exhausted_msg("even with all older history omitted the current prompt is " + std::to_string(t2) +
                              " tokens; raise n_ctx or shorten the current message");
        return false;
    }
    if (strategy == "new_conversation") {
        bool u2 = false;
        std::string p2 = build_prompt_text(use_chat_template, tmpl, system_prompt, {}, user_text, u2);
        int t2 = engine.count_tokens(p2);
        if (t2 >= 0 && static_cast<uint32_t>(t2) < limit) {
            full_prompt = p2;
            used_template = u2;
            started_new_conversation = true;
            report = "[context: started a new conversation for this request; the previous conversation remains saved and unchanged]";
            return true;
        }
        error = exhausted_msg("even a new conversation prompt is " + std::to_string(t2) +
                              " tokens; raise n_ctx or shorten the current message");
        return false;
    }
    error = exhausted_msg("unknown context strategy");
    return false;
}

} // namespace dd
