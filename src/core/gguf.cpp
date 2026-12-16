#include "gguf.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <type_traits>

namespace dd {

namespace {

enum : uint32_t {
    GGUF_MAGIC = 0x46554747, // "GGUF" little-endian
    T_UINT8 = 0, T_INT8 = 1, T_UINT16 = 2, T_INT16 = 3, T_UINT32 = 4, T_INT32 = 5,
    T_FLOAT32 = 6, T_BOOL = 7, T_STRING = 8, T_ARRAY = 9, T_UINT64 = 10, T_INT64 = 11, T_FLOAT64 = 12
};

class Reader {
public:
    explicit Reader(const std::string& path) : f_(path, std::ios::binary), path_(path) {
        f_.seekg(0, std::ios::end);
        auto end = f_.tellg();
        size_ = end > 0 ? static_cast<uint64_t>(end) : 0;
        f_.seekg(0, std::ios::beg);
    }
    bool ok() const { return static_cast<bool>(f_); }
    uint64_t size() const { return size_; }
    uint64_t tell() {
        auto p = f_.tellg();
        return p < 0 ? 0 : static_cast<uint64_t>(p);
    }
    bool read_bytes(void* dst, size_t n) {
        if (tell() + n > size_) return false;
        f_.read(static_cast<char*>(dst), static_cast<std::streamsize>(n));
        return static_cast<bool>(f_) && f_.gcount() == static_cast<std::streamsize>(n);
    }
    bool skip(uint64_t n) {
        if (tell() + n > size_) return false;
        f_.seekg(static_cast<std::streamoff>(n), std::ios::cur);
        return static_cast<bool>(f_);
    }
    template <typename T>
    bool read_le(T& out) {
        // Hosts are little-endian (x86_64/aarch64). Floats are copied bit-exactly.
        uint8_t buf[sizeof(T)];
        if (!read_bytes(buf, sizeof(T))) return false;
        std::memcpy(&out, buf, sizeof(T));
        return true;
    }
    bool read_string(std::string& out, size_t max_len) {
        uint64_t len = 0;
        if (!read_le(len)) return false;
        if (len > max_len || tell() + len > size_) return false;
        out.resize(static_cast<size_t>(len));
        if (len > 0 && !read_bytes(out.data(), static_cast<size_t>(len))) return false;
        return true;
    }

private:
    std::ifstream f_;
    std::string path_;
    uint64_t size_ = 0;
};

[[maybe_unused]] bool skip_scalar(Reader& r, uint32_t type) {
    switch (type) {
        case T_UINT8: case T_INT8: case T_BOOL: return r.skip(1);
        case T_UINT16: case T_INT16: return r.skip(2);
        case T_UINT32: case T_INT32: case T_FLOAT32: return r.skip(4);
        case T_UINT64: case T_INT64: case T_FLOAT64: return r.skip(8);
        case T_STRING: {
            uint64_t len = 0;
            if (!r.read_le(len)) return false;
            return len <= (1ull << 34) && r.skip(len);
        }
        default: return false;
    }
}

[[maybe_unused]] bool skip_array(Reader& r, int depth = 0) {
    if (depth > 8) return false;
    uint32_t elem_type = 0;
    uint64_t count = 0;
    if (!r.read_le(elem_type) || !r.read_le(count)) return false;
    if (count > (1ull << 32)) return false;
    if (elem_type == T_ARRAY) {
        for (uint64_t i = 0; i < count; ++i) {
            if (!skip_array(r, depth + 1)) return false;
        }
        return true;
    }
    if (elem_type == T_STRING) {
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t len = 0;
            if (!r.read_le(len)) return false;
            if (len > (1ull << 34) || !r.skip(len)) return false;
        }
        return true;
    }
    uint64_t elem_size = 0;
    switch (elem_type) {
        case T_UINT8: case T_INT8: case T_BOOL: elem_size = 1; break;
        case T_UINT16: case T_INT16: elem_size = 2; break;
        case T_UINT32: case T_INT32: case T_FLOAT32: elem_size = 4; break;
        case T_UINT64: case T_INT64: case T_FLOAT64: elem_size = 8; break;
        default: return false;
    }
    return r.skip(count * elem_size);
}

} // namespace

uint64_t GgufTensor::elements() const {
    uint64_t n = 1;
    for (uint64_t d : dims) {
        if (d != 0 && n > UINT64_MAX / d) return 0;
        n *= d;
    }
    return n;
}

std::string gguf_type_name(uint32_t type) {
    switch (type) {
        case T_UINT8: return "uint8"; case T_INT8: return "int8";
        case T_UINT16: return "uint16"; case T_INT16: return "int16";
        case T_UINT32: return "uint32"; case T_INT32: return "int32";
        case T_FLOAT32: return "float32"; case T_BOOL: return "bool";
        case T_STRING: return "string"; case T_ARRAY: return "array";
        case T_UINT64: return "uint64"; case T_INT64: return "int64";
        case T_FLOAT64: return "float64";
        default: return "unknown(" + std::to_string(type) + ")";
    }
}

std::string gguf_file_type_name(uint32_t ftype) {
    switch (ftype) {
        case 0: return "F32";
        case 1: return "F16";
        case 2: return "Q4_0";
        case 3: return "Q4_1";
        case 7: return "Q8_0";
        case 8: return "Q5_0";
        case 9: return "Q5_1";
        case 10: return "Q2_K";
        case 11: return "Q3_K_S";
        case 12: return "Q3_K_M";
        case 13: return "Q3_K_L";
        case 14: return "Q4_K_S";
        case 15: return "Q4_K_M";
        case 16: return "Q5_K_S";
        case 17: return "Q5_K_M";
        case 18: return "Q6_K";
        case 19: return "IQ2_XXS";
        case 20: return "IQ2_XS";
        case 21: return "Q2_K_S";
        case 22: return "IQ3_XS";
        case 23: return "IQ3_XXS";
        case 24: return "IQ1_S";
        case 25: return "IQ4_NL";
        case 26: return "IQ3_S";
        case 27: return "IQ3_M";
        case 28: return "IQ2_S";
        case 29: return "IQ2_M";
        case 30: return "IQ4_XS";
        case 31: return "IQ1_M";
        case 32: return "BF16";
        case 36: return "TQ1_0";
        case 37: return "TQ2_0";
        case 38: return "MXFP4_MOE";
        case 39: return "NVFP4";
        case 40: return "Q1_0";
        case 41: return "Q2_0";
        case 42: return "F8_E4M3";
        default: return "type " + std::to_string(ftype);
    }
}

std::string tensor_type_name(uint32_t type) {
    // ggml_type enum from ggml.h (stable numbering for common types).
    switch (type) {
        case 0: return "F32"; case 1: return "F16"; case 2: return "Q4_0"; case 3: return "Q4_1";
        case 6: return "Q5_0"; case 7: return "Q5_1"; case 8: return "Q8_0"; case 9: return "Q8_1";
        case 10: return "Q2_K"; case 11: return "Q3_K"; case 12: return "Q4_K"; case 13: return "Q5_K";
        case 14: return "Q6_K"; case 15: return "Q8_K"; case 16: return "IQ2_XXS"; case 17: return "IQ2_XS";
        case 18: return "IQ3_XXS"; case 19: return "IQ1_S"; case 20: return "IQ4_NL"; case 21: return "IQ3_S";
        case 22: return "IQ2_S"; case 23: return "IQ4_XS"; case 24: return "I8"; case 25: return "I16";
        case 26: return "I32"; case 27: return "I64"; case 28: return "F64"; case 29: return "IQ1_M";
        case 30: return "BF16"; case 34: return "TQ1_0"; case 35: return "TQ2_0"; case 39: return "MXFP4";
        default: return "type " + std::to_string(type);
    }
}

std::string GgufKV::to_string() const {
    char buf[64];
    switch (type) {
        case T_UINT8: case T_UINT16: case T_UINT32: case T_UINT64:
            return std::to_string(u);
        case T_INT8: case T_INT16: case T_INT32: case T_INT64:
            return std::to_string(i);
        case T_FLOAT32: case T_FLOAT64:
            std::snprintf(buf, sizeof(buf), "%.6g", f);
            return buf;
        case T_BOOL: return b ? "true" : "false";
        case T_STRING: return s;
        case T_ARRAY:
            return "[array of " + std::to_string(array_count) + " x " + gguf_type_name(array_type) + "]";
        default: return "";
    }
}

bool GgufKV::as_u64(uint64_t& out) const {
    switch (type) {
        case T_UINT8: case T_UINT16: case T_UINT32: case T_UINT64: out = u; return true;
        case T_INT8: case T_INT16: case T_INT32: case T_INT64:
            if (i < 0) return false;
            out = static_cast<uint64_t>(i);
            return true;
        case T_FLOAT32: case T_FLOAT64:
            if (f < 0) return false;
            out = static_cast<uint64_t>(f);
            return true;
        default: return false;
    }
}

std::string GgufInfo::get_string(const std::string& key, const std::string& def) const {
    auto it = kv.find(key);
    if (it == kv.end() || it->second.type != T_STRING) return def;
    return it->second.s;
}

bool GgufInfo::get_u64(const std::string& key, uint64_t& out) const {
    auto it = kv.find(key);
    if (it == kv.end()) return false;
    return it->second.as_u64(out);
}

uint64_t GgufInfo::get_u64_or(const std::string& key, uint64_t def) const {
    uint64_t v = 0;
    return get_u64(key, v) ? v : def;
}

std::string GgufInfo::quantization() const {
    uint64_t ft = 0;
    if (get_u64("general.file_type", ft)) return gguf_file_type_name(static_cast<uint32_t>(ft));
    return "unknown";
}

uint64_t GgufInfo::parameter_count() const {
    uint64_t total = 0;
    for (const auto& t : tensors) {
        uint64_t n = t.elements();
        if (total > UINT64_MAX - n) return UINT64_MAX;
        total += n;
    }
    return total;
}

uint64_t GgufInfo::context_length() const {
    std::string a = architecture();
    if (a.empty()) return 0;
    return get_u64_or(a + ".context_length", 0);
}

uint32_t GgufInfo::block_count() const {
    std::string a = architecture();
    uint64_t v = get_u64_or(a + ".block_count", 0);
    return v > UINT32_MAX ? 0 : static_cast<uint32_t>(v);
}

uint32_t GgufInfo::head_count() const {
    std::string a = architecture();
    uint64_t v = get_u64_or(a + ".attention.head_count", 0);
    return v > UINT32_MAX ? 0 : static_cast<uint32_t>(v);
}

uint32_t GgufInfo::head_count_kv() const {
    std::string a = architecture();
    uint64_t v = get_u64_or(a + ".attention.head_count_kv", 0);
    return v > UINT32_MAX ? 0 : static_cast<uint32_t>(v);
}

uint32_t GgufInfo::embedding_length() const {
    std::string a = architecture();
    uint64_t v = get_u64_or(a + ".embedding_length", 0);
    return v > UINT32_MAX ? 0 : static_cast<uint32_t>(v);
}

uint32_t GgufInfo::key_length() const {
    std::string a = architecture();
    uint64_t v = 0;
    if (get_u64(a + ".attention.key_length", v)) return static_cast<uint32_t>(v);
    uint32_t hc = head_count();
    uint32_t e = embedding_length();
    return (hc > 0 && e > 0) ? e / hc : 0;
}

uint32_t GgufInfo::value_length() const {
    std::string a = architecture();
    uint64_t v = 0;
    if (get_u64(a + ".attention.value_length", v)) return static_cast<uint32_t>(v);
    return key_length();
}

bool is_known_architecture(const std::string& arch) {
    static const std::set<std::string> known = {
#include "supported_archs.inc"
    };
    // Compare case-insensitively.
    auto it = known.find(arch);
    if (it != known.end()) return true;
    std::string lower;
    for (char c : arch) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return known.find(lower) != known.end();
}

std::vector<std::string> known_architectures() {
    static const std::set<std::string> known = {
#include "supported_archs.inc"
    };
    return std::vector<std::string>(known.begin(), known.end());
}

bool GgufInfo::architecture_supported() const {
    std::string a = architecture();
    return !a.empty() && is_known_architecture(a);
}

GgufInfo parse_gguf(const std::string& path, size_t max_kv, size_t max_tensors) {
    GgufInfo info;
    Reader r(path);
    if (!r.ok()) {
        info.error = "cannot open file: " + path;
        return info;
    }
    info.file_size = r.size();
    uint32_t magic = 0;
    if (!r.read_le(magic) || magic != GGUF_MAGIC) {
        info.error = "not a GGUF file (bad magic)";
        return info;
    }
    if (!r.read_le(info.version) || !r.read_le(info.tensor_count) || !r.read_le(info.kv_count)) {
        info.error = "truncated GGUF header";
        return info;
    }
    if (info.version < 2 || info.version > 3) {
        info.error = "unsupported GGUF version " + std::to_string(info.version) + " (supported: 2, 3)";
        return info;
    }
    if (info.kv_count > max_kv || info.tensor_count > max_tensors) {
        info.error = "GGUF has too many metadata or tensor entries";
        return info;
    }

    for (uint64_t i = 0; i < info.kv_count; ++i) {
        std::string key;
        if (!r.read_string(key, 1u << 20)) {
            info.error = "truncated or invalid metadata key at entry " + std::to_string(i);
            return info;
        }
        GgufKV val;
        if (!r.read_le(val.type)) {
            info.error = "truncated metadata type for key " + key;
            return info;
        }
        switch (val.type) {
            case T_UINT8: { uint8_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.u = v; break; }
            case T_INT8: { int8_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.i = v; break; }
            case T_UINT16: { uint16_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.u = v; break; }
            case T_INT16: { int16_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.i = v; break; }
            case T_UINT32: { uint32_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.u = v; break; }
            case T_INT32: { int32_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.i = v; break; }
            case T_FLOAT32: { float v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.f = v; break; }
            case T_BOOL: { uint8_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.b = v != 0; break; }
            case T_STRING:
                if (!r.read_string(val.s, 64u << 20)) { info.error = "truncated or oversized string for " + key; return info; }
                break;
            case T_ARRAY: {
                uint64_t start = r.tell();
                uint32_t et = 0; uint64_t count = 0;
                if (!r.read_le(et) || !r.read_le(count)) { info.error = "truncated array for " + key; return info; }
                val.array_type = et;
                val.array_count = count;
                // Skip array payload by re-reading from just after the key value type.
                // Simpler: use a dedicated skip that expects the type/count already read.
                if (et == T_STRING) {
                    for (uint64_t j = 0; j < count; ++j) {
                        uint64_t len = 0;
                        if (!r.read_le(len) || len > (1ull << 34) || !r.skip(len)) { info.error = "truncated string array for " + key; return info; }
                    }
                } else if (et == T_ARRAY) {
                    // Rewind and use generic skipper.
                    (void)start;
                    info.error = "nested arrays are not supported in metadata key " + key;
                    return info;
                } else {
                    uint64_t es = 0;
                    switch (et) {
                        case T_UINT8: case T_INT8: case T_BOOL: es = 1; break;
                        case T_UINT16: case T_INT16: es = 2; break;
                        case T_UINT32: case T_INT32: case T_FLOAT32: es = 4; break;
                        case T_UINT64: case T_INT64: case T_FLOAT64: es = 8; break;
                        default: info.error = "invalid array element type for " + key; return info;
                    }
                    if (count > (1ull << 32) || !r.skip(count * es)) { info.error = "truncated array for " + key; return info; }
                }
                break;
            }
            case T_UINT64: { uint64_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.u = v; break; }
            case T_INT64: { int64_t v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.i = v; break; }
            case T_FLOAT64: { double v; if (!r.read_le(v)) { info.error = "truncated value for " + key; return info; } val.f = v; break; }
            default:
                info.error = "unknown metadata value type " + std::to_string(val.type) + " for key " + key;
                return info;
        }
        info.kv[key] = std::move(val);
    }

    info.tensors.reserve(static_cast<size_t>(std::min<uint64_t>(info.tensor_count, 4096)));
    for (uint64_t i = 0; i < info.tensor_count; ++i) {
        GgufTensor t;
        if (!r.read_string(t.name, 1u << 16)) { info.error = "truncated tensor name at " + std::to_string(i); return info; }
        uint32_t nd = 0;
        if (!r.read_le(nd) || nd > 8) { info.error = "invalid tensor dimensions for " + t.name; return info; }
        t.dims.resize(nd);
        for (uint32_t d = 0; d < nd; ++d) {
            if (!r.read_le(t.dims[d])) { info.error = "truncated tensor dims for " + t.name; return info; }
        }
        if (!r.read_le(t.type) || !r.read_le(t.offset)) { info.error = "truncated tensor info for " + t.name; return info; }
        info.tensors.push_back(std::move(t));
    }

    info.valid = true;
    return info;
}

MemoryEstimate estimate_memory(const GgufInfo& info, uint32_t n_ctx, uint64_t file_bytes) {
    MemoryEstimate e;
    e.file_bytes = file_bytes;
    e.n_ctx = n_ctx;
    e.overhead_bytes = 128ull * 1024 * 1024; // compute buffers, graph, tokenizer (rough)
    uint32_t n_layer = info.block_count();
    uint32_t n_head_kv = info.head_count_kv();
    if (n_head_kv == 0) n_head_kv = info.head_count();
    uint32_t key_len = info.key_length();
    uint64_t per_token = 0;
    if (n_layer > 0 && n_head_kv > 0 && key_len > 0 && info.value_length() > 0) {
        // K and V, f16 (2 bytes each), for all layers.
        per_token = 2ull * n_layer * n_head_kv * (static_cast<uint64_t>(key_len) + info.value_length());
        e.known = true;
        e.kv_cache_bytes = per_token * n_ctx;
        e.total_bytes = file_bytes + e.kv_cache_bytes + e.overhead_bytes;
        e.note = "f16 KV cache estimate; actual use can be higher";
    } else {
        e.known = false;
        e.total_bytes = file_bytes + e.overhead_bytes;
        e.note = "KV cache size could not be estimated (metadata missing); file size plus overhead only";
    }
    return e;
}

} // namespace dd
