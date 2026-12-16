// PROJECT DOOMSDAY - read-only GGUF metadata inspector.
// This parser opens model files read-only and never writes to them.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace dd {

struct GgufKV {
    uint32_t type = 0;           // GGUF value type
    uint64_t u = 0;              // unsigned integer types
    int64_t i = 0;               // signed integer types
    double f = 0.0;              // FLOAT32 / FLOAT64
    bool b = false;              // BOOL
    std::string s;               // STRING
    uint64_t array_count = 0;    // ARRAY: element count
    uint32_t array_type = 0;     // ARRAY: element type

    std::string to_string() const;
    bool as_u64(uint64_t& out) const;
};

struct GgufTensor {
    std::string name;
    uint32_t type = 0;
    std::vector<uint64_t> dims;
    uint64_t offset = 0;
    uint64_t elements() const;
};

struct GgufInfo {
    bool valid = false;
    std::string error;
    uint32_t version = 0;
    uint64_t tensor_count = 0;
    uint64_t kv_count = 0;
    uint64_t file_size = 0;
    std::map<std::string, GgufKV> kv;
    std::vector<GgufTensor> tensors;

    bool has(const std::string& key) const { return kv.find(key) != kv.end(); }
    std::string get_string(const std::string& key, const std::string& def = "") const;
    bool get_u64(const std::string& key, uint64_t& out) const;
    uint64_t get_u64_or(const std::string& key, uint64_t def) const;

    std::string architecture() const { return get_string("general.architecture"); }
    std::string name() const { return get_string("general.name"); }
    std::string chat_template() const { return get_string("tokenizer.chat_template"); }
    std::string quantization() const;   // derived from general.file_type
    uint64_t parameter_count() const;   // sum of tensor elements
    uint64_t context_length() const;    // <arch>.context_length (0 if unknown)
    uint32_t block_count() const;
    uint32_t head_count() const;
    uint32_t head_count_kv() const;
    uint32_t key_length() const;
    uint32_t value_length() const;
    uint32_t embedding_length() const;
    bool architecture_supported() const;
};

// Parse the header, metadata and tensor table of a GGUF file. Read-only.
GgufInfo parse_gguf(const std::string& path, size_t max_kv = 100000, size_t max_tensors = 2000000);

// Known architectures from the pinned llama.cpp source (generated list).
bool is_known_architecture(const std::string& arch);
std::vector<std::string> known_architectures();

std::string gguf_type_name(uint32_t type);
std::string gguf_file_type_name(uint32_t ftype);
std::string tensor_type_name(uint32_t type);

struct MemoryEstimate {
    bool known = false;             // true when KV cache can be estimated from metadata
    uint64_t file_bytes = 0;
    uint64_t kv_cache_bytes = 0;    // estimate for the requested context
    uint64_t overhead_bytes = 0;    // compute buffers + runtime overhead estimate
    uint64_t total_bytes = 0;
    uint32_t n_ctx = 0;
    std::string note;
};

// Estimate RAM needed to load a model at n_ctx tokens with an f16 KV cache.
MemoryEstimate estimate_memory(const GgufInfo& info, uint32_t n_ctx, uint64_t file_bytes);

} // namespace dd
