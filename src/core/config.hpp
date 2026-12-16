// PROJECT DOOMSDAY - local configuration and per-model profiles.
#pragma once

#include "json.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace dd {

struct ModelProfile {
    uint32_t n_ctx = 4096;         // 0 = use model metadata value (capped at 8192)
    int threads = 0;               // 0 = auto (number of CPU threads)
    int gpu_layers = 0;            // 0 = CPU only; negative = all layers
    int max_tokens = 0;  // 0 = generate until model finishes / context exhausted
    double temperature = 0.7;
    int top_k = 40;
    double top_p = 0.95;
    double min_p = 0.05;
    double repeat_penalty = 1.1;
    int repeat_last_n = 64;
    uint32_t seed = 0xFFFFFFFFu;   // LLAMA_DEFAULT_SEED
    bool use_chat_template = true;
    std::string system_prompt = "You are a helpful offline assistant. Answer from your local knowledge.";

    Json to_json() const;
    void from_json(const Json& j);
};

class Config {
public:
    Config();

    // Load/save from <data_dir>/config.json. Missing file gives defaults.
    bool load(std::string* err = nullptr);
    bool save(std::string* err = nullptr) const;

    std::string data_dir;
    std::string file_path;
    std::vector<std::string> model_dirs;
    ModelProfile defaults;
    bool network_isolation = false;      // request seccomp network blocking at startup
    bool allow_ram_overcommit = false;   // allow load even if estimate exceeds free RAM
    std::string context_strategy = "stop"; // stop | compact | new_conversation
    std::string last_model;              // convenience: last opened model path

    std::vector<std::string> effective_model_dirs(const std::vector<std::string>& extra) const;
    std::string profile_key(const std::string& model_path) const;
    ModelProfile profile_for(const std::string& model_path) const;
    bool save_profile(const std::string& model_path, const ModelProfile& profile, std::string* err = nullptr) const;
    bool delete_profile(const std::string& model_path) const;
    std::string conversations_dir() const;
    std::string profiles_dir() const;
    std::string knowledge_dir() const;

    Json to_json() const;
    void from_json(const Json& j);

    // Generic dotted-key setter for CLI (`config set defaults.temperature 0.8`).
    bool set_key(const std::string& key, const std::string& value, std::string* err = nullptr);
    std::string get_key(const std::string& key) const;

    static bool parse_profile_value(const std::string& key, const std::string& value, ModelProfile& p, std::string* err);
    static bool parse_bool(const std::string& value, bool& out);
};

} // namespace dd
