#include "network_guard.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#define DD_SECCOMP 1
#else
#define DD_SECCOMP 0
#endif

namespace dd {

bool network_block_supported() {
#if DD_SECCOMP
    return true;
#else
    return false;
#endif
}

bool install_network_block(std::string* error) {
#if DD_SECCOMP
#if defined(__x86_64__)
    constexpr uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr uint32_t kArch = AUDIT_ARCH_AARCH64;
#endif
#ifndef __NR_socket
#error "__NR_socket is not defined on this architecture"
#endif
    struct sock_filter filter[] = {
        // 0: load architecture
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        // 1: if arch != native -> jump to index 10 (EPERM)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kArch, 0, 8),
        // 2: load syscall number
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        // 3: if nr != socket -> jump to index 8 (allow)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 0, 4),
        // 4: load domain (args[0])
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])),
        // 5: AF_INET -> index 9 (EACCES)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_INET, 3, 0),
        // 6: AF_INET6 -> index 9 (EACCES)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_INET6, 2, 0),
        // 7: AF_PACKET -> index 9 (EACCES), else index 8 (allow)
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_PACKET, 1, 0),
        // 8: allow
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        // 9: deny with EACCES
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EACCES & SECCOMP_RET_DATA)),
        // 10: wrong architecture: deny with EPERM
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
    };
    struct sock_fprog prog;
    prog.len = static_cast<unsigned short>(sizeof(filter) / sizeof(filter[0]));
    prog.filter = filter;

    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        if (error) *error = std::string("prctl(PR_SET_NO_NEW_PRIVS) failed: ") + std::strerror(errno);
        return false;
    }
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
        if (error) *error = std::string("prctl(PR_SET_SECCOMP) failed: ") + std::strerror(errno);
        return false;
    }
    return true;
#else
    if (error) *error = "network isolation is only implemented on Linux x86_64/aarch64 in this build";
    return false;
#endif
}

bool seccomp_filter_active() {
#if !DD_SECCOMP
    return false;
#else
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("Seccomp:", 0) == 0) {
            int mode = 0;
            if (std::sscanf(line.c_str(), "Seccomp: %d", &mode) == 1) return mode == 2; // SECCOMP_MODE_FILTER
        }
    }
    return false;
#endif
}

bool network_block_selftest(std::string* detail) {
#if !DD_SECCOMP
    if (detail) *detail = "network isolation not supported on this platform\n";
    return false;
#else
    std::ostringstream d;
    bool ok = true;

    int fd4 = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd4 >= 0) {
        d << "AF_INET socket: ALLOWED (unexpected in isolation mode)\n";
        ::close(fd4);
        ok = false;
    } else {
        d << "AF_INET socket: blocked, errno=" << errno << " (" << std::strerror(errno) << ")\n";
        if (errno != EACCES) ok = false;
    }
    int fd6 = ::socket(AF_INET6, SOCK_STREAM, 0);
    if (fd6 >= 0) {
        d << "AF_INET6 socket: ALLOWED (unexpected in isolation mode)\n";
        ::close(fd6);
        ok = false;
    } else {
        d << "AF_INET6 socket: blocked, errno=" << errno << " (" << std::strerror(errno) << ")\n";
        if (errno != EACCES) ok = false;
    }
    int fdu = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fdu >= 0) {
        d << "AF_UNIX socket: allowed (needed for display server and local IPC)\n";
        ::close(fdu);
    } else {
        d << "AF_UNIX socket: blocked, errno=" << errno << " (GUI display connections may fail)\n";
    }
    if (detail) *detail = d.str();
#if DD_SECCOMP
    (void)ok;
    // In builds without seccomp support, the test still reports what happened.
    return ok && seccomp_filter_active();
#else
    return false;
#endif
#endif
}


std::vector<std::string> linked_network_libraries() {
#if !defined(__linux__)
    return {};
#else
    static const char* markers[] = {"libcurl", "libssl", "libcrypto", "libnghttp", "libQt6Network",
                                    "libQt5Network", "libsoup", "libneon", "libssh", "libuv"};
    std::set<std::string> all;
    std::ifstream f("/proc/self/maps");
    std::string line;
    while (std::getline(f, line)) {
        // Lines look like: addr-addr perms offset dev inode  /path/to/lib.so
        auto slash = line.find('/');
        if (slash == std::string::npos) continue;
        std::string path = line.substr(slash);
        auto name = path.substr(path.find_last_of('/') + 1);
        if (name.find(".so") != std::string::npos) all.insert(name);
    }
    std::vector<std::string> out;
    for (const auto& name : all) {
        for (const char* m : markers) {
            if (name.rfind(m, 0) == 0) {
                out.push_back(name);
                break;
            }
        }
    }
    return out;
#endif
}

} // namespace dd
