// PROJECT DOOMSDAY - self-contained SHA-256 (FIPS 180-4).
#pragma once

#include <cstdint>
#include <string>

namespace dd {

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    void update(const std::string& data) { update(data.data(), data.size()); }
    std::string final_hex();  // completes the hash; object must not be reused

    static std::string hex(const std::string& data);
    // Stream-hash a file. Returns false and sets error on failure.
    static bool file_hex(const std::string& path, std::string& out_hex, std::string* error = nullptr,
                         uint64_t* bytes_read = nullptr);

private:
    void transform(const uint8_t block[64]);
    uint32_t state_[8];
    uint64_t bitlen_ = 0;
    uint8_t buffer_[64];
    size_t buffer_len_ = 0;
};

} // namespace dd
