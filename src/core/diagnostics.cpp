#include "diagnostics.hpp"
#include "inference.hpp"
#include "network_guard.hpp"
#include "util.hpp"

#include "llama.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/utsname.h>
#include <unistd.h>
#endif

namespace dd {

namespace {

std::string read_os_name() {
    std::ifstream f("/etc/os-release");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            std::string v = line.substr(12);
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            return v;
        }
    }
    return "unknown";
}

} // namespace

std::string app_version_string() {
    return std::string(kAppVersion) + " (llama.cpp " + llama_runtime_version() + ")";
}

std::string executable_dir() {
#if defined(_WIN32)
    char buf[4096];
    DWORD n = GetModuleFileNameA(nullptr, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return ".";
    return path_dirname(buf);
#else
    char buf[4096];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = '\0';
    return path_dirname(buf);
#endif
}

Json diagnostics_json(const Config& cfg) {
    Json j = Json::object();
    j["app_version"] = kAppVersion;
    j["llama_version"] = llama_runtime_version();
    j["llama_system_info"] = llama_print_system_info() ? llama_print_system_info() : "";
    j["build_date"] = std::string(__DATE__) + " " + __TIME__;
#if defined(NDEBUG)
    j["build_type"] = "Release";
#else
    j["build_type"] = "Debug";
#endif

    Json sys = Json::object();
#if !defined(_WIN32)
    struct utsname u{};
    if (uname(&u) == 0) {
        sys["sysname"] = u.sysname;
        sys["release"] = u.release;
        sys["machine"] = u.machine;
    }
#else
    sys["sysname"] = "Windows";
    sys["machine"] = "x86_64";
#endif
    sys["os"] = read_os_name();
    sys["cpu_threads"] = hardware_threads();
    MemoryInfo mem = system_memory();
    sys["mem_total_bytes"] = mem.total_bytes;
    sys["mem_total_human"] = format_bytes(mem.total_bytes);
    sys["mem_available_bytes"] = mem.available_bytes;
    sys["mem_available_human"] = format_bytes(mem.available_bytes);
    j["system"] = sys;

    Json app = Json::object();
    app["data_dir"] = cfg.data_dir;
    app["config_file"] = cfg.file_path;
    Json dirs = Json::array();
    for (const auto& d : cfg.model_dirs) dirs.push_back(d);
    app["model_dirs"] = dirs;
    app["network_isolation_supported"] = network_block_supported();
    app["network_isolation_active"] = seccomp_filter_active();
    Json netlibs = Json::array();
    for (const auto& l : linked_network_libraries()) netlibs.push_back(l);
    app["loaded_network_libraries"] = netlibs;
    j["application"] = app;

    j["features"] = Json::object();
    j["features"]["native_inference"] = true;
    j["features"]["webassembly_browser"] = true;
    j["features"]["wasi_inference"] = false;
    j["features"]["knowledge_library"] = true;
    return j;
}

std::string diagnostics_text(const Config& cfg) {
    Json j = diagnostics_json(cfg);
    const Json& sys = j.at("system");
    const Json& app = j.at("application");
    std::ostringstream o;
    o << "PROJECT DOOMSDAY diagnostics\n";
    o << "=============================\n";
    o << "Application version : " << j.at("app_version").as_string() << "\n";
    o << "llama.cpp version   : " << j.at("llama_version").as_string() << "\n";
    o << "Build               : " << j.at("build_type").as_string() << " (" << j.at("build_date").as_string() << ")\n";
    o << "llama.cpp backend   : " << j.at("llama_system_info").as_string() << "\n";
    o << "Operating system    : " << sys.at("os").as_string() << " (" << sys.at("sysname").as_string() << " "
      << sys.at("release").as_string() << " " << sys.at("machine").as_string() << ")\n";
    o << "CPU threads         : " << sys.at("cpu_threads").as_int() << "\n";
    o << "Memory              : " << sys.at("mem_available_human").as_string() << " available of "
      << sys.at("mem_total_human").as_string() << "\n";
    o << "Data directory      : " << app.at("data_dir").as_string() << "\n";
    o << "Config file         : " << app.at("config_file").as_string() << "\n";
    o << "Model directories   :\n";
    for (const auto& d : app.at("model_dirs").array_items()) o << "  - " << d.as_string() << "\n";
    o << "Network isolation   : supported=" << (app.at("network_isolation_supported").as_bool() ? "yes" : "no")
      << ", active=" << (app.at("network_isolation_active").as_bool() ? "yes (seccomp filter)" : "no") << "\n";
    o << "Loaded network libs : ";
    const auto& libs = app.at("loaded_network_libraries").array_items();
    if (libs.empty()) o << "none detected\n";
    else {
        o << "\n";
        for (const auto& l : libs) o << "  - " << l.as_string() << "\n";
    }
    o << "Network activity    : no network code is linked into the CLI; network is disabled by design\n";
    return o.str();
}

} // namespace dd
