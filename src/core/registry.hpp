// PROJECT DOOMSDAY - GGUF model discovery and metadata registry.
// Model files are treated as immutable assets: this module only reads them.
#pragma once

#include "gguf.hpp"
#include "json.hpp"

#include <string>
#include <vector>

namespace dd {

struct ModelEntry {
    std::string path;
    std::string filename;
    uint64_t size_bytes = 0;
    bool exists = false;
    bool is_split_shard = false;   // continuation shard (-00002-of-...); not listed separately
    GgufInfo gguf;
    std::string error;

    std::string name() const;       // metadata name or filename
    std::string arch() const;
    std::string quant() const;
    uint64_t context_length() const { return gguf.valid ? gguf.context_length() : 0; }
    bool supported() const { return gguf.valid && gguf.architecture_supported(); }
};

class ModelRegistry {
public:
    explicit ModelRegistry(std::vector<std::string> dirs) : dirs_(std::move(dirs)) {}

    // Scan configured directories (non-recursive follow; recursive with depth limit).
    std::vector<ModelEntry> scan(int max_depth = 6) const;

    // Find a model: exact path if it exists, else search configured dirs by filename or unique substring.
    bool resolve(const std::string& query, ModelEntry& out, std::string* err = nullptr) const;

    // Inspect one file read-only. Never throws.
    static ModelEntry inspect_file(const std::string& path, bool include_metadata = true);

    const std::vector<std::string>& dirs() const { return dirs_; }

private:
    std::vector<std::string> dirs_;
};

// Capability record for one installed model. Values are derived from metadata and
// backend support; unknown values stay at 0/empty rather than being guessed.
struct ModelCapabilities {
    std::string architecture;
    std::string name;
    uint64_t total_parameters = 0;
    uint64_t active_parameters = 0;   // 0 when not applicable/unknown (e.g. dense models)
    uint64_t context_length = 0;
    std::string quantization;
    std::vector<std::string> input_modalities;   // e.g. text, image, audio
    std::vector<std::string> output_modalities;
    std::string required_backend = "llama.cpp";
    std::string hardware_acceleration = "optional";
    std::vector<std::string> notes;

    Json to_json() const;
};

// Derive capabilities from a model entry. Does not infer unsupported capabilities
// from the file name.
ModelCapabilities model_capabilities(const ModelEntry& entry);

// Persistent storage for derived capabilities and measured resource usage.
struct ModelResourceUsage {
    uint64_t load_time_ms = 0;
    uint64_t peak_rss_bytes = 0;          // 0 when not measured or unknown
    uint64_t available_bytes_before = 0;   // 0 when not measured
    uint64_t available_bytes_after = 0;    // 0 when not measured
    std::string measured_at;

    Json to_json() const;
    static ModelResourceUsage from_json(const Json& j);
};

struct ModelCapabilityRecord {
    std::string model_path;
    ModelCapabilities capabilities;
    ModelResourceUsage usage;
    std::string stored_at;

    Json to_json() const;
    static ModelCapabilityRecord from_json(const Json& j);
};

std::string model_capability_store_path(const std::string& storage_dir);
bool save_model_capability_record(const std::string& storage_dir,
                                 const ModelCapabilityRecord& record,
                                 std::string* err = nullptr);
bool load_model_capability_record(const std::string& storage_dir,
                                 const std::string& model_path,
                                 ModelCapabilityRecord* out,
                                 std::string* err = nullptr);
std::vector<ModelCapabilityRecord> load_model_capability_records(const std::string& storage_dir,
                                                                std::string* err = nullptr);

// True when filename matches llama.cpp split continuation shard pattern -NNNNN-of-NNNNN.gguf (index > 1).
bool is_split_continuation(const std::string& filename);

} // namespace dd
