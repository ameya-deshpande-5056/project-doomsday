#include "registry.hpp"
#include "util.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

namespace fs = std::filesystem;

namespace dd {

namespace {
const std::regex kSplitRe("-([0-9]{5})-of-([0-9]{5})\\.gguf$", std::regex::icase);
}

bool is_split_continuation(const std::string& filename) {
    std::smatch m;
    if (!std::regex_search(filename, m, kSplitRe)) return false;
    int idx = 0;
    if (!parse_int(m[1].str(), idx)) return false;
    return idx > 1;
}

std::string ModelEntry::name() const {
    if (gguf.valid) {
        std::string n = gguf.name();
        if (!n.empty()) return n;
    }
    // Strip .gguf
    std::string n = filename;
    if (n.size() > 5 && to_lower(n.substr(n.size() - 5)) == ".gguf") n.resize(n.size() - 5);
    return n;
}

std::string ModelEntry::arch() const { return gguf.valid ? gguf.architecture() : ""; }
std::string ModelEntry::quant() const { return gguf.valid ? gguf.quantization() : ""; }

ModelEntry ModelRegistry::inspect_file(const std::string& path, bool include_metadata) {
    ModelEntry e;
    e.path = absolute_path(path);
    e.filename = path_basename(e.path);
    std::error_code ec;
    auto st = fs::status(e.path, ec);
    e.exists = !ec && fs::exists(st);
    if (!e.exists) {
        e.error = "file not found: " + e.path;
        return e;
    }
    if (!fs::is_regular_file(e.path, ec)) {
        e.error = "not a regular file: " + e.path;
        return e;
    }
    e.size_bytes = fs::file_size(e.path, ec);
    if (ec) e.size_bytes = 0;
    e.is_split_shard = is_split_continuation(e.filename);
    if (include_metadata) {
        e.gguf = parse_gguf(e.path);
        if (!e.gguf.valid) e.error = e.gguf.error;
    } else {
        // Header-only parse still reads metadata; kept simple: always parse header/metadata.
        e.gguf = parse_gguf(e.path);
        if (!e.gguf.valid) e.error = e.gguf.error;
    }
    return e;
}

std::vector<ModelEntry> ModelRegistry::scan(int max_depth) const {
    std::vector<ModelEntry> out;
    std::vector<std::string> seen;
    std::error_code ec;
    for (const auto& raw_dir : dirs_) {
        std::string dir = expand_user(raw_dir);
        if (!is_directory(dir)) continue;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        if (ec) continue;
        for (; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (it.depth() >= max_depth) {
                if (it->is_directory(ec)) it.disable_recursion_pending();
                continue;
            }
            if (!fs::is_regular_file(it->path(), ec)) continue;
            std::string name = it->path().filename().string();
            if (name.size() < 5) continue;
            if (to_lower(name.substr(name.size() - 5)) != ".gguf") continue;
            if (is_split_continuation(name)) continue;
            std::string p = absolute_path(it->path().string());
            if (std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
            seen.push_back(p);
            out.push_back(inspect_file(p));
        }
    }
    std::sort(out.begin(), out.end(), [](const ModelEntry& a, const ModelEntry& b) {
        return to_lower(a.filename) < to_lower(b.filename);
    });
    return out;
}

bool ModelRegistry::resolve(const std::string& query, ModelEntry& out, std::string* err) const {
    // 1. Direct path.
    if (file_exists(query) || file_exists(expand_user(query))) {
        out = inspect_file(query);
        if (out.exists) return true;
    }
    // 2. Search by exact filename, then unique substring.
    std::vector<ModelEntry> matches;
    std::string q = to_lower(query);
    for (const auto& d : dirs_) {
        std::string p = path_join(expand_user(d), query);
        if (file_exists(p)) {
            out = inspect_file(p);
            if (out.exists) return true;
        }
    }
    auto all = scan();
    for (const auto& e : all) {
        if (to_lower(e.filename) == q) {
            out = e;
            return true;
        }
    }
    for (const auto& e : all) {
        if (to_lower(e.filename).find(q) != std::string::npos || to_lower(e.name()).find(q) != std::string::npos) {
            matches.push_back(e);
        }
    }
    if (matches.size() == 1) {
        out = matches[0];
        return true;
    }
    if (matches.empty()) {
        if (err) *err = "model not found: " + query + " (checked model directories)";
    } else {
        std::string list;
        for (size_t i = 0; i < matches.size() && i < 8; ++i) {
            if (i) list += ", ";
            list += matches[i].filename;
        }
        if (err) *err = "model name is ambiguous: " + query + " matches: " + list;
    }
    return false;
}

Json ModelCapabilities::to_json() const {
    Json j = Json::object();
    j["architecture"] = architecture;
    j["name"] = name;
    j["total_parameters"] = static_cast<int64_t>(total_parameters);
    j["active_parameters"] = static_cast<int64_t>(active_parameters);
    j["context_length"] = static_cast<int64_t>(context_length);
    j["quantization"] = quantization;
    Json in = Json::array();
    for (const auto& m : input_modalities) in.push_back(m);
    j["input_modalities"] = in;
    Json out = Json::array();
    for (const auto& m : output_modalities) out.push_back(m);
    j["output_modalities"] = out;
    j["required_backend"] = required_backend;
    j["hardware_acceleration"] = hardware_acceleration;
    Json n = Json::array();
    for (const auto& s : notes) n.push_back(s);
    j["notes"] = n;
    return j;
}

ModelCapabilities model_capabilities(const ModelEntry& entry) {
    ModelCapabilities c;
    c.name = entry.name();
    if (entry.gguf.valid) {
        c.architecture = entry.gguf.architecture();
        c.total_parameters = entry.gguf.parameter_count();
        c.context_length = entry.gguf.context_length();
        c.quantization = entry.gguf.quantization();
    }
    // Only text is recorded as a known modality by default. Other modalities must
    // be discovered from model metadata or backend support, not inferred from names.
    c.input_modalities.push_back("text");
    c.output_modalities.push_back("text");
    if (entry.gguf.has("general.modalities")) {
        // If the model declares modalities, record them verbatim.
        std::string s = entry.gguf.get_string("general.modalities");
        if (!s.empty()) {
            c.input_modalities.clear();
            c.output_modalities.clear();
            // Simple comma-separated list; backend-specific parsing may refine this.
            // Stored as input modalities; output defaults to text unless overridden.
            size_t pos = 0;
            while (pos < s.size()) {
                size_t comma = s.find(',', pos);
                std::string tok = comma == std::string::npos ? s.substr(pos) : s.substr(pos, comma - pos);
                tok = trim(tok);
                if (!tok.empty()) c.input_modalities.push_back(tok);
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            if (c.output_modalities.empty()) c.output_modalities.push_back("text");
        }
    }
    if (!entry.supported()) c.notes.push_back("backend support is not confirmed for this architecture");
    if (entry.gguf.valid && entry.gguf.parameter_count() == 0) c.notes.push_back("parameter count is not available from metadata");
    return c;
}

Json ModelResourceUsage::to_json() const {
    Json j = Json::object();
    j["load_time_ms"] = static_cast<int64_t>(load_time_ms);
    j["peak_rss_bytes"] = static_cast<int64_t>(peak_rss_bytes);
    j["available_bytes_before"] = static_cast<int64_t>(available_bytes_before);
    j["available_bytes_after"] = static_cast<int64_t>(available_bytes_after);
    j["measured_at"] = measured_at;
    return j;
}

ModelResourceUsage ModelResourceUsage::from_json(const Json& j) {
    ModelResourceUsage u;
    u.load_time_ms = j.at("load_time_ms").as_u64();
    u.peak_rss_bytes = j.at("peak_rss_bytes").as_u64();
    u.available_bytes_before = j.at("available_bytes_before").as_u64();
    u.available_bytes_after = j.at("available_bytes_after").as_u64();
    u.measured_at = j.at("measured_at").as_string();
    return u;
}

Json ModelCapabilityRecord::to_json() const {
    Json j = Json::object();
    j["model_path"] = model_path;
    j["capabilities"] = capabilities.to_json();
    j["resource_usage"] = usage.to_json();
    j["stored_at"] = stored_at;
    return j;
}

ModelCapabilityRecord ModelCapabilityRecord::from_json(const Json& j) {
    ModelCapabilityRecord r;
    r.model_path = j.at("model_path").as_string();
    const Json& cj = j.at("capabilities");
    r.capabilities.architecture = cj.at("architecture").as_string();
    r.capabilities.name = cj.at("name").as_string();
    r.capabilities.total_parameters = cj.at("total_parameters").as_u64();
    r.capabilities.active_parameters = cj.at("active_parameters").as_u64();
    r.capabilities.context_length = cj.at("context_length").as_u64();
    r.capabilities.quantization = cj.at("quantization").as_string();
    r.capabilities.required_backend = cj.at("required_backend").as_string();
    r.capabilities.hardware_acceleration = cj.at("hardware_acceleration").as_string();
    for (const auto& m : cj.at("input_modalities").array_items()) r.capabilities.input_modalities.push_back(m.as_string());
    for (const auto& m : cj.at("output_modalities").array_items()) r.capabilities.output_modalities.push_back(m.as_string());
    for (const auto& s : cj.at("notes").array_items()) r.capabilities.notes.push_back(s.as_string());
    r.usage = ModelResourceUsage::from_json(j.at("resource_usage"));
    r.stored_at = j.at("stored_at").as_string();
    return r;
}

std::string model_capability_store_path(const std::string& storage_dir) {
    return path_join(storage_dir, "model-capabilities.json");
}

bool save_model_capability_record(const std::string& storage_dir, const ModelCapabilityRecord& record,
                                 std::string* err) {
    make_dirs(storage_dir);
    std::string path = model_capability_store_path(storage_dir);
    Json root = Json::object();
    std::string existing;
    if (file_exists(path)) {
        std::ifstream in(path);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            std::string parse_err;
            Json parsed = Json::parse(ss.str(), &parse_err);
            if (parsed.is_object()) root = parsed;
        }
    }
    if (!root.contains("models") || !root.at("models").is_object()) root["models"] = Json::object();
    root["models"][record.model_path] = record.to_json();
    return write_file_atomic(path, root.dump(2) + "\n", err);
}

bool load_model_capability_record(const std::string& storage_dir, const std::string& model_path,
                                 ModelCapabilityRecord* out, std::string* err) {
    std::string path = model_capability_store_path(storage_dir);
    if (!file_exists(path)) {
        if (err) *err = "capability store not found: " + path;
        return false;
    }
    std::ifstream in(path);
    if (!in) {
        if (err) *err = "cannot read capability store: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string parse_err;
    Json root = Json::parse(ss.str(), &parse_err);
    if (!root.is_object() || !root.contains("models") || !root.at("models").is_object()) {
        if (err) *err = "invalid capability store: " + parse_err;
        return false;
    }
    const Json& models = root.at("models");
    if (!models.contains(model_path)) {
        if (err) *err = "capability record not found: " + model_path;
        return false;
    }
    if (out) *out = ModelCapabilityRecord::from_json(models.at(model_path));
    return true;
}

std::vector<ModelCapabilityRecord> load_model_capability_records(const std::string& storage_dir, std::string* err) {
    std::vector<ModelCapabilityRecord> out;
    std::string path = model_capability_store_path(storage_dir);
    if (!file_exists(path)) return out;
    std::ifstream in(path);
    if (!in) {
        if (err) *err = "cannot read capability store: " + path;
        return out;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string parse_err;
    Json root = Json::parse(ss.str(), &parse_err);
    if (!root.is_object() || !root.contains("models") || !root.at("models").is_object()) {
        if (err) *err = "invalid capability store: " + parse_err;
        return out;
    }
    for (const auto& kv : root.at("models").object_items()) {
        out.push_back(ModelCapabilityRecord::from_json(kv.second));
    }
    return out;
}

} // namespace dd
