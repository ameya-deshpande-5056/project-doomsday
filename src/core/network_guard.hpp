// PROJECT DOOMSDAY - optional application-level network isolation (Linux seccomp).
// This is a defence-in-depth measure for this process only. It is not a sandbox
// for a compromised operating system. See docs/NETWORK_ISOLATION.md.
#pragma once

#include <string>
#include <vector>

namespace dd {

// Install a seccomp filter for this process and all later threads that returns
// EACCES for socket(AF_INET/AF_INET6/AF_PACKET, ...). AF_UNIX stays allowed so
// that display servers and local IPC keep working. Returns false with a reason
// when not supported on this platform or when the filter cannot be installed.
bool install_network_block(std::string* error = nullptr);

// True if the seccomp filter is active for the current process (/proc/self/status).
bool seccomp_filter_active();

// Check that socket(AF_INET) and socket(AF_INET6) fail with EACCES and that
// socket(AF_UNIX) still works. Returns true when isolation is effective.
bool network_block_selftest(std::string* detail = nullptr);

// Names of linked/loaded shared libraries that are known to provide networking.
std::vector<std::string> linked_network_libraries();

// Whether this build supports the isolation feature.
bool network_block_supported();

} // namespace dd
