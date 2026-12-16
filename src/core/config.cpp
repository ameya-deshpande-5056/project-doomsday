#include "config.hpp"
#include "util.hpp"

#include <cstdlib>

namespace dd {

Json ModelProfile::to_json() const {
    Json j = Json::object();
    j["n_ctx"] = n_ctx;
    j["threads"] = threads;
    j["gpu_layers"] = gpu_layers;
    j["max_tokens"] = max_tokens;
    j["temperature"] = temperature;
    j["top_k"] = top_k;
    j["top_p"] = top_p;
    j["min_p"] = min_p;
    j["repeat_penalty"] = repeat_penalty;
    j["repeat_last_n"] = repeat_last_n;
    j["seed"] = static_cast<uint64_t>(seed);
    j["use_chat_template"] = use_chat_template;
    j["system_prompt"] = system_prompt;
    return j;
}

void ModelProfile::from_json(const Json& j) {
    if (!j.is_object()) return;
    if (j.contains("n_ctx")) n_ctx = static_cast<uint32_t>(std::max<int64_t>(0, j.at("n_ctx").as_int(n_ctx)));
    if (j.contains("threads")) threads = j.at("threads").as_int32(threads);
    if (j.contains("gpu_layers")) gpu_layers = j.at("gpu_layers").as_int32(gpu_layers);
    if (j.contains("max_tokens")) max_tokens = j.at("max_tokens").as_int32(max_tokens);
    if (j.contains("temperature")) temperature = j.at("temperature").as_double(temperature);
    if (j.contains("top_k")) top_k = j.at("top_k").as_int32(top_k);
    if (j.contains("top_p")) top_p = j.at("top_p").as_double(top_p);
    if (j.contains("min_p")) min_p = j.at("min_p").as_double(min_p);
    if (j.contains("repeat_penalty")) repeat_penalty = j.at("repeat_penalty").as_double(repeat_penalty);
    if (j.contains("repeat_last_n")) repeat_last_n = j.at("repeat_last_n").as_int32(repeat_last_n);
    if (j.contains("seed")) seed = static_cast<uint32_t>(j.at("seed").as_u64(seed));
    if (j.contains("use_chat_template")) use_chat_template = j.at("use_chat_template").as_bool(use_chat_template);
    if (j.contains("system_prompt")) system_prompt = j.at("system_prompt").as_string(system_prompt);
}

Config::Config() : data_dir(default_data_dir()), file_path(path_join(data_dir, "config.json")) {
    model_dirs = {path_join(data_dir, "models"), "models"};
}

std::string Config::conversations_dir() const { return path_join(data_dir, "conversations"); }
std::string Config::profiles_dir() const { return path_join(data_dir, "profiles"); }
std::string Config::knowledge_dir() const { return path_join(data_dir, "knowledge"); }

bool Config::load(std::string* err) {
    file_path = path_join(data_dir, "config.json");
    if (!file_exists(file_path)) return true;
    std::string text;
    if (!read_file(file_path, text, err)) return false;
    Json j;
    if (!Json::parse(text, j, err)) {
        if (err) *err = "config.json: " + *err;
        return false;
    }
    from_json(j);
    return true;
}

bool Config::save(std::string* err) const {
    return write_file_atomic(file_path, to_json().dump(2) + "\n", err);
}

Json Config::to_json() const {
    Json j = Json::object();
    j["version"] = 1;
    Json dirs = Json::array();
    for (const auto& d : model_dirs) dirs.push_back(d);
    j["model_dirs"] = dirs;
    j["defaults"] = defaults.to_json();
    j["network_isolation"] = network_isolation;
    j["allow_ram_overcommit"] = allow_ram_overcommit;
    j["context_strategy"] = context_strategy == "compact" ? "omit_older" : context_strategy;
    j["last_model"] = last_model;
    return j;
}

void Config::from_json(const Json& j) {
    if (!j.is_object()) return;
    if (j.at("model_dirs").is_array()) {
        model_dirs.clear();
        for (const auto& d : j.at("model_dirs").array_items()) model_dirs.push_back(expand_user(d.as_string()));
    }
    if (j.at("defaults").is_object()) defaults.from_json(j.at("defaults"));
    network_isolation = j.at("network_isolation").as_bool(network_isolation);
    allow_ram_overcommit = j.at("allow_ram_overcommit").as_bool(allow_ram_overcommit);
    std::string cs = j.at("context_strategy").as_string(context_strategy);
    if (cs == "compact" || cs == "omit-older" || cs == "omit_older_messages" || cs == "drop_older" || cs == "truncate") cs = "omit_older";
    if (cs != "stop" && cs != "omit_older" && cs != "new_conversation") cs = "stop";
    context_strategy = cs;
    last_model = j.at("last_model").as_string(last_model);
}

std::vector<std::string> Config::effective_model_dirs(const std::vector<std::string>& extra) const {
    std::vector<std::string> out;
    auto add = [&](const std::string& raw) {
        if (raw.empty()) return;
        std::string d = absolute_path(raw);
        for (const auto& e : out) {
            if (e == d) return;
        }
        out.push_back(d);
    };
    for (const auto& d : model_dirs) add(d);
    for (const auto& d : extra) add(d);
    return out;
}

std::string Config::profile_key(const std::string& model_path) const {
    std::string base = path_basename(model_path);
    if (base.size() > 4 && to_lower(base.substr(base.size() - 5)) == ".gguf") base.resize(base.size() - 5);
    return sanitize_filename(base);
}

ModelProfile Config::profile_for(const std::string& model_path) const {
    ModelProfile p = defaults;
    if (model_path.empty()) return p;
    std::string path = path_join(profiles_dir(), profile_key(model_path) + ".json");
    std::string text;
    if (!file_exists(path) || !read_file(path, text)) return p;
    Json j;
    if (!Json::parse(text, j)) return p;
    p.from_json(j);
    return p;
}

bool Config::save_profile(const std::string& model_path, const ModelProfile& profile, std::string* err) const {
    if (model_path.empty()) {
        if (err) *err = "model path is empty";
        return false;
    }
    std::string path = path_join(profiles_dir(), profile_key(model_path) + ".json");
    return write_file_atomic(path, profile.to_json().dump(2) + "\n", err);
}

bool Config::delete_profile(const std::string& model_path) const {
    std::string path = path_join(profiles_dir(), profile_key(model_path) + ".json");
    if (!file_exists(path)) return true;
    return std::remove(path.c_str()) == 0;
}

bool Config::parse_bool(const std::string& value, bool& out) {
    std::string v = to_lower(trim(value));
    if (v == "1" || v == "true" || v == "yes" || v == "on") { out = true; return true; }
    if (v == "0" || v == "false" || v == "no" || v == "off") { out = false; return true; }
    return false;
}

bool Config::parse_profile_value(const std::string& key, const std::string& value, ModelProfile& p, std::string* err) {
    auto fail = [&](const std::string& msg) {
        if (err) *err = msg;
        return false;
    };
    if (key == "n_ctx") {
        int v; if (!parse_int(value, v) || v < 0) return fail("n_ctx must be a non-negative integer");
        p.n_ctx = static_cast<uint32_t>(v);
    } else if (key == "threads") {
        int v; if (!parse_int(value, v) || v < 0) return fail("threads must be a non-negative integer");
        p.threads = v;
    } else if (key == "gpu_layers") {
        int v; if (!parse_int(value, v)) return fail("gpu_layers must be an integer");
        p.gpu_layers = v;
    } else if (key == "max_tokens") {
        int v; if (!parse_int(value, v) || v < 0) return fail("max_tokens must be a non-negative integer (0 = unlimited)");
        p.max_tokens = v;
    } else if (key == "temperature") {
        double v; if (!parse_double(value, v) || v < 0) return fail("temperature must be a non-negative number");
        p.temperature = v;
    } else if (key == "top_k") {
        int v; if (!parse_int(value, v) || v < 0) return fail("top_k must be a non-negative integer");
        p.top_k = v;
    } else if (key == "top_p") {
        double v; if (!parse_double(value, v) || v < 0 || v > 1) return fail("top_p must be between 0 and 1");
        p.top_p = v;
    } else if (key == "min_p") {
        double v; if (!parse_double(value, v) || v < 0 || v > 1) return fail("min_p must be between 0 and 1");
        p.min_p = v;
    } else if (key == "repeat_penalty") {
        double v; if (!parse_double(value, v) || v <= 0) return fail("repeat_penalty must be positive");
        p.repeat_penalty = v;
    } else if (key == "repeat_last_n") {
        int v; if (!parse_int(value, v) || v < 0) return fail("repeat_last_n must be a non-negative integer");
        p.repeat_last_n = v;
    } else if (key == "seed") {
        uint64_t v; if (!parse_u64(value, v)) return fail("seed must be an unsigned integer");
        p.seed = static_cast<uint32_t>(v);
    } else if (key == "use_chat_template") {
        bool v; if (!parse_bool(value, v)) return fail("use_chat_template must be true or false");
        p.use_chat_template = v;
    } else if (key == "system_prompt") {
        p.system_prompt = value;
    } else {
        return fail("unknown profile key: " + key);
    }
    return true;
}

bool Config::set_key(const std::string& key, const std::string& value, std::string* err) {
    if (key == "network_isolation") return parse_bool(value, network_isolation) ? true : (err ? (*err = "expected true/false", false) : false);
    if (key == "allow_ram_overcommit") return parse_bool(value, allow_ram_overcommit) ? true : (err ? (*err = "expected true/false", false) : false);
    if (key == "context_strategy") {
        std::string v = to_lower(trim(value));
        if (v == "new" || v == "new-conversation") v = "new_conversation";
        if (v == "compact" || v == "omit-older" || v == "omit_older_messages" || v == "drop_older" || v == "truncate") v = "omit_older";
        if (v != "stop" && v != "omit_older" && v != "new_conversation") {
            if (err) *err = "context_strategy must be stop, omit_older, or new_conversation";
            return false;
        }
        context_strategy = v;
        return true;
    }
    if (key == "last_model") { last_model = value; return true; }
    auto fail = [&](const std::string& msg) { if (err) *err = msg; return false; };
    if (key.rfind("defaults.", 0) == 0) return parse_profile_value(key.substr(9), value, defaults, err);
    auto profile_key_of_short = [&](const std::string& k) {
        return k == "n_ctx" || k == "threads" || k == "gpu_layers" || k == "max_tokens" || k == "temperature" ||
               k == "top_k" || k == "top_p" || k == "min_p" || k == "repeat_penalty" || k == "repeat_last_n" ||
               k == "seed" || k == "use_chat_template" || k == "system_prompt";
    };
    if (profile_key_of_short(key)) return parse_profile_value(key, value, defaults, err);
    return fail("unknown config key: " + key);
}

std::string Config::get_key(const std::string& key) const {
    if (key == "network_isolation") return network_isolation ? "true" : "false";
    if (key == "allow_ram_overcommit") return allow_ram_overcommit ? "true" : "false";
    if (key == "context_strategy") return context_strategy;
    if (key == "last_model") return last_model;
    const ModelProfile& p = defaults;
    if (key == "defaults.n_ctx" || key == "n_ctx") return std::to_string(p.n_ctx);
    if (key == "defaults.threads" || key == "threads") return std::to_string(p.threads);
    if (key == "defaults.gpu_layers" || key == "gpu_layers") return std::to_string(p.gpu_layers);
    if (key == "defaults.max_tokens" || key == "max_tokens") return std::to_string(p.max_tokens);
    if (key == "defaults.temperature" || key == "temperature") return format_double(p.temperature, 3);
    if (key == "defaults.top_k" || key == "top_k") return std::to_string(p.top_k);
    if (key == "defaults.top_p" || key == "top_p") return format_double(p.top_p, 3);
    if (key == "defaults.min_p" || key == "min_p") return format_double(p.min_p, 3);
    if (key == "defaults.repeat_penalty" || key == "repeat_penalty") return format_double(p.repeat_penalty, 3);
    if (key == "defaults.seed" || key == "seed") return std::to_string(p.seed);
    if (key == "defaults.use_chat_template" || key == "use_chat_template") return p.use_chat_template ? "true" : "false";
    if (key == "defaults.system_prompt" || key == "system_prompt") return p.system_prompt;
    return "";
}

} // namespace dd
