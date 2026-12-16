// PROJECT DOOMSDAY - independent CLI. Does not depend on Qt or the GUI.
#include "../core/config.hpp"
#include "../core/conversation.hpp"
#include "../core/diagnostics.hpp"
#include "../core/gguf.hpp"
#include "../core/inference.hpp"
#include "../core/json.hpp"
#include "../core/knowledge.hpp"
#include "../core/kb_acquire.hpp"
#include "../core/kb_embed.hpp"
#include "../core/kb_rag.hpp"
#include "../core/kb_retrieve.hpp"
#include "../core/kb_store.hpp"
#include "../core/network_guard.hpp"
#include "../core/registry.hpp"
#include "../core/sha256.hpp"
#include "../core/util.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#if !defined(_WIN32)
#include <unistd.h>
#else
#include <io.h>
#endif
#include <vector>

using namespace dd;
namespace fs = std::filesystem;

namespace {

static KbConfig load_kb_config(const Config& cfg);
static std::unique_ptr<Embedder> make_kb_embedder(const KbConfig& cfg);

struct GlobalOpts {
    std::string data_dir;
    std::vector<std::string> model_dirs;
    bool isolate_requested = false;
    bool json = false;
};

void print_usage() {
    std::fputs(
        "PROJECT DOOMSDAY - offline AI preservation and inference runtime\n"
        "\n"
        "Usage: doomsday [global options] <command> [options]\n"
        "\n"
        "Global options:\n"
        "  --data-dir <dir>      Use this application data directory\n"
        "  --model-dir <dir>     Add a model directory (can be repeated)\n"
        "  --isolate-network     Block IP socket creation in this process (Linux seccomp)\n"
        "  --json                Prefer JSON output where supported\n"
        "  -h, --help            Show this help\n"
        "  --version             Show version\n"
        "\n"
        "Commands:\n"
        "  models                Discover and list GGUF models\n"
        "  inspect <model>       Show GGUF metadata and a memory estimate\n"
        "  verify <model>        Compute SHA-256 of a model (and compare with --sha256)\n"
        "  run -m <model> [...]  One-shot generation; tokens stream to stdout\n"
        "  chat -m <model>       Interactive chat with local conversation saving\n"
        "  conv <subcommand>     list | show | export | import | delete\n"
        "  profile <subcommand>  show | set | reset  (per-model configuration)\n"
        "  config <subcommand>   show | get | set | add-model-dir | remove-model-dir | path\n"
        "  knowledge <subcmd>    list | search | show  (offline document library)\n"
        "  kb <subcmd>           connected acquisition, indexing, retrieval, sync\n"
        "  diagnostics           System, runtime and network diagnostics\n"
        "  network-audit         Network isolation self-test and linked library audit\n"
        "  verify-package <dir>  Verify SHA256SUMS in a DOOMSDAY package\n"
        "  docs [name]           List or read bundled offline documentation\n"
        "  version               Print version information\n"
        "\n"
        "Run 'doomsday <command> --help' for command-specific options.\n",
        stdout);
}

void print_run_help() {
    std::fputs(
        "Usage: doomsday run -m <model> [options] [prompt...]\n"
        "  -m, --model <path|name>     Model file path or name in model directories\n"
        "  -p, --prompt <text>         Prompt (alternative to positional text)\n"
        "  --system <text>             System prompt\n"
        "  --raw                       Do not apply a chat template\n"
        "  --ctx <n>                   Context length in tokens\n"
        "  --threads <n>               CPU threads (0 = auto)\n"
        "  --gpu-layers <n>            Layers to offload (0 = CPU only, -1 = all)\n"
        "  -n, --max-tokens <n>        Maximum tokens to generate\n"
        "  --temp <f> --top-k <n> --top-p <f> --min-p <f>\n"
        "  --repeat-penalty <f> --repeat-last-n <n> --seed <n>\n"
        "  -c, --conversation <id>     Save this turn to a local conversation\n"
        "  --kb, --rag                 Retrieve from the local knowledge base and cite sources\n"
        "  --kb-collection <name>      Limit KB retrieval to a collection (repeatable; alias --rag-collection)\n"
        "  --kb-context-chars <n>      Bound retrieved context size (alias --rag-context-chars)\n"
        "  --context-strategy <s>      On context exhaustion: stop | omit_older | new_conversation\n"
        "  --json                      Write a JSON result object to stdout\n",
        stdout);
}

void print_chat_help() {
    std::fputs(
        "Usage: doomsday chat -m <model> [options]\n"
        "  -c, --conversation <id>     Continue or create a conversation with this id\n"
        "  --system <text>             System prompt (also /system <text> in chat)\n"
        "  --ctx <n> --threads <n> --gpu-layers <n> --raw\n"
        "  --temp <f> --top-k <n> --top-p <f> --min-p <f> --repeat-penalty <f>\n"
        "  -n, --max-tokens <n> --seed <n>\n"
        "  --kb, --rag                 Retrieve from the local knowledge base for each turn\n"
        "  --kb-collection <name>      Limit KB retrieval to a collection (repeatable; alias --rag-collection)\n"
        "  --kb-context-chars <n>      Bound retrieved context size (alias --rag-context-chars)\n"
        "  --context-strategy <s>      On context exhaustion: stop | omit_older | new_conversation\n"
        "In-chat commands: /exit  /help  /save  /params  /system <text>  /clear\n",
        stdout);
}

bool need_value(const std::vector<std::string>& a, size_t& i, std::string& out) {
    if (i + 1 >= a.size()) return false;
    out = a[++i];
    return true;
}

int fail(const std::string& msg, int code = 1) {
    std::fprintf(stderr, "error: %s\n", msg.c_str());
    return code;
}

ModelRegistry make_registry(const Config& cfg, const GlobalOpts& g) {
    return ModelRegistry(cfg.effective_model_dirs(g.model_dirs));
}

bool resolve_model(const Config& cfg, const GlobalOpts& g, const std::string& query, ModelEntry& entry, std::string& err) {
    ModelRegistry reg = make_registry(cfg, g);
    return reg.resolve(query, entry, &err);
}

void emit(const Json& j) {
    std::string s = j.dump(2);
    s.push_back('\n');
    std::fwrite(s.data(), 1, s.size(), stdout);
}

struct RuntimeFlags {
    int n_ctx = -1;
    int threads = -1;
    int gpu_layers = INT_MIN;
    int max_tokens = -1;
    double temperature = -1.0;
    int top_k = -1;
    double top_p = -1.0;
    double min_p = -1.0;
    double repeat_penalty = -1.0;
    int repeat_last_n = -1;
    bool has_seed = false;
    uint32_t seed = 0;
    bool raw = false;
    bool has_system = false;
    std::string system_prompt;
    bool has_context_strategy = false;
    std::string context_strategy;

    // Parse a runtime flag at a[i]. Returns 1 if consumed, 0 if unknown, -1 on bad value.
    int parse(const std::vector<std::string>& a, size_t& i, std::string& err) {
        const std::string& f = a[i];
        std::string v;
        auto get = [&]() { return need_value(a, i, v) ? 0 : -1; };
        if (f == "--raw") { raw = true; return 1; }
        if (f == "--ctx") {
            if (get() < 0 || !parse_int(v, n_ctx) || n_ctx < 0) { err = "--ctx needs a non-negative integer"; return -1; }
            return 1;
        }
        if (f == "--threads") {
            if (get() < 0 || !parse_int(v, threads) || threads < 0) { err = "--threads needs a non-negative integer"; return -1; }
            return 1;
        }
        if (f == "--gpu-layers" || f == "--ngl") {
            if (get() < 0 || !parse_int(v, gpu_layers)) { err = "--gpu-layers needs an integer"; return -1; }
            return 1;
        }
        if (f == "-n" || f == "--max-tokens" || f == "--n-predict") {
            if (get() < 0 || !parse_int(v, max_tokens) || max_tokens < 0) { err = "--max-tokens needs a non-negative integer (0 = unlimited)"; return -1; }
            return 1;
        }
        if (f == "--temp" || f == "--temperature") {
            if (get() < 0 || !parse_double(v, temperature) || temperature < 0) { err = "--temp needs a non-negative number"; return -1; }
            return 1;
        }
        if (f == "--top-k") {
            if (get() < 0 || !parse_int(v, top_k) || top_k < 0) { err = "--top-k needs a non-negative integer"; return -1; }
            return 1;
        }
        if (f == "--top-p") {
            if (get() < 0 || !parse_double(v, top_p) || top_p < 0 || top_p > 1) { err = "--top-p must be between 0 and 1"; return -1; }
            return 1;
        }
        if (f == "--min-p") {
            if (get() < 0 || !parse_double(v, min_p) || min_p < 0 || min_p > 1) { err = "--min-p must be between 0 and 1"; return -1; }
            return 1;
        }
        if (f == "--repeat-penalty") {
            if (get() < 0 || !parse_double(v, repeat_penalty) || repeat_penalty <= 0) { err = "--repeat-penalty must be positive"; return -1; }
            return 1;
        }
        if (f == "--repeat-last-n") {
            if (get() < 0 || !parse_int(v, repeat_last_n) || repeat_last_n < 0) { err = "--repeat-last-n needs a non-negative integer"; return -1; }
            return 1;
        }
        if (f == "--seed") {
            uint64_t s = 0;
            if (get() < 0 || !parse_u64(v, s)) { err = "--seed needs an unsigned integer"; return -1; }
            has_seed = true;
            seed = static_cast<uint32_t>(s);
            return 1;
        }
        if (f == "--system") {
            if (get() < 0) { err = "--system needs text"; return -1; }
            has_system = true;
            system_prompt = v;
            return 1;
        }
        if (f == "--context-strategy") {
            if (get() < 0) { err = "--context-strategy needs stop, omit_older, or new_conversation"; return -1; }
            std::string s = to_lower(trim(v));
            if (s == "new" || s == "new-conversation") s = "new_conversation";
            if (s == "compact" || s == "omit-older" || s == "omit_older_messages" || s == "drop_older" || s == "truncate") s = "omit_older";
            if (s != "stop" && s != "omit_older" && s != "new_conversation") {
                err = "--context-strategy must be stop, omit_older, or new_conversation";
                return -1;
            }
            has_context_strategy = true;
            context_strategy = s;
            return 1;
        }
        return 0;
    }

    void apply(ModelProfile& p) const {
        if (n_ctx >= 0) p.n_ctx = static_cast<uint32_t>(n_ctx);
        if (threads >= 0) p.threads = threads;
        if (gpu_layers != INT_MIN) p.gpu_layers = gpu_layers;
        if (max_tokens >= 0) p.max_tokens = max_tokens;
        if (temperature >= 0) p.temperature = temperature;
        if (top_k >= 0) p.top_k = top_k;
        if (top_p >= 0) p.top_p = top_p;
        if (min_p >= 0) p.min_p = min_p;
        if (repeat_penalty >= 0) p.repeat_penalty = repeat_penalty;
        if (repeat_last_n >= 0) p.repeat_last_n = repeat_last_n;
        if (has_seed) p.seed = seed;
        if (has_system) p.system_prompt = system_prompt;
        if (raw) p.use_chat_template = false;
    }

    GenParams gen_params(const ModelProfile& p) const {
        GenParams gp;
        gp.max_tokens = p.max_tokens;
        gp.temperature = p.temperature;
        gp.top_k = p.top_k;
        gp.top_p = p.top_p;
        gp.min_p = p.min_p;
        gp.repeat_penalty = p.repeat_penalty;
        gp.repeat_last_n = p.repeat_last_n;
        gp.seed = p.seed;
        return gp;
    }
};

Json model_to_json(const ModelEntry& e) {
    Json j = Json::object();
    j["filename"] = e.filename;
    j["path"] = e.path;
    j["size_bytes"] = e.size_bytes;
    j["exists"] = e.exists;
    j["valid"] = e.gguf.valid;
    j["error"] = e.error;
    j["name"] = e.name();
    j["architecture"] = e.arch();
    j["quantization"] = e.quant();
    j["context_length"] = e.context_length();
    j["parameter_count"] = e.gguf.valid ? e.gguf.parameter_count() : 0;
    j["supported"] = e.supported();
    j["capabilities"] = model_capabilities(e).to_json();
    return j;
}

int cmd_models(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    bool json = g.json;
    for (const auto& a : args) {
        if (a == "--json") json = true;
        else if (a == "--help" || a == "-h") {
            std::printf("Usage: doomsday models [--json]\nScans configured model directories (read-only).\n");
            return 0;
        } else return fail("unknown option for models: " + a);
    }
    ModelRegistry reg = make_registry(cfg, g);
    auto models = reg.scan();
    if (json) {
        Json arr = Json::array();
        for (const auto& e : models) arr.push_back(model_to_json(e));
        Json root = Json::object();
        root["model_dirs"] = Json::array();
        for (const auto& d : reg.dirs()) root["model_dirs"].push_back(d);
        root["models"] = arr;
        emit(root);
        return 0;
    }
    std::printf("Model directories:\n");
    for (const auto& d : reg.dirs()) {
        std::printf("  %s%s\n", d.c_str(), is_directory(d) ? "" : "  [missing]");
    }
    if (models.empty()) {
        std::printf("\nNo GGUF models found. Add a directory with: doomsday config add-model-dir <dir>\n");
        return 0;
    }
    std::printf("\n%-44s %-12s %-8s %10s %8s %s\n", "MODEL", "ARCH", "QUANT", "SIZE", "CTX", "STATUS");
    for (const auto& e : models) {
        std::string status = !e.exists ? "missing" : (!e.gguf.valid ? "invalid GGUF" : (e.supported() ? "ready" : "arch not supported"));
        std::string nm = e.filename;
        if (nm.size() > 43) nm = nm.substr(0, 40) + "...";
        std::printf("%-44s %-12s %-8s %10s %8llu %s\n", nm.c_str(),
                    e.arch().empty() ? "-" : e.arch().c_str(),
                    e.quant().empty() ? "-" : e.quant().c_str(),
                    format_bytes(e.size_bytes).c_str(),
                    static_cast<unsigned long long>(e.context_length()), status.c_str());
    }
    return 0;
}

int cmd_inspect(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    std::string query;
    bool json = g.json;
    int ctx = -1;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--json") json = true;
        else if (a == "--ctx") {
            std::string v;
            if (!need_value(args, i, v) || !parse_int(v, ctx) || ctx < 0) return fail("--ctx needs a non-negative integer");
        } else if (a == "--help" || a == "-h") {
            std::printf("Usage: doomsday inspect <model.gguf> [--ctx N] [--json]\nRead-only GGUF metadata inspection with RAM estimate.\n");
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            return fail("unknown option for inspect: " + a);
        } else if (query.empty()) {
            query = a;
        } else {
            return fail("unexpected argument: " + a);
        }
    }
    if (query.empty()) return fail("inspect needs a model path or name");
    ModelEntry e;
    std::string err;
    if (!resolve_model(cfg, g, query, e, err)) return fail(err);
    if (!e.gguf.valid) return fail("cannot read GGUF metadata: " + e.error);
    uint32_t n_ctx = ctx > 0 ? static_cast<uint32_t>(ctx) : static_cast<uint32_t>(e.context_length() > 0 ? e.context_length() : 4096);
    if (n_ctx > 1u << 20) n_ctx = 1u << 20;
    MemoryEstimate est = estimate_memory(e.gguf, n_ctx, e.size_bytes);
    MemoryInfo mem = system_memory();
    bool fits = mem.available_bytes == 0 || est.total_bytes <= mem.available_bytes;
    ModelCapabilities caps = model_capabilities(e);

    if (json) {
        Json j = model_to_json(e);
        j["format_version"] = e.gguf.version;
        j["tensor_count"] = e.gguf.tensor_count;
        j["metadata"] = Json::object();
        for (const auto& kv : e.gguf.kv) j["metadata"][kv.first] = kv.second.to_string();
        Json estj = Json::object();
        estj["known"] = est.known;
        estj["n_ctx"] = est.n_ctx;
        estj["file_bytes"] = est.file_bytes;
        estj["kv_cache_bytes"] = est.kv_cache_bytes;
        estj["overhead_bytes"] = est.overhead_bytes;
        estj["total_bytes"] = est.total_bytes;
        estj["note"] = est.note;
        estj["mem_available_bytes"] = mem.available_bytes;
        estj["fits_available_ram"] = fits;
        j["memory_estimate"] = estj;
        emit(j);
        return 0;
    }
    std::printf("Model: %s\n", e.path.c_str());
    std::printf("Name: %s\n", e.name().c_str());
    std::printf("Architecture: %s%s\n", e.arch().c_str(), e.supported() ? " (supported by bundled llama.cpp)" : " (NOT in bundled llama.cpp known architecture list)");
    std::printf("Quantization: %s (general.file_type)\n", e.quant().c_str());
    std::printf("GGUF version: %u, tensors: %llu, metadata entries: %llu\n", e.gguf.version,
                static_cast<unsigned long long>(e.gguf.tensor_count), static_cast<unsigned long long>(e.gguf.kv_count));
    std::printf("File size: %s (%llu bytes)\n", format_bytes(e.size_bytes).c_str(), static_cast<unsigned long long>(e.size_bytes));
    std::printf("Parameters (tensor elements): %llu\n", static_cast<unsigned long long>(e.gguf.parameter_count()));
    std::printf("Context length (metadata): %llu\n", static_cast<unsigned long long>(e.context_length()));
    std::printf("Layers: %u, embedding length: %u, heads: %u, KV heads: %u, key length: %u, value length: %u\n",
                e.gguf.block_count(), e.gguf.embedding_length(), e.gguf.head_count(), e.gguf.head_count_kv(),
                e.gguf.key_length(), e.gguf.value_length());
    std::printf("\nCapabilities (metadata-derived; not inferred from file name):\n");
    std::printf("  architecture: %s\n", caps.architecture.empty() ? "unknown" : caps.architecture.c_str());
    std::printf("  name: %s\n", caps.name.empty() ? "unknown" : caps.name.c_str());
    std::printf("  total parameters: %llu\n", static_cast<unsigned long long>(caps.total_parameters));
    if (caps.active_parameters > 0) std::printf("  active parameters: %llu\n", static_cast<unsigned long long>(caps.active_parameters));
    else std::printf("  active parameters: unknown\n");
    std::printf("  context length: %llu\n", static_cast<unsigned long long>(caps.context_length));
    std::printf("  quantization: %s\n", caps.quantization.empty() ? "unknown" : caps.quantization.c_str());
    std::printf("  input modalities: %s\n", caps.input_modalities.empty() ? "unknown" : join(caps.input_modalities, ", ").c_str());
    std::printf("  output modalities: %s\n", caps.output_modalities.empty() ? "unknown" : join(caps.output_modalities, ", ").c_str());
    std::printf("  required backend: %s\n", caps.required_backend.c_str());
    std::printf("  hardware acceleration: %s\n", caps.hardware_acceleration.c_str());
    std::printf("  notes: %s\n", caps.notes.empty() ? "none" : join(caps.notes, "; ").c_str());
    std::printf("\nMemory estimate at n_ctx=%u:\n", est.n_ctx);
    std::printf("  model file (mmap): %s\n", format_bytes(est.file_bytes).c_str());
    if (est.known) std::printf("  KV cache (est.):   %s\n", format_bytes(est.kv_cache_bytes).c_str());
    else std::printf("  KV cache (est.):   unknown\n");
    std::printf("  runtime overhead:  %s\n", format_bytes(est.overhead_bytes).c_str());
    std::printf("  total (est.):      %s\n", format_bytes(est.total_bytes).c_str());
    std::printf("  available RAM:     %s\n", format_bytes(mem.available_bytes).c_str());
    std::printf("  fits available RAM: %s\n", fits ? "yes" : "NO - loading may fail or exhaust memory");
    std::printf("  note: %s\n", est.note.c_str());
    std::printf("\nMetadata:\n");
    for (const auto& kv : e.gguf.kv) {
        std::string val = kv.second.to_string();
        if (kv.second.type == 8 && val.size() > 240) val = val.substr(0, 237) + "...";
        // Multi-line values are indented on continuation lines.
        bool first = true;
        std::string cur;
        for (size_t i = 0; i <= val.size(); ++i) {
            if (i == val.size() || val[i] == '\n') {
                if (first) std::printf("  %s = %s\n", kv.first.c_str(), cur.c_str());
                else std::printf("      %s\n", cur.c_str());
                first = false;
                cur.clear();
            } else {
                cur.push_back(val[i]);
            }
        }
    }
    return 0;
}

int cmd_verify(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    std::string path_or_query, expected;
    bool json = g.json;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--json") json = true;
        else if (a == "--sha256") {
            if (!need_value(args, i, expected)) return fail("--sha256 needs a hex value");
        } else if (a == "--help" || a == "-h") {
            std::printf("Usage: doomsday verify <model> [--sha256 <expected-hex>] [--json]\n");
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            return fail("unknown option for verify: " + a);
        } else if (path_or_query.empty()) {
            path_or_query = a;
        } else return fail("unexpected argument: " + a);
    }
    if (path_or_query.empty()) return fail("verify needs a model path or name");
    std::string path = path_or_query;
    if (!file_exists(expand_user(path))) {
        ModelEntry e;
        std::string err;
        if (!resolve_model(cfg, g, path_or_query, e, err)) return fail(err);
        path = e.path;
    }
    path = absolute_path(path);
    std::string hex, err;
    uint64_t bytes = 0;
    auto t0 = std::chrono::steady_clock::now();
    if (!Sha256::file_hex(path, hex, &err, &bytes)) return fail(err);
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    bool has_expected = !expected.empty();
    std::string exp_lower = to_lower(expected);
    bool match = has_expected && exp_lower == hex;
    if (json) {
        Json j = Json::object();
        j["path"] = path;
        j["sha256"] = hex;
        j["bytes"] = bytes;
        j["seconds"] = secs;
        if (has_expected) { j["expected"] = exp_lower; j["match"] = match; }
        emit(j);
    } else {
        std::printf("path:   %s\n", path.c_str());
        std::printf("sha256: %s\n", hex.c_str());
        std::printf("bytes:  %llu\n", static_cast<unsigned long long>(bytes));
        if (has_expected) std::printf("expected: %s -> %s\n", exp_lower.c_str(), match ? "MATCH" : "MISMATCH");
    }
    return (has_expected && !match) ? 3 : 0;
}

bool memory_precheck(const Config& cfg, const ModelEntry& e, uint32_t n_ctx, std::string& err) {
    MemoryEstimate est = estimate_memory(e.gguf, n_ctx, e.size_bytes);
    MemoryInfo mem = system_memory();
    if (!cfg.allow_ram_overcommit && mem.available_bytes > 0 && est.total_bytes > mem.available_bytes) {
        err = "estimated memory (" + format_bytes(est.total_bytes) + " for n_ctx=" + std::to_string(n_ctx) +
              ") is larger than available RAM (" + format_bytes(mem.available_bytes) + "). "
              "Use a smaller --ctx, close other programs, or set allow_ram_overcommit=true.";
        return false;
    }
    return true;
}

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

static std::string normalize_context_strategy(const std::string& s) {
    std::string v = to_lower(trim(s));
    if (v == "new" || v == "new-conversation") return "new_conversation";
    if (v == "compact" || v == "omit_older" || v == "omit-older" || v == "omit_older_messages" ||
        v == "drop_older" || v == "truncate")
        return "omit_older";
    if (v == "stop" || v == "omit_older" || v == "new_conversation") return v;
    return "stop";
}

// Build a prompt and apply the configured context-exhaustion strategy. This never
// edits the stored conversation history: compact omits old messages from this model
// input only, and new_conversation leaves the previous conversation saved unchanged.
static bool prepare_prompt_with_context_strategy(
    LlamaEngine& engine, const std::string& tmpl, const ModelProfile& profile,
    const std::vector<ChatMessage>& history, const std::string& user_text,
    const std::string& strategy_in, bool& used_template, std::string& full_prompt,
    std::string& report, bool& started_new_conversation, std::string& error) {
    started_new_conversation = false;
    bool used = false;
    full_prompt = build_prompt_text(profile.use_chat_template, tmpl, profile.system_prompt, history, user_text, used);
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
    if (strategy == "compact") {
        for (size_t drop = 1; drop <= history.size(); ++drop) {
            std::vector<ChatMessage> sub(history.begin() + static_cast<std::ptrdiff_t>(drop), history.end());
            bool u2 = false;
            std::string p2 = build_prompt_text(profile.use_chat_template, tmpl, profile.system_prompt, sub, user_text, u2);
            int t2 = engine.count_tokens(p2);
            if (t2 >= 0 && static_cast<uint32_t>(t2) < limit) {
                full_prompt = p2;
                used_template = u2;
                report = "[context: compacted model input; omitted " + std::to_string(drop) +
                         " oldest stored message(s) from this request only; conversation history is unchanged]";
                return true;
            }
        }
        bool u2 = false;
        std::string p2 = build_prompt_text(profile.use_chat_template, tmpl, profile.system_prompt, {}, user_text, u2);
        int t2 = engine.count_tokens(p2);
        error = exhausted_msg("even with all older history omitted the current prompt is " + std::to_string(t2) +
                              " tokens; raise n_ctx or shorten the current message");
        return false;
    }
    if (strategy == "new_conversation") {
        bool u2 = false;
        std::string p2 = build_prompt_text(profile.use_chat_template, tmpl, profile.system_prompt, {}, user_text, u2);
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

int cmd_run(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    std::string model_q, prompt_opt, conversation_id;
    bool has_prompt_opt = false;
    bool kb_enabled = false;
    std::vector<std::string> kb_collections;
    int kb_context_chars = -1;
    bool json = g.json;
    RuntimeFlags rf;
    std::vector<std::string> positional;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--help" || a == "-h") { print_run_help(); return 0; }
        if (a == "--json") { json = true; continue; }
        if (a == "-m" || a == "--model") {
            if (!need_value(args, i, model_q)) return fail("--model needs a value");
            continue;
        }
        if (a == "-p" || a == "--prompt") {
            if (!need_value(args, i, prompt_opt)) return fail("--prompt needs a value");
            has_prompt_opt = true;
            continue;
        }
        if (a == "-c" || a == "--conversation") {
            if (!need_value(args, i, conversation_id)) return fail("--conversation needs an id");
            if (!ConversationStore::valid_id(conversation_id)) return fail("invalid conversation id (use letters, digits, '-' and '_')");
            continue;
        }
        if (a == "--kb" || a == "--rag") { kb_enabled = true; continue; }
        if (a == "--kb-collection" || a == "--rag-collection") {
            std::string v;
            if (!need_value(args, i, v)) return fail(a + " needs a value");
            kb_collections.push_back(v);
            continue;
        }
        if (a == "--kb-context-chars" || a == "--rag-context-chars") {
            std::string v;
            if (!need_value(args, i, v) || !parse_int(v, kb_context_chars) || kb_context_chars <= 0) {
                return fail(a + " needs a positive integer");
            }
            continue;
        }
        std::string err;
        int r = rf.parse(args, i, err);
        if (r < 0) return fail(err);
        if (r == 1) continue;
        if (!a.empty() && a[0] == '-' && a.size() > 1) return fail("unknown option for run: " + a);
        positional.push_back(a);
    }
    std::string prompt = prompt_opt;
    if (!has_prompt_opt) prompt = join(positional, " ");
    if (prompt.empty()) return fail("run needs a prompt (use -p <text> or positional text)");
    if (model_q.empty()) return fail("run needs -m <model>");

    ModelEntry entry;
    std::string err;
    if (!resolve_model(cfg, g, model_q, entry, err)) return fail(err);
    if (!entry.exists) return fail("model file is not available: " + entry.path);
    if (!entry.gguf.valid) return fail("invalid GGUF model: " + entry.error);
    if (!entry.supported()) {
        std::fprintf(stderr, "warning: architecture '%s' is not in the bundled llama.cpp architecture list; load may fail\n", entry.arch().c_str());
    }

    ModelProfile profile = cfg.profile_for(entry.path);
    rf.apply(profile);
    if (!memory_precheck(cfg, entry, profile.n_ctx, err)) return fail(err);

    // Conversation handling (history excludes the current user turn).
    ConversationStore store(cfg.conversations_dir());
    Conversation conv;
    bool save_conv = !conversation_id.empty();
    if (save_conv) {
        if (store.exists(conversation_id)) {
            if (!store.load(conversation_id, conv, &err)) return fail(err);
        } else {
            conv.id = conversation_id;
            conv.created_at = iso_utc_now();
            conv.title = "";
            conv.model = entry.filename;
        }
    }

    LlamaEngine engine;
    MemoryInfo cli_mem_before = system_memory();
    auto cli_load_start = std::chrono::steady_clock::now();
    if (!engine.load(entry.path, LoadOptions{profile.n_ctx, profile.threads, profile.gpu_layers}, &err)) return fail(err);
    auto cli_load_end = std::chrono::steady_clock::now();
    MemoryInfo cli_mem_after = system_memory();
    {
        ModelEntry cli_entry = ModelRegistry::inspect_file(entry.path, true);
        ModelCapabilities cli_caps = model_capabilities(cli_entry);
        ModelCapabilityRecord cli_record;
        cli_record.model_path = entry.path;
        cli_record.capabilities = cli_caps;
        cli_record.usage.load_time_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(cli_load_end - cli_load_start).count());
        cli_record.usage.available_bytes_before = cli_mem_before.available_bytes;
        cli_record.usage.available_bytes_after = cli_mem_after.available_bytes;
        std::string cli_ts = std::to_string(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
        cli_record.usage.measured_at = cli_ts;
        cli_record.stored_at = cli_ts;
        std::string cli_store_err;
        save_model_capability_record(cfg.data_dir, cli_record, &cli_store_err);
    }

    std::string tmpl = engine.chat_template();
    if (tmpl.empty()) tmpl = entry.gguf.chat_template();
    bool used_template = false;
    std::string system_for_prompt = profile.system_prompt;
    std::string user_for_prompt = prompt;
    RagPrompt rag_prompt;
    bool has_kb = false;
    if (kb_enabled) {
        KnowledgeStore kb_store(cfg.knowledge_dir());
        std::string kerr;
        if (!kb_store.open(&kerr)) return fail(kerr);
        KbConfig kbcfg = load_kb_config(cfg);
        auto kb_emb = make_kb_embedder(kbcfg);
        RetrieveOptions ro;
        ro.collections = kb_collections;
        RetrievalResult rr = kb_retrieve(kb_store, prompt, kbcfg, ro, kb_emb.get());
        if (!rr.ok) {
            std::fprintf(stderr, "warning: KB retrieval failed: %s\n", rr.error.c_str());
        } else {
            has_kb = true;
            int ctx_chars = kb_context_chars > 0 ? kb_context_chars : (kbcfg.context_chars > 0 ? kbcfg.context_chars : 3000);
            rag_prompt = kb_build_rag_prompt(prompt, profile.system_prompt, rr, static_cast<size_t>(ctx_chars));
            system_for_prompt = rag_prompt.system_prompt;
            user_for_prompt = rag_prompt.user_prompt;
        }
    }
    std::string context_strategy = rf.has_context_strategy ? rf.context_strategy : cfg.context_strategy;
    ModelProfile prompt_profile = profile;
    prompt_profile.system_prompt = system_for_prompt;
    std::string full_prompt, ctx_report, ctx_error;
    bool started_new = false;
        if (!dd::prepare_prompt_with_context_strategy(engine, tmpl, prompt_profile.use_chat_template, prompt_profile.system_prompt,
                                               conv.messages, user_for_prompt, context_strategy, used_template,
                                               full_prompt, ctx_report, started_new, ctx_error)) {
        return fail(ctx_error);
    }
    if (!ctx_report.empty()) std::fprintf(stderr, "%s\n", ctx_report.c_str());
    if (started_new && save_conv) {
        std::string old_id = conv.id;
        conv = Conversation();
        conv.id = store.new_id();
        conv.created_at = iso_utc_now();
        conv.updated_at = conv.created_at;
        conv.title = "";
        conv.model = entry.filename;
        if (!old_id.empty()) std::fprintf(stderr, "[previous conversation kept: %s; new conversation: %s]\n", old_id.c_str(), conv.id.c_str());
    }

    auto on_piece = [&](const std::string& piece) {
        if (!json) {
            std::fwrite(piece.data(), 1, piece.size(), stdout);
            std::fflush(stdout);
        }
    };
    GenerateOutput out = engine.generate(full_prompt, rf.gen_params(profile), on_piece, nullptr);
    out.used_chat_template = used_template;

    if (!json) {
        if (!out.ok || !out.error.empty()) {
            if (!out.error.empty()) std::fprintf(stderr, "\nerror: %s\n", out.error.c_str());
            else std::printf("\n");
        } else {
            std::printf("\n");
        }
        std::fflush(stdout);
        std::fprintf(stderr, "[%s: prompt %d tokens, generated %d tokens in %.2fs (%.2f tok/s)%s]\n",
                     entry.filename.c_str(), out.prompt_tokens, out.generated_tokens, out.seconds,
                     out.tokens_per_second, out.used_chat_template ? ", chat template" : ", raw prompt");
    }

    if (out.context_exhausted && !out.cancelled) {
        std::fprintf(stderr, "[context exhausted: model output stopped at the context limit; conversation history was not truncated]\n");
    }

    if (has_kb && !json) {
        std::vector<int> cited = kb_answer_citation_indexes(out.text, rag_prompt.citations.size());
        std::string ctext = kb_format_citations_text(rag_prompt.citations, cited);
        std::fputs(ctext.c_str(), stderr);
        std::fflush(stderr);
    }

    if (save_conv && (out.ok || !out.text.empty())) {
        std::string now = iso_utc_now();
        conv.messages.push_back(ChatMessage{"user", prompt, now});
        conv.messages.push_back(ChatMessage{"assistant", out.text, iso_utc_now()});
        if (conv.title.empty()) conv.title = ConversationStore::title_from_text(prompt);
        if (conv.created_at.empty()) conv.created_at = now;
        conv.updated_at = iso_utc_now();
        conv.model = entry.filename;
        if (!store.save(conv, &err)) std::fprintf(stderr, "warning: could not save conversation: %s\n", err.c_str());
        else if (!json) std::fprintf(stderr, "[saved conversation: %s]\n", conv.id.c_str());
    }

    if (json) {
        Json j = Json::object();
        j["ok"] = out.ok;
        j["cancelled"] = out.cancelled;
        j["context_exhausted"] = out.context_exhausted;
        j["text"] = out.text;
        j["error"] = out.error;
        j["model"] = entry.filename;
        j["prompt_tokens"] = out.prompt_tokens;
        j["generated_tokens"] = out.generated_tokens;
        j["seconds"] = out.seconds;
        j["tokens_per_second"] = out.tokens_per_second;
        j["used_chat_template"] = out.used_chat_template;
        if (save_conv) j["conversation"] = conv.id;
        if (has_kb) {
            j["kb_retrieval_mode"] = rag_prompt.retrieval_mode;
            Json carr = Json::array();
            for (const auto& c : rag_prompt.citations) {
                Json cj = Json::object();
                cj["title"] = c.title;
                cj["url"] = c.url;
                carr.push_back(cj);
            }
            j["kb_citations"] = carr;
            Json ci = Json::array();
            for (int x : kb_answer_citation_indexes(out.text, rag_prompt.citations.size())) ci.push_back(x);
            j["kb_cited"] = ci;
        }
        emit(j);
    }
    if (out.cancelled) return 130;
    if (!out.ok) return 1;
    return 0;
}

int cmd_chat(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    std::string model_q, conversation_id;
    bool kb_enabled = false;
    std::vector<std::string> kb_collections;
    int kb_context_chars = -1;
    RuntimeFlags rf;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--help" || a == "-h") { print_chat_help(); return 0; }
        if (a == "-m" || a == "--model") {
            if (!need_value(args, i, model_q)) return fail("--model needs a value");
            continue;
        }
        if (a == "-c" || a == "--conversation") {
            if (!need_value(args, i, conversation_id)) return fail("--conversation needs an id");
            if (!ConversationStore::valid_id(conversation_id)) return fail("invalid conversation id (use letters, digits, '-' and '_')");
            continue;
        }
        if (a == "--kb" || a == "--rag") { kb_enabled = true; continue; }
        if (a == "--kb-collection" || a == "--rag-collection") {
            std::string v;
            if (!need_value(args, i, v)) return fail(a + " needs a value");
            kb_collections.push_back(v);
            continue;
        }
        if (a == "--kb-context-chars" || a == "--rag-context-chars") {
            std::string v;
            if (!need_value(args, i, v) || !parse_int(v, kb_context_chars) || kb_context_chars <= 0) {
                return fail(a + " needs a positive integer");
            }
            continue;
        }
        std::string err;
        int r = rf.parse(args, i, err);
        if (r < 0) return fail(err);
        if (r == 1) continue;
        return fail("unknown option for chat: " + a);
    }
    if (model_q.empty()) return fail("chat needs -m <model>");

    ModelEntry entry;
    std::string err;
    if (!resolve_model(cfg, g, model_q, entry, err)) return fail(err);
    if (!entry.exists) return fail("model file is not available: " + entry.path);
    if (!entry.gguf.valid) return fail("invalid GGUF model: " + entry.error);

    ModelProfile profile = cfg.profile_for(entry.path);
    rf.apply(profile);
    if (!memory_precheck(cfg, entry, profile.n_ctx, err)) return fail(err);

    ConversationStore store(cfg.conversations_dir());
    Conversation conv;
    if (!conversation_id.empty() && store.exists(conversation_id)) {
        if (!store.load(conversation_id, conv, &err)) return fail(err);
    } else {
        conv.id = conversation_id.empty() ? store.new_id() : conversation_id;
        conv.created_at = iso_utc_now();
        conv.updated_at = conv.created_at;
        conv.title = "";
    }
    conv.model = entry.filename;

    LlamaEngine engine;
    MemoryInfo cli_mem_before2 = system_memory();
    auto cli_load_start2 = std::chrono::steady_clock::now();
    if (!engine.load(entry.path, LoadOptions{profile.n_ctx, profile.threads, profile.gpu_layers}, &err)) return fail(err);
    auto cli_load_end2 = std::chrono::steady_clock::now();
    MemoryInfo cli_mem_after2 = system_memory();
    {
        ModelEntry cli_entry2 = ModelRegistry::inspect_file(entry.path, true);
        ModelCapabilities cli_caps2 = model_capabilities(cli_entry2);
        ModelCapabilityRecord cli_record2;
        cli_record2.model_path = entry.path;
        cli_record2.capabilities = cli_caps2;
        cli_record2.usage.load_time_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(cli_load_end2 - cli_load_start2).count());
        cli_record2.usage.available_bytes_before = cli_mem_before2.available_bytes;
        cli_record2.usage.available_bytes_after = cli_mem_after2.available_bytes;
        std::string cli_ts2 = std::to_string(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
        cli_record2.usage.measured_at = cli_ts2;
        cli_record2.stored_at = cli_ts2;
        std::string cli_store_err2;
        save_model_capability_record(cfg.data_dir, cli_record2, &cli_store_err2);
    }
    std::string tmpl = engine.chat_template();
    if (tmpl.empty()) tmpl = entry.gguf.chat_template();

    KnowledgeStore kb_store(cfg.knowledge_dir());
    bool kb_ready = kb_enabled;
    KbConfig kbcfg;
    std::unique_ptr<Embedder> kb_emb;
    if (kb_ready) {
        std::string kerr;
        if (kb_store.open(&kerr)) {
            kbcfg = load_kb_config(cfg);
            kb_emb = make_kb_embedder(kbcfg);
        } else {
            std::fprintf(stderr, "warning: could not open knowledge base: %s\n", kerr.c_str());
            kb_ready = false;
        }
    }

    std::string context_strategy = rf.has_context_strategy ? rf.context_strategy : cfg.context_strategy;
#if defined(_WIN32)
    bool tty = _isatty(_fileno(stdin)) != 0;
#else
    bool tty = ::isatty(STDIN_FILENO) != 0;
#endif
    std::fprintf(stderr, "PROJECT DOOMSDAY chat | model: %s | context: %u | conversation: %s | context strategy: %s\n",
                 entry.filename.c_str(), engine.n_ctx(), conv.id.c_str(), context_strategy.c_str());
    std::fprintf(stderr, "Type /help for commands. End with /exit or Ctrl+D.\n");

    std::string line;
    while (true) {
        if (tty) {
            std::fputs("you> ", stdout);
            std::fflush(stdout);
        }
        if (!std::getline(std::cin, line)) break;
        std::string text = trim(line);
        if (text.empty()) continue;
        if (text == "/exit" || text == "/quit") break;
        if (text == "/help") {
            std::printf("Commands: /exit /help /save /params /system <text> /clear\n"
                        "All other input is sent to the model. Conversations are saved automatically.\n");
            continue;
        }
        if (text == "/save") {
            std::printf("Conversation saved as: %s\n", conv.id.c_str());
            continue;
        }
        if (text == "/params") {
            std::printf("ctx=%u threads=%d gpu_layers=%d max_tokens=%d temp=%.2f top_k=%d top_p=%.2f min_p=%.2f repeat_penalty=%.2f seed=%u chat_template=%s\n",
                        engine.n_ctx(), profile.threads, profile.gpu_layers, profile.max_tokens, profile.temperature,
                        profile.top_k, profile.top_p, profile.min_p, profile.repeat_penalty, profile.seed,
                        profile.use_chat_template ? "yes" : "no");
            continue;
        }
        if (text.rfind("/system ", 0) == 0) {
            profile.system_prompt = trim(text.substr(8));
            std::printf("System prompt updated for this session.\n");
            continue;
        }
        if (text == "/clear") {
            conv.messages.clear();
            conv.title.clear();
            conv.updated_at = iso_utc_now();
            if (store.save(conv, &err)) std::printf("Conversation history cleared (id: %s).\n", conv.id.c_str());
            else std::printf("Could not save conversation: %s\n", err.c_str());
            continue;
        }

        std::string now = iso_utc_now();
        std::vector<ChatMessage> history = conv.messages;
        bool used_template = false;
        std::string system_for_prompt = profile.system_prompt;
        std::string user_for_prompt = text;
        RagPrompt rag_prompt;
        bool has_kb = false;
        if (kb_ready) {
            RetrieveOptions ro;
            ro.collections = kb_collections;
            RetrievalResult rr = kb_retrieve(kb_store, text, kbcfg, ro, kb_emb.get());
            if (!rr.ok) {
                std::fprintf(stderr, "warning: KB retrieval failed: %s\n", rr.error.c_str());
            } else {
                has_kb = true;
                int ctx_chars = kb_context_chars > 0 ? kb_context_chars : (kbcfg.context_chars > 0 ? kbcfg.context_chars : 3000);
                rag_prompt = kb_build_rag_prompt(text, profile.system_prompt, rr, static_cast<size_t>(ctx_chars));
                system_for_prompt = rag_prompt.system_prompt;
                user_for_prompt = rag_prompt.user_prompt;
            }
        }
        ModelProfile prompt_profile = profile;
        prompt_profile.system_prompt = system_for_prompt;
        std::string full, ctx_report, ctx_error;
        bool started_new = false;
                if (!dd::prepare_prompt_with_context_strategy(engine, tmpl, prompt_profile.use_chat_template, prompt_profile.system_prompt,
                                                   history, user_for_prompt, context_strategy, used_template, full,
                                                   ctx_report, started_new, ctx_error)) {
            std::fprintf(stderr, "error: %s\n", ctx_error.c_str());
            continue;
        }
        if (!ctx_report.empty()) std::fprintf(stderr, "%s\n", ctx_report.c_str());
        if (started_new) {
            std::string old_id = conv.id;
            conv = Conversation();
            conv.id = store.new_id();
            conv.created_at = now;
            conv.updated_at = now;
            conv.title = "";
            conv.model = entry.filename;
            std::fprintf(stderr, "[previous conversation kept: %s; started new conversation: %s]\n", old_id.c_str(), conv.id.c_str());
        }
        GenerateOutput out = engine.generate(full, rf.gen_params(profile), [](const std::string& piece) {
            std::fwrite(piece.data(), 1, piece.size(), stdout);
            std::fflush(stdout);
        }, nullptr);
        std::printf("\n");
        std::fflush(stdout);
        if (out.context_exhausted && !out.cancelled) {
            std::fprintf(stderr, "[context exhausted: model output stopped at the context limit; conversation history was not truncated]\n");
        }
        if (!out.ok || !out.error.empty()) {
            std::fprintf(stderr, "error: %s\n", out.error.c_str());
            continue;
        }
        if (has_kb) {
            std::vector<int> cited = kb_answer_citation_indexes(out.text, rag_prompt.citations.size());
            std::string ctext = kb_format_citations_text(rag_prompt.citations, cited);
            std::fputs(ctext.c_str(), stderr);
            std::fflush(stderr);
        }
        conv.messages.push_back(ChatMessage{"user", text, now});
        conv.messages.push_back(ChatMessage{"assistant", out.text, iso_utc_now()});
        if (conv.title.empty()) conv.title = ConversationStore::title_from_text(text);
        if (conv.created_at.empty()) conv.created_at = now;
        conv.updated_at = iso_utc_now();
        if (!store.save(conv, &err)) std::fprintf(stderr, "warning: could not save conversation: %s\n", err.c_str());
        if (tty) {
            std::fprintf(stderr, "[%d tokens, %.2fs, %.2f tok/s | saved: %s]\n", out.generated_tokens, out.seconds,
                         out.tokens_per_second, conv.id.c_str());
        }
    }
    if (tty) std::fprintf(stderr, "Conversation saved: %s (%zu messages)\n", conv.id.c_str(), conv.messages.size());
    return 0;
}

int cmd_conv(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    if (args.empty() || args[0] == "--help" || args[0] == "-h") {
        std::printf("Usage: doomsday conv list [--json]\n"
                    "       doomsday conv show <id> [--json]\n"
                    "       doomsday conv export <id> [--format md|json] [--out <file|->]\n"
                    "       doomsday conv import <file.json>\n"
                    "       doomsday conv delete <id>\n");
        return 0;
    }
    ConversationStore store(cfg.conversations_dir());
    const std::string& sub = args[0];
    bool json = g.json;
    for (size_t i = 1; i < args.size(); ++i) if (args[i] == "--json") json = true;
    if (sub == "list") {
        auto list = store.list();
        if (json) {
            Json arr = Json::array();
            for (const auto& c : list) {
                Json j = Json::object();
                j["id"] = c.id;
                j["title"] = c.title;
                j["model"] = c.model;
                j["created_at"] = c.created_at;
                j["updated_at"] = c.updated_at;
                j["messages"] = c.messages.size();
                arr.push_back(j);
            }
            Json root = Json::object();
            root["conversations_dir"] = cfg.conversations_dir();
            root["conversations"] = arr;
            emit(root);
            return 0;
        }
        if (list.empty()) {
            std::printf("No conversations in %s\n", cfg.conversations_dir().c_str());
            return 0;
        }
        std::printf("%-28s %-20s %-7s %s\n", "ID", "UPDATED", "MSGS", "TITLE");
        for (const auto& c : list) {
            std::printf("%-28s %-20s %-7zu %s\n", c.id.c_str(), c.updated_at.c_str(), c.messages.size(), c.title.c_str());
        }
        return 0;
    }
    if (sub == "show") {
        if (args.size() < 2) return fail("conv show needs a conversation id");
        Conversation c;
        std::string err;
        if (!store.load(args[1], c, &err)) return fail(err);
        if (json) { emit(c.to_json()); return 0; }
        std::printf("ID: %s\nTitle: %s\nModel: %s\nCreated: %s\nUpdated: %s\n\n", c.id.c_str(), c.title.c_str(),
                    c.model.c_str(), c.created_at.c_str(), c.updated_at.c_str());
        for (const auto& m : c.messages) {
            std::printf("[%s] %s:\n%s\n\n", m.timestamp.c_str(), m.role.c_str(), m.content.c_str());
        }
        return 0;
    }
    if (sub == "export") {
        if (args.size() < 2) return fail("conv export needs a conversation id");
        std::string id = args[1], format = "md", out = "-";
        for (size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "--format" || args[i] == "-f") {
                if (!need_value(args, i, format)) return fail("--format needs a value");
            } else if (args[i] == "--out" || args[i] == "-o") {
                if (!need_value(args, i, out)) return fail("--out needs a value");
            } else if (args[i] != "--json") {
                return fail("unknown option for conv export: " + args[i]);
            }
        }
        std::string err;
        if (!store.export_to(id, format, out, &err)) return fail(err);
        if (out != "-") std::printf("Exported %s to %s\n", id.c_str(), out.c_str());
        return 0;
    }
    if (sub == "import") {
        if (args.size() < 2) return fail("conv import needs a file path");
        Conversation c;
        std::string err;
        if (!store.import_file(args[1], c, &err)) return fail(err);
        if (json) { emit(c.to_json()); return 0; }
        std::printf("Imported conversation as %s (%zu messages)\n", c.id.c_str(), c.messages.size());
        return 0;
    }
    if (sub == "delete") {
        if (args.size() < 2) return fail("conv delete needs a conversation id");
        std::string err;
        if (!store.remove(args[1], &err)) return fail(err);
        std::printf("Deleted conversation %s\n", args[1].c_str());
        return 0;
    }
    return fail("unknown conv subcommand: " + sub);
}

int cmd_config(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    (void)g;
    if (args.empty() || args[0] == "--help" || args[0] == "-h") {
        std::printf("Usage: doomsday config show [--json]\n"
                    "       doomsday config path\n"
                    "       doomsday config get <key>\n"
                    "       doomsday config set <key> <value>\n"
                    "       doomsday config add-model-dir <dir>\n"
                    "       doomsday config remove-model-dir <dir>\n"
                    "Keys: network_isolation, allow_ram_overcommit, context_strategy, defaults.<n_ctx|threads|gpu_layers|max_tokens|temperature|top_k|top_p|min_p|repeat_penalty|repeat_last_n|seed|use_chat_template|system_prompt>\n");
        return 0;
    }
    const std::string& sub = args[0];
    if (sub == "path") {
        std::printf("%s\n", cfg.file_path.c_str());
        return 0;
    }
    if (sub == "show") {
        for (const auto& a : args) if (a == "--json") { emit(cfg.to_json()); return 0; }
        std::printf("data_dir: %s\n", cfg.data_dir.c_str());
        std::printf("config_file: %s\n", cfg.file_path.c_str());
        std::printf("model_dirs:\n");
        for (const auto& d : cfg.model_dirs) std::printf("  - %s%s\n", d.c_str(), is_directory(d) ? "" : " (missing)");
        std::printf("network_isolation: %s\n", cfg.network_isolation ? "true" : "false");
        std::printf("allow_ram_overcommit: %s\n", cfg.allow_ram_overcommit ? "true" : "false");
        std::printf("context_strategy: %s\n", cfg.context_strategy.c_str());
        std::printf("last_model: %s\n", cfg.last_model.c_str());
        std::printf("defaults:\n%s", cfg.defaults.to_json().dump(2).c_str());
        std::printf("\n");
        return 0;
    }
    if (sub == "get") {
        if (args.size() < 2) return fail("config get needs a key");
        std::string key = args[1];
        if (key.rfind("defaults.", 0) != 0 && cfg.get_key(key).empty() && cfg.get_key("defaults." + key).empty()) {
            return fail("unknown config key: " + key);
        }
        std::string v = cfg.get_key(key);
        if (v.empty() && key.rfind("defaults.", 0) != 0) v = cfg.get_key("defaults." + key);
        std::printf("%s\n", v.c_str());
        return 0;
    }
    if (sub == "set") {
        if (args.size() < 3) return fail("config set needs <key> <value>");
        Config c = cfg;
        std::string err;
        if (!c.set_key(args[1], args[2], &err)) return fail(err);
        if (!c.save(&err)) return fail(err);
        std::printf("Set %s = %s in %s\n", args[1].c_str(), args[2].c_str(), c.file_path.c_str());
        return 0;
    }
    if (sub == "add-model-dir" || sub == "remove-model-dir") {
        if (args.size() < 2) return fail(sub + " needs a directory");
        Config c = cfg;
        std::string dir = sub == "add-model-dir" ? absolute_path(expand_user(args[1])) : expand_user(args[1]);
        if (sub == "add-model-dir") {
            if (!is_directory(dir)) std::fprintf(stderr, "warning: directory does not exist now: %s\n", dir.c_str());
            bool found = false;
            for (const auto& d : c.model_dirs) if (absolute_path(d) == dir) found = true;
            if (!found) c.model_dirs.push_back(dir);
        } else {
            std::vector<std::string> kept;
            for (const auto& d : c.model_dirs) {
                if (absolute_path(d) != absolute_path(dir) && d != args[1]) kept.push_back(d);
            }
            if (kept.size() == c.model_dirs.size()) return fail("model directory is not configured: " + args[1]);
            c.model_dirs = kept;
        }
        std::string err;
        if (!c.save(&err)) return fail(err);
        std::printf("%s %s\n", sub == "add-model-dir" ? "Added model directory:" : "Removed model directory:", dir.c_str());
        return 0;
    }
    return fail("unknown config subcommand: " + sub);
}

int cmd_profile(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    if (args.empty() || args[0] == "--help" || args[0] == "-h") {
        std::printf("Usage: doomsday profile show <model> [--json]\n"
                    "       doomsday profile set <model> <key> <value>\n"
                    "       doomsday profile reset <model>\n"
                    "Keys: n_ctx threads gpu_layers max_tokens temperature top_k top_p min_p repeat_penalty repeat_last_n seed use_chat_template system_prompt\n");
        return 0;
    }
    const std::string& sub = args[0];
    if (sub == "show") {
        if (args.size() < 2) return fail("profile show needs a model");
        ModelEntry e;
        std::string err;
        if (!resolve_model(cfg, g, args[1], e, err)) return fail(err);
        ModelProfile p = cfg.profile_for(e.path);
        bool json = false;
        for (const auto& a : args) if (a == "--json") json = true;
        if (json) { emit(p.to_json()); return 0; }
        std::printf("Profile for %s (%s)\n%s\n", e.filename.c_str(), cfg.profile_key(e.path).c_str(), p.to_json().dump(2).c_str());
        return 0;
    }
    if (sub == "set") {
        if (args.size() < 4) return fail("profile set needs <model> <key> <value>");
        ModelEntry e;
        std::string err;
        if (!resolve_model(cfg, g, args[1], e, err)) return fail(err);
        ModelProfile p = cfg.profile_for(e.path);
        if (!Config::parse_profile_value(args[2], join(std::vector<std::string>(args.begin() + 3, args.end()), " "), p, &err)) return fail(err);
        if (!cfg.save_profile(e.path, p, &err)) return fail(err);
        std::printf("Saved profile for %s\n", e.filename.c_str());
        return 0;
    }
    if (sub == "reset") {
        if (args.size() < 2) return fail("profile reset needs a model");
        ModelEntry e;
        std::string err;
        if (!resolve_model(cfg, g, args[1], e, err)) return fail(err);
        cfg.delete_profile(e.path);
        std::printf("Reset profile for %s (defaults apply)\n", e.filename.c_str());
        return 0;
    }
    return fail("unknown profile subcommand: " + sub);
}

int cmd_knowledge(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    (void)g;
    KnowledgeLibrary lib(cfg.knowledge_dir());
    if (args.empty() || args[0] == "--help" || args[0] == "-h") {
        std::printf("Usage: doomsday knowledge list\n"
                    "       doomsday knowledge search <text...>\n"
                    "       doomsday knowledge show <relative-path>\n"
                    "Library directory: %s\n"
                    "Supported: .txt .md .markdown .html .htm .org .rst (PDF and EPUB are planned, not implemented).\n",
                    lib.root().c_str());
        return 0;
    }
    const std::string& sub = args[0];
    if (sub == "list") {
        auto docs = lib.list();
        if (!lib.exists()) {
            std::printf("Knowledge library directory does not exist: %s\n", lib.root().c_str());
            return 0;
        }
        if (docs.empty()) { std::printf("No supported documents in %s\n", lib.root().c_str()); return 0; }
        for (const auto& d : docs) std::printf("%-12s %10s  %s\n", d.kind.c_str(), format_bytes(d.bytes).c_str(), d.path.c_str());
        return 0;
    }
    if (sub == "search") {
        if (args.size() < 2) return fail("knowledge search needs search text");
        std::string q = join(std::vector<std::string>(args.begin() + 1, args.end()), " ");
        auto hits = lib.search(q);
        if (hits.empty()) { std::printf("No matches for: %s\n", q.c_str()); return 0; }
        for (const auto& h : hits) std::printf("%s:%d  %s\n", h.path.c_str(), h.line, h.excerpt.c_str());
        return 0;
    }
    if (sub == "show") {
        if (args.size() < 2) return fail("knowledge show needs a document path");
        std::string text, err;
        if (!lib.read_document(args[1], text, &err)) return fail(err);
        std::fwrite(text.data(), 1, text.size(), stdout);
        if (text.empty() || text.back() != '\n') std::printf("\n");
        return 0;
    }
    return fail("unknown knowledge subcommand: " + sub);
}

static KbConfig load_kb_config(const Config& cfg) {
    KbConfig c;
    std::string path = path_join(cfg.knowledge_dir(), "kb_config.json");
    std::string text, err;
    if (read_file(path, text, &err)) {
        Json j; std::string e;
        if (Json::parse(text, j, &e)) c = KbConfig::from_json(j);
    }
    return c;
}

static void save_kb_config(const Config& cfg, const KbConfig& c) {
    make_dirs(cfg.knowledge_dir());
    write_file_atomic(path_join(cfg.knowledge_dir(), "kb_config.json"), c.to_json().dump(2), nullptr);
}

static std::unique_ptr<Embedder> make_kb_embedder(const KbConfig& cfg) {
    std::string err;
    return make_embedder(cfg.embedder, &err);
}

static std::string join_strings(const std::vector<std::string>& v, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

int cmd_kb(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    (void)g;
    if (args.empty() || args[0] == "--help" || args[0] == "-h") {
        std::printf("Usage: doomsday kb <subcommand>\n"
                    "  collections list|create <name> [description]|delete <name>\n"
                    "  import <path> [--collection NAME] [--tags TAGS]\n"
                    "  import-url <url> [--collection NAME]\n"
                    "  import-urls <file> [--collection NAME]\n"
                    "  crawl <url> [--depth N] [--pages N] [--delay MS] [--collection NAME]\n"
                    "  feed <url> [--collection NAME] [--pages N]\n"
                    "  sitemap <url> [--collection NAME] [--pages N]\n"
                    "  repo <git-url> [--collection NAME]\n"
                    "  search <text...>\n"
                    "  retrieve <text...>\n"
                    "  sources list\n"
                    "  sync [source-id]\n"
                    "  stats\n"
                    "  export <dir>\n"
                    "  import-library <dir>\n"
                    "  config show\n"
                    "Knowledge base root: %s\n",
                    cfg.knowledge_dir().c_str());
        return 0;
    }
    KnowledgeStore store(cfg.knowledge_dir());
    std::string init_err;
    if (!store.init(&init_err)) return fail(init_err);
    std::string sub = args[0];
    if (sub == "config") {
        if (args.size() >= 2 && args[1] == "show") {
            KbConfig c = load_kb_config(cfg);
            std::printf("%s\n", c.to_json().dump(2).c_str());
            return 0;
        }
        return fail("unknown kb config subcommand");
    }
    if (sub == "collections") {
        if (args.size() < 2) return fail("kb collections needs a subcommand");
        if (args[1] == "list") {
            auto cols = store.list_collections();
            for (const auto& c : cols) std::printf("%s  %s\n", c.id.c_str(), c.name.c_str());
            if (cols.empty()) std::printf("(no collections)\n");
            return 0;
        }
        if (args[1] == "create") {
            if (args.size() < 3) return fail("kb collections create needs a name");
            std::string name = args[2];
            std::string desc = args.size() > 3 ? join_strings(std::vector<std::string>(args.begin() + 3, args.end()), " ") : "";
            KbCollection c;
            std::string err;
            if (!store.create_collection(c, name, desc, &err)) return fail(err);
            std::printf("created collection %s (%s)\n", c.name.c_str(), c.id.c_str());
            return 0;
        }
        if (args[1] == "delete") {
            if (args.size() < 3) return fail("kb collections delete needs a name");
            KbCollection c;
            std::string err;
            if (!store.find_collection(args[2], c, &err)) return fail(err);
            if (!store.delete_collection(c.id, &err)) return fail(err);
            std::printf("deleted collection %s\n", args[2].c_str());
            return 0;
        }
        return fail("unknown kb collections subcommand");
    }
    if (sub == "sources") {
        auto srcs = store.list_sources();
        for (const auto& s : srcs) std::printf("%s  %-8s  %s  %s\n", s.id.c_str(), s.type.c_str(), s.url.c_str(), s.status.c_str());
        if (srcs.empty()) std::printf("(no sources)\n");
        return 0;
    }
    if (sub == "stats") {
        KbStoreStats st = store.stats();
        std::printf("collections=%d documents=%d chunks=%d versions=%d sources=%d embeddings=%d db_bytes=%llu library_bytes=%llu\n",
                    st.collections, st.documents, st.chunks, st.versions, st.sources, st.embedding_rows,
                    (unsigned long long)st.db_bytes, (unsigned long long)st.library_bytes);
        return 0;
    }
    if (sub == "export") {
        if (args.size() < 2) return fail("kb export needs a directory");
        std::string err;
        if (!store.export_library(args[1], &err)) return fail(err);
        std::printf("exported knowledge base to %s\n", args[1].c_str());
        return 0;
    }
    if (sub == "import-library") {
        if (args.size() < 2) return fail("kb import-library needs a directory");
        std::string err;
        if (!store.import_library(args[1], true, &err)) return fail(err);
        std::printf("imported knowledge base from %s\n", args[1].c_str());
        return 0;
    }
    if (sub == "sync") {
        KbConfig c = load_kb_config(cfg);
        auto emb = make_kb_embedder(c);
        std::string sid = args.size() > 1 ? args[1] : "";
        AcquireReport rep = kb_sync_sources(store, sid, emb.get(), c, nullptr);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    rep.fetched, rep.added, rep.updated, rep.unchanged, rep.duplicates, rep.skipped, rep.failed);
        for (const auto& m : rep.messages) std::printf("  %s\n", m.c_str());
        return rep.failed ? 1 : 0;
    }

    // Parse common options.
    auto get_opt = [&](const std::string& name) -> std::string {
        for (size_t i = 1; i + 1 < args.size(); ++i) {
            if (args[i] == name) return args[i + 1];
        }
        return "";
    };
    std::string collection = get_opt("--collection");
    if (collection.empty()) collection = "general";
    std::string tags = get_opt("--tags");
    int depth = 1;
    int pages = 25;
    int delay = 500;
    std::string dv = get_opt("--depth"); if (!dv.empty()) depth = std::stoi(dv);
    std::string pv = get_opt("--pages"); if (!pv.empty()) pages = std::stoi(pv);
    std::string delv = get_opt("--delay"); if (!delv.empty()) delay = std::stoi(delv);

    KbConfig c = load_kb_config(cfg);
    auto emb = make_kb_embedder(c);

    if (sub == "import") {
        if (args.size() < 2) return fail("kb import needs a path");
        IngestOptions io; io.collection = collection; io.tags = tags;
        if (fs::is_directory(absolute_path(expand_user(args[1])))) {
            int n = 0;
            for (auto& e : fs::recursive_directory_iterator(absolute_path(expand_user(args[1])))) {
                if (!e.is_regular_file()) continue;
                IngestResult r = kb_ingest_file(store, e.path().string(), io, emb.get(), c);
                if (r.ok) { ++n; std::printf("IMPORTED %s (%d chunks)\n", e.path().filename().string().c_str(), r.chunks); }
                else std::fprintf(stderr, "FAILED %s: %s\n", e.path().string().c_str(), r.error.c_str());
            }
            std::printf("imported %d files\n", n);
        } else {
            IngestResult r = kb_ingest_file(store, args[1], io, emb.get(), c);
            if (!r.ok) return fail(r.error);
            std::printf("imported %s (%d chunks)\n", args[1].c_str(), r.chunks);
        }
        return 0;
    }
    if (sub == "import-url") {
        if (args.size() < 2) return fail("kb import-url needs a url");
        CrawlOptions o; o.collection = collection; o.tags = tags; o.timeout_sec = 30; o.max_retries = 1;
        AcquireResult r = kb_acquire_url(store, args[1], o, emb.get(), c);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    r.report.fetched, r.report.added, r.report.updated, r.report.unchanged, r.report.duplicates, r.report.skipped, r.report.failed);
        for (const auto& m : r.report.messages) std::printf("  %s\n", m.c_str());
        if (!r.error.empty()) std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return r.error.empty() && r.report.failed == 0 ? 0 : 1;
    }
    if (sub == "import-urls") {
        if (args.size() < 2) return fail("kb import-urls needs a file");
        CrawlOptions o; o.collection = collection; o.tags = tags; o.max_pages = 1000; o.timeout_sec = 30; o.max_retries = 1;
        AcquireReport rep = kb_import_url_list(store, args[1], o, emb.get(), c);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    rep.fetched, rep.added, rep.updated, rep.unchanged, rep.duplicates, rep.skipped, rep.failed);
        for (const auto& m : rep.messages) std::printf("  %s\n", m.c_str());
        return rep.failed ? 1 : 0;
    }
    if (sub == "crawl") {
        if (args.size() < 2) return fail("kb crawl needs a url");
        CrawlOptions o; o.collection = collection; o.tags = tags; o.max_depth = depth; o.max_pages = pages; o.delay_ms = delay; o.timeout_sec = 30; o.max_retries = 1;
        AcquireResult r = kb_crawl_site(store, args[1], o, emb.get(), c);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    r.report.fetched, r.report.added, r.report.updated, r.report.unchanged, r.report.duplicates, r.report.skipped, r.report.failed);
        for (const auto& m : r.report.messages) std::printf("  %s\n", m.c_str());
        if (!r.error.empty()) std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return r.error.empty() && r.report.failed == 0 ? 0 : 1;
    }
    if (sub == "feed") {
        if (args.size() < 2) return fail("kb feed needs a url");
        CrawlOptions o; o.collection = collection; o.tags = tags; o.max_pages = pages; o.timeout_sec = 30; o.max_retries = 1;
        AcquireResult r = kb_acquire_feed(store, args[1], o, emb.get(), c);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    r.report.fetched, r.report.added, r.report.updated, r.report.unchanged, r.report.duplicates, r.report.skipped, r.report.failed);
        for (const auto& m : r.report.messages) std::printf("  %s\n", m.c_str());
        if (!r.error.empty()) std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return r.error.empty() && r.report.failed == 0 ? 0 : 1;
    }
    if (sub == "sitemap") {
        if (args.size() < 2) return fail("kb sitemap needs a url");
        CrawlOptions o; o.collection = collection; o.tags = tags; o.max_pages = pages; o.timeout_sec = 30; o.max_retries = 1;
        AcquireResult r = kb_acquire_sitemap(store, args[1], o, emb.get(), c);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    r.report.fetched, r.report.added, r.report.updated, r.report.unchanged, r.report.duplicates, r.report.skipped, r.report.failed);
        for (const auto& m : r.report.messages) std::printf("  %s\n", m.c_str());
        if (!r.error.empty()) std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return r.error.empty() && r.report.failed == 0 ? 0 : 1;
    }
    if (sub == "repo") {
        if (args.size() < 2) return fail("kb repo needs a git url");
        CrawlOptions o; o.collection = collection; o.tags = tags; o.timeout_sec = 60; o.max_retries = 1;
        AcquireResult r = kb_acquire_repo(store, args[1], o, emb.get(), c);
        std::printf("fetched=%d added=%d updated=%d unchanged=%d duplicates=%d skipped=%d failed=%d\n",
                    r.report.fetched, r.report.added, r.report.updated, r.report.unchanged, r.report.duplicates, r.report.skipped, r.report.failed);
        for (const auto& m : r.report.messages) std::printf("  %s\n", m.c_str());
        if (!r.error.empty()) std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return r.error.empty() && r.report.failed == 0 ? 0 : 1;
    }
    if (sub == "search") {
        if (args.size() < 2) return fail("kb search needs text");
        std::string q = join_strings(std::vector<std::string>(args.begin() + 1, args.end()), " ");
        auto hits = store.sparse_search(q, {}, 50, nullptr);
        if (hits.empty()) { std::printf("No matches for: %s\n", q.c_str()); return 0; }
        std::vector<int> ids;
        for (const auto& h : hits) ids.push_back(h.chunk_id);
        auto chunks = store.fetch_chunks(ids, nullptr);
        std::map<int, KbChunkRecord> by;
        for (const auto& ch : chunks) by[ch.id] = ch;
        for (const auto& h : hits) {
            std::string txt;
            auto it = by.find(h.chunk_id);
            if (it != by.end()) txt = it->second.text;
            if (txt.size() > 160) txt.resize(160);
            std::printf("chunk %d  score=%.4f  %s\n", h.chunk_id, h.score, txt.c_str());
        }
        return 0;
    }
    if (sub == "retrieve") {
        if (args.size() < 2) return fail("kb retrieve needs text");
        std::string q = join_strings(std::vector<std::string>(args.begin() + 1, args.end()), " ");
        RetrieveOptions ro;
        RetrievalResult rr = kb_retrieve(store, q, c, ro, emb.get());
        if (!rr.ok) return fail(rr.error);
        std::printf("mode=%s passages=%zu candidates=%zu\n", rr.mode.c_str(), rr.passages.size(), rr.candidates.size());
        for (const auto& p : rr.passages) {
            std::printf("[%d] score=%.4f %s\n    %s\n", p.chunk_id, p.combined_score, p.title.c_str(), p.text.substr(0, 240).c_str());
        }
        std::printf("%s", kb_format_citations_text(rr.passages).c_str());
        return 0;
    }
    if (sub == "search-provider") {
        if (args.size() < 2) return fail("kb search-provider needs a query");
        std::string q = join_strings(std::vector<std::string>(args.begin() + 1, args.end()), " ");
        std::vector<std::string> urls; std::string err;
        if (!kb_search_provider(q, c, urls, &err)) return fail(err);
        for (const auto& u : urls) std::printf("%s\n", u.c_str());
        return 0;
    }
    return fail("unknown kb subcommand: " + sub);
}

int cmd_diagnostics(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    bool json = g.json;
    for (const auto& a : args) {
        if (a == "--json") json = true;
        else if (a == "--help" || a == "-h") { std::printf("Usage: doomsday diagnostics [--json]\n"); return 0; }
        else return fail("unknown option for diagnostics: " + a);
    }
    if (json) emit(diagnostics_json(cfg));
    else std::fputs(diagnostics_text(cfg).c_str(), stdout);
    return 0;
}

int cmd_network_audit(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    (void)cfg;
    bool json = g.json;
    for (const auto& a : args) {
        if (a == "--json") json = true;
        else if (a == "--help" || a == "-h") {
            std::printf("Usage: doomsday [--isolate-network] network-audit [--json]\n"
                        "Reports whether network isolation is active, runs an AF_INET/AF_INET6 socket self-test,\n"
                        "and lists loaded libraries that can provide networking.\n");
            return 0;
        } else return fail("unknown option for network-audit: " + a);
    }
    bool supported = network_block_supported();
    bool active = seccomp_filter_active();
    std::string detail;
    bool selftest_ok = false;
    if (active) selftest_ok = network_block_selftest(&detail);
    else detail = "isolation is not active in this process (restart with the --isolate-network flag or network_isolation=true)\n";
    auto libs = linked_network_libraries();

    if (json) {
        Json j = Json::object();
        j["supported"] = supported;
        j["isolation_active"] = active;
        j["selftest_ok"] = selftest_ok;
        j["selftest_detail"] = detail;
        Json l = Json::array();
        for (const auto& n : libs) l.push_back(n);
        j["loaded_network_libraries"] = l;
        j["note"] = "Application-level check only. Verify independently with: strace -f -e trace=network";
        emit(j);
        return 0;
    }
    std::printf("Network isolation supported : %s\n", supported ? "yes (Linux seccomp, IP socket blocking)" : "no");
    std::printf("Network isolation active    : %s\n", active ? "yes" : "no");
    std::printf("Socket self-test            : %s\n%s", active ? (selftest_ok ? "PASS" : "FAIL") : "skipped", detail.c_str());
    std::printf("Loaded network libraries    : ");
    if (libs.empty()) std::printf("none detected\n");
    else {
        std::printf("\n");
        for (const auto& n : libs) std::printf("  - %s\n", n.c_str());
    }
    std::printf("\nIndependent verification (optional):\n"
                "  strace -f -e trace=network -o net.log doomsday run -m <model> -p \"hello\" --ctx 512 -n 4\n"
                "  grep -E 'socket|connect|sendto|recvfrom' net.log\n"
                "With --isolate-network no AF_INET/AF_INET6/AF_PACKET socket can be created in this process.\n");
    return active ? (selftest_ok ? 0 : 4) : 0;
}

int find_docs_dir(std::string& out) {
    std::vector<std::string> cands;
    if (const char* e = std::getenv("DOOMSDAY_DOCS_DIR"); e && *e) cands.push_back(e);
    std::string exe = executable_dir();
    cands.push_back(path_join(path_join(exe, ".."), "documentation"));
    cands.push_back(path_join(path_join(exe, ".."), "docs"));
    cands.push_back(path_join(path_join(exe, "../.."), "documentation"));
    cands.push_back(path_join(path_join(exe, "../.."), "docs"));
    cands.push_back(path_join(path_join(exe, ".."), "share/doomsday/docs"));
    cands.push_back(path_join(exe, "docs"));
    cands.push_back("docs");
    for (const auto& c : cands) {
        if (is_directory(c)) { out = absolute_path(c); return 1; }
    }
    return 0;
}

int cmd_docs(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    (void)cfg; (void)g;
    std::string dir;
    if (!find_docs_dir(dir)) return fail("cannot find offline documentation directory (set DOOMSDAY_DOCS_DIR)");
    if (args.empty()) {
        std::printf("Offline documentation directory: %s\n\nFiles:\n", dir.c_str());
        std::error_code ec;
        std::vector<std::string> names;
        for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
            if (ent.is_regular_file()) names.push_back(ent.path().filename().string());
        }
        std::sort(names.begin(), names.end());
        for (const auto& n : names) std::printf("  %s\n", n.c_str());
        std::printf("\nRead one with: doomsday docs <name>\n");
        return 0;
    }
    if (args[0] == "--help" || args[0] == "-h") {
        std::printf("Usage: doomsday docs [file-name]\nPrints the documentation directory or one documentation file.\n");
        return 0;
    }
    std::string name = args[0];
    if (name.find('/') != std::string::npos || name.find("..") != std::string::npos) return fail("doc name must be a plain file name");
    std::string path = path_join(dir, name);
    std::string text, err;
    if (!read_file(path, text, &err)) return fail(err);
    std::fwrite(text.data(), 1, text.size(), stdout);
    return 0;
}

int cmd_verify_package(const Config& cfg, const GlobalOpts& g, const std::vector<std::string>& args) {
    (void)cfg; (void)g;
    std::string dir;
    bool json = g.json;
    for (const auto& a : args) {
        if (a == "--json") json = true;
        else if (a == "--help" || a == "-h") { std::printf("Usage: doomsday verify-package <DOOMSDAY dir> [--json]\n"); return 0; }
        else if (a.empty() || a[0] == '-') return fail("unknown option for verify-package: " + a);
        else if (dir.empty()) dir = a;
        else return fail("unexpected argument: " + a);
    }
    if (dir.empty()) return fail("verify-package needs a package directory");
    dir = absolute_path(expand_user(dir));
    std::string sums_path = path_join(dir, "SHA256SUMS");
    std::string text, err;
    if (!read_file(sums_path, text, &err)) return fail(err);
    size_t ok = 0, mismatch = 0, missing = 0;
    std::vector<std::string> failures;
    std::vector<std::string> lines = split(text, '\n');
    for (const auto& raw : lines) {
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        size_t sep = line.find("  ");
        size_t skip = 2;
        if (sep == std::string::npos) {
            // Accept "hash *path" as well.
            sep = line.find(" *");
            skip = 2;
            if (sep == std::string::npos) {
                // Accept "hash path" (single space).
                sep = line.find(' ');
                skip = 1;
                if (sep == std::string::npos) { ++mismatch; failures.push_back("malformed line: " + line); continue; }
            }
        }
        std::string expected = to_lower(trim(line.substr(0, sep)));
        std::string rel = trim(line.substr(sep + skip));
        if (rel.rfind("./", 0) == 0) rel = rel.substr(2);
        std::string full = path_join(dir, rel);
        if (!file_exists(full)) {
            ++missing;
            failures.push_back("MISSING: " + rel);
            continue;
        }
        std::string actual;
        if (!Sha256::file_hex(full, actual)) {
            ++mismatch;
            failures.push_back("UNREADABLE: " + rel);
            continue;
        }
        if (actual != expected) {
            ++mismatch;
            failures.push_back("MISMATCH: " + rel + " expected " + expected + " got " + actual);
        } else {
            ++ok;
        }
    }
    if (json) {
        Json j = Json::object();
        j["dir"] = dir;
        j["ok"] = ok;
        j["mismatch"] = mismatch;
        j["missing"] = missing;
        j["passed"] = mismatch == 0 && missing == 0;
        Json f = Json::array();
        for (const auto& s : failures) f.push_back(s);
        j["failures"] = f;
        emit(j);
    } else {
        std::printf("Verified package: %s\n", dir.c_str());
        std::printf("Files OK: %zu, mismatched: %zu, missing: %zu\n", ok, mismatch, missing);
        for (const auto& s : failures) std::printf("  %s\n", s.c_str());
        std::printf("Result: %s\n", (mismatch == 0 && missing == 0) ? "PASS" : "FAIL");
    }
    return (mismatch == 0 && missing == 0) ? 0 : 5;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> all;
    for (int i = 1; i < argc; ++i) all.push_back(argv[i]);

    GlobalOpts g;
    std::string command;
    std::vector<std::string> args;
    for (size_t i = 0; i < all.size(); ++i) {
        const std::string& a = all[i];
        if (!command.empty()) {
            args.push_back(a);
            continue;
        }
        if (a == "--help" || a == "-h") { print_usage(); return 0; }
        if (a == "--version") { std::printf("PROJECT DOOMSDAY %s\n", app_version_string().c_str()); return 0; }
        if (a == "--json") { g.json = true; continue; }
        if (a == "--isolate-network") { g.isolate_requested = true; continue; }
        if (a == "--data-dir") {
            if (!need_value(all, i, g.data_dir)) return fail("--data-dir needs a value");
            continue;
        }
        if (a == "--model-dir") {
            std::string v;
            if (!need_value(all, i, v)) return fail("--model-dir needs a value");
            g.model_dirs.push_back(v);
            continue;
        }
        if (!a.empty() && a[0] == '-' && a != "-") return fail("unknown global option: " + a);
        command = a;
    }
    if (command.empty()) { print_usage(); return 1; }

    Config cfg;
    if (!g.data_dir.empty()) {
        cfg.data_dir = absolute_path(expand_user(g.data_dir));
        cfg.file_path = path_join(cfg.data_dir, "config.json");
    }
    std::string cfg_err;
    if (!cfg.load(&cfg_err)) {
        std::fprintf(stderr, "warning: %s (using defaults)\n", cfg_err.c_str());
    }

    // Optional network isolation. Activated before any command logic runs.
    if (g.isolate_requested || cfg.network_isolation) {
        std::string err;
        if (!install_network_block(&err)) {
            return fail("network isolation could not be enabled: " + err, 2);
        }
    }

    if (command == "version") { std::printf("PROJECT DOOMSDAY %s\n", app_version_string().c_str()); return 0; }
    if (command == "models") return cmd_models(cfg, g, args);
    if (command == "inspect") return cmd_inspect(cfg, g, args);
    if (command == "verify") return cmd_verify(cfg, g, args);
    if (command == "run") return cmd_run(cfg, g, args);
    if (command == "chat") return cmd_chat(cfg, g, args);
    if (command == "conv") return cmd_conv(cfg, g, args);
    if (command == "config") return cmd_config(cfg, g, args);
    if (command == "profile") return cmd_profile(cfg, g, args);
    if (command == "knowledge") return cmd_knowledge(cfg, g, args);
    if (command == "kb") return cmd_kb(cfg, g, args);
    if (command == "diagnostics") return cmd_diagnostics(cfg, g, args);
    if (command == "network-audit") return cmd_network_audit(cfg, g, args);
    if (command == "verify-package") return cmd_verify_package(cfg, g, args);
    if (command == "docs") return cmd_docs(cfg, g, args);
    return fail("unknown command: " + command + " (run 'doomsday --help')");
}
