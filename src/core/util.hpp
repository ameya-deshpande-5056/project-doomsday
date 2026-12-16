// PROJECT DOOMSDAY - small shared utilities (no third-party dependencies).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dd {

// Environment / filesystem helpers.
std::string home_dir();
std::string expand_user(const std::string& path);
std::string default_data_dir();                 // DOOMSDAY_DATA_DIR > XDG_DATA_HOME > ~/.local/share/doomsday
bool file_exists(const std::string& path);
bool is_directory(const std::string& path);
bool make_dirs(const std::string& path);
bool read_file(const std::string& path, std::string& out, std::string* err = nullptr);
bool write_file_atomic(const std::string& path, const std::string& data, std::string* err = nullptr);
std::string path_basename(const std::string& path);
std::string path_dirname(const std::string& path);
std::string path_join(const std::string& a, const std::string& b);
std::string absolute_path(const std::string& path);
std::string sanitize_filename(const std::string& name);

// Time helpers (ISO-8601 UTC and local time for file names).
std::string iso_utc_now();
std::string timestamp_for_id();

// Memory information (from /proc/meminfo on Linux; 0 when unknown).
struct MemoryInfo {
    uint64_t total_bytes = 0;
    uint64_t available_bytes = 0;
};
MemoryInfo system_memory();

// String helpers.
std::string trim(const std::string& s);
std::string to_lower(std::string s);
std::vector<std::string> split(const std::string& s, char sep);
std::string join(const std::vector<std::string>& parts, const std::string& sep);
std::string format_bytes(uint64_t bytes);
std::string format_double(double v, int precision = 2);
bool parse_u64(const std::string& s, uint64_t& out);
bool parse_int(const std::string& s, int& out);
bool parse_double(const std::string& s, double& out);

// Number of usable CPU threads (>= 1).
int hardware_threads();

} // namespace dd
