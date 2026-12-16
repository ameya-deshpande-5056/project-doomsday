#include "kb_embed.hpp"
#include "sha256.hpp"
#include "util.hpp"

#include "llama.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

namespace dd {

namespace {

std::once_flag g_embed_backend_once;

void embed_quiet_log(ggml_log_level level, const char* text, void*) {
    if (level >= GGML_LOG_LEVEL_ERROR && text) std::fputs(text, stderr);
}

uint64_t fnv1a(const std::string& s, uint64_t seed) {
    uint64_t h = seed ? seed : 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

class HashEmbedder : public Embedder {
public:
    explicit HashEmbedder(int dims) {
        if (dims < 16) dims = 16;
        profile_.type = "builtin-hash";
        profile_.name = "builtin-hash-v1";
        profile_.version = "1";
        profile_.dims = dims;
        profile_.normalization = "l2";
    }
    const EmbedderProfile& profile() const override { return profile_; }
    bool embed(const std::vector<std::string>& texts, std::vector<std::vector<float>>& out,
               std::string* err) const override {
        out.clear();
        out.reserve(texts.size());
        const int dims = profile_.dims;
        for (const auto& text : texts) {
            std::vector<float> v(static_cast<size_t>(dims), 0.0f);
            auto words = kb_embed_query_tokens(text);
            std::map<std::string, int> tf;
            for (const auto& w : words) tf[w]++;
            for (const auto& w : words) {
                if (w.empty()) continue;
                double weight = 1.0 + std::log(static_cast<double>(tf[w]));
                uint64_t h1 = fnv1a(w, 0);
                uint64_t h2 = fnv1a(w, 0x9e3779b97f4a7c15ull);
                int idx1 = static_cast<int>(h1 % static_cast<uint64_t>(dims));
                int idx2 = static_cast<int>(h2 % static_cast<uint64_t>(dims));
                float sign1 = (h1 >> 32) & 1 ? -1.0f : 1.0f;
                float sign2 = (h2 >> 32) & 1 ? -1.0f : 1.0f;
                v[static_cast<size_t>(idx1)] += static_cast<float>(weight) * sign1;
                v[static_cast<size_t>(idx2)] += static_cast<float>(weight) * sign2;
            }
            if (words.empty()) {
                // Deterministic tiny vector for empty text.
                v[0] = 1.0f;
            }
            kb_l2_normalize(v);
            out.push_back(std::move(v));
        }
        (void)err;
        return true;
    }

private:
    EmbedderProfile profile_;
};

class GgufEmbedder : public Embedder {
public:
    explicit GgufEmbedder(const EmbedderProfile& p) : profile_(p) {}
    ~GgufEmbedder() override {
        if (ctx_) llama_free(ctx_);
        if (model_) llama_model_free(model_);
    }

    bool load(std::string* err) {
        std::call_once(g_embed_backend_once, []() {
            llama_log_set(embed_quiet_log, nullptr);
            llama_backend_init();
        });
        if (profile_.model_path.empty()) {
            if (err) *err = "embedding model path is empty";
            return false;
        }
        if (!file_exists(profile_.model_path)) {
            if (err) *err = "embedding model not available: " + profile_.model_path;
            return false;
        }
        llama_model_params mp = llama_model_default_params();
        mp.n_gpu_layers = 0;
        mp.check_tensors = false;
        model_ = llama_model_load_from_file(profile_.model_path.c_str(), mp);
        if (!model_) {
            if (err) *err = "failed to load embedding model: " + profile_.model_path;
            return false;
        }
        int n_embd_out = llama_model_n_embd_out(model_);
        if (n_embd_out <= 0) n_embd_out = llama_model_n_embd(model_);
        profile_.dims = n_embd_out;
        profile_.type = "gguf";
        profile_.normalization = "l2";
        llama_context_params cp = llama_context_default_params();
        cp.n_ctx = 512;
        cp.n_batch = 512;
        cp.n_ubatch = 512;
        cp.n_seq_max = 1;
        cp.embeddings = true;
        cp.pooling_type = LLAMA_POOLING_TYPE_MEAN;
        cp.n_threads = hardware_threads();
        cp.n_threads_batch = hardware_threads();
        cp.no_perf = true;
        ctx_ = llama_init_from_model(model_, cp);
        if (!ctx_) {
            if (err) *err = "failed to create embedding context";
            return false;
        }
        vocab_ = llama_model_get_vocab(model_);
        dims_ = profile_.dims;
        return true;
    }

    const EmbedderProfile& profile() const override { return profile_; }

    bool embed(const std::vector<std::string>& texts, std::vector<std::vector<float>>& out,
               std::string* err) const override {
        out.clear();
        if (!ctx_ || !vocab_) {
            if (err) *err = "embedding model is not loaded";
            return false;
        }
        for (const auto& text : texts) {
            std::vector<float> vec;
            if (!embed_one(text, vec, err)) return false;
            out.push_back(std::move(vec));
        }
        return true;
    }

private:
    bool embed_one(const std::string& text, std::vector<float>& out, std::string* err) const {
        std::string input = text;
        if (input.empty()) input = " ";
        int32_t n_tok = -llama_tokenize(vocab_, input.c_str(), static_cast<int32_t>(input.size()),
                                        nullptr, 0, true, true);
        if (n_tok <= 0) {
            if (err) *err = "failed to tokenize text for embedding";
            return false;
        }
        std::vector<llama_token> tokens(static_cast<size_t>(n_tok));
        int32_t got = llama_tokenize(vocab_, input.c_str(), static_cast<int32_t>(input.size()),
                                     tokens.data(), n_tok, true, true);
        if (got <= 0) {
            if (err) *err = "failed to tokenize text for embedding";
            return false;
        }
        tokens.resize(static_cast<size_t>(got));
        const size_t max_tokens = 500;
        if (tokens.size() > max_tokens) tokens.resize(max_tokens);
        llama_memory_clear(llama_get_memory(ctx_), true);
        llama_batch_ext* batch = llama_batch_ext_init(ctx_);
        if (!batch) {
            if (err) *err = "failed to allocate embedding batch";
            return false;
        }
        for (size_t i = 0; i < tokens.size(); ++i) {
            int32_t idx = llama_batch_ext_add_token(batch, 0, tokens[i]);
            if (idx < 0) {
                llama_batch_ext_free(batch);
                if (err) *err = "failed to add token to embedding batch";
                return false;
            }
            llama_pos pos = static_cast<llama_pos>(i);
            llama_batch_ext_set_pos(batch, idx, &pos);
            llama_batch_ext_set_output_embd(batch, idx, true);
        }
        int32_t rc = llama_process(ctx_, LLAMA_PROCESS_TYPE_DECODE, batch);
        llama_batch_ext_free(batch);
        if (rc != 0) {
            if (err) *err = "embedding inference failed with code " + std::to_string(rc);
            return false;
        }
        const float* emb = llama_get_embeddings_seq(ctx_, 0);
        if (!emb) emb = llama_get_embeddings_ith(ctx_, static_cast<int32_t>(tokens.size()) - 1);
        if (!emb) {
            if (err) *err = "embedding model returned no vector";
            return false;
        }
        out.assign(emb, emb + dims_);
        kb_l2_normalize(out);
        return true;
    }

    EmbedderProfile profile_;
    llama_model* model_ = nullptr;
    llama_context* ctx_ = nullptr;
    const llama_vocab* vocab_ = nullptr;
    int dims_ = 0;
};

} // namespace

Json EmbedderProfile::to_json() const {
    Json j = Json::object();
    j["type"] = type;
    j["name"] = name;
    j["version"] = version;
    j["model_path"] = model_path;
    j["model_sha256"] = model_sha256;
    j["dims"] = dims;
    j["normalization"] = normalization;
    return j;
}

EmbedderProfile EmbedderProfile::from_json(const Json& j) {
    EmbedderProfile p;
    if (!j.is_object()) return p;
    p.type = j.at("type").as_string(p.type);
    p.name = j.at("name").as_string(p.name);
    p.version = j.at("version").as_string(p.version);
    p.model_path = j.at("model_path").as_string("");
    p.model_sha256 = j.at("model_sha256").as_string("");
    p.dims = j.at("dims").as_int32(p.dims);
    p.normalization = j.at("normalization").as_string(p.normalization);
    return p;
}

std::vector<std::string> kb_embed_query_tokens(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || u >= 0x80) {
            cur.push_back(static_cast<char>(std::tolower(u)));
        } else {
            if (cur.size() >= 2) out.push_back(cur);
            cur.clear();
        }
    }
    if (cur.size() >= 2) out.push_back(cur);
    return out;
}

double kb_cosine(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.empty() || a.size() != b.size()) return 0.0;
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        dot += static_cast<double>(a[i]) * b[i];
        na += static_cast<double>(a[i]) * a[i];
        nb += static_cast<double>(b[i]) * b[i];
    }
    if (na <= 0.0 || nb <= 0.0) return 0.0;
    return dot / (std::sqrt(na) * std::sqrt(nb));
}

void kb_l2_normalize(std::vector<float>& v) {
    double n = 0.0;
    for (float x : v) n += static_cast<double>(x) * x;
    if (n <= 0.0) return;
    float inv = static_cast<float>(1.0 / std::sqrt(n));
    for (float& x : v) x *= inv;
}

std::string kb_vector_to_blob(const std::vector<float>& v) {
    std::string blob(v.size() * sizeof(float), '\0');
    if (!v.empty()) std::memcpy(blob.data(), v.data(), blob.size());
    return blob;
}

std::vector<float> kb_blob_to_vector(const std::string& blob) {
    std::vector<float> v(blob.size() / sizeof(float));
    if (!v.empty()) std::memcpy(v.data(), blob.data(), v.size() * sizeof(float));
    return v;
}

std::unique_ptr<Embedder> make_hash_embedder(int dims) {
    return std::make_unique<HashEmbedder>(dims);
}

std::unique_ptr<Embedder> make_gguf_embedder(const EmbedderProfile& profile, std::string* err) {
    auto e = std::make_unique<GgufEmbedder>(profile);
    if (!e->load(err)) return nullptr;
    return e;
}

std::unique_ptr<Embedder> make_embedder(const EmbedderProfile& profile, std::string* err) {
    if (profile.type == "builtin-hash" || profile.type.empty()) {
        return make_hash_embedder(profile.dims > 0 ? profile.dims : 256);
    }
    if (profile.type == "gguf") return make_gguf_embedder(profile, err);
    if (err) *err = "unknown embedder type: " + profile.type;
    return nullptr;
}

} // namespace dd
