# Network Isolation and Network Activity Audit

## Design

PROJECT DOOMSDAY contains no networking code. The CLI/core does not link any network
library, the GUI does not link QtNetwork, and the browser page uses a Content-Security-Policy
that permits only `'self'` resources. There is no telemetry, analytics, update check,
license check, crash upload or remote configuration.

As an additional, optional control, the CLI and GUI support an application-level network
isolation mode:

```bash
doomsday --isolate-network <command>
doomsday-gui --isolate-network
# or persistently:
doomsday config set network_isolation true
```

## What the isolation mode does

On Linux x86_64 and aarch64, `src/core/network_guard.cpp` installs a seccomp-BPF filter
with `PR_SET_NO_NEW_PRIVS` and `SECCOMP_MODE_FILTER`. The filter applies to the process
and every thread created afterwards, and is inherited by children.

- `socket()` with `AF_INET`, `AF_INET6` or `AF_PACKET` returns `EACCES` (Permission
  denied). No IPv4, IPv6 or raw packet socket can be created.
- `socket(AF_UNIX, ...)` is allowed so the GUI can connect to X11/Wayland and normal
  local IPC works (tested: selftest reports AF_UNIX allowed).
- All other syscalls are allowed unchanged.
- On other architectures/platforms the feature reports "not supported" and refuses to
  pretend it is active (exit code 2 when requested).

It does not require root, does not change system settings, and does not persist after the
process exits. The filter cannot be removed from the process after installation.

## What it does NOT protect against (limits)

- A compromised operating system, kernel, hypervisor, firmware or display server.
- Another process running with the user's privileges; inherited sockets passed via a
  parent process before the filter was installed.
- `AF_UNIX` sockets or non-socket data channels (files, pipes, shared memory).
- Browser-side network requests controlled by the browser/OS outside the page's CSP.
- Covert channels such as timing or files. This is not an anonymity system and offers no
  anonymity guarantees.
- Windows and macOS (no seccomp implementation in this build).

## How to verify the behaviour

1. Built-in self-test (in a separate process from other work is recommended):

```bash
doomsday --isolate-network network-audit
# Network isolation supported : yes (Linux seccomp, IP socket blocking)
# Network isolation active    : yes
# Socket self-test            : PASS
#   AF_INET socket: blocked, errno=13 (Permission denied)
#   AF_INET6 socket: blocked, errno=13 (Permission denied)
#   AF_UNIX socket: allowed ...
# Loaded network libraries    : none detected
```

`--json` gives the same data for scripts: `supported`, `isolation_active`,
`selftest_ok`, `selftest_detail`, `loaded_network_libraries`.

Exit codes: 0 when isolation is active and the selftest passes; 4 when active but the
selftest failed; 0 with `isolation_active=false` when isolation was not requested (the
output says it is inactive).

2. Loaded-library audit: `doomsday diagnostics` and `network-audit` read `/proc/self/maps`
and flag any loaded library matching `libcurl`, `libssl`, `libcrypto`, `libnghttp`,
`libQt6Network`, `libQt5Network`, `libsoup`, `libneon`, `libssh`, `libuv`. In this build
the CLI reports **none**.

3. Syscall-level trace with `strace` (if installed):

```bash
strace -f -e trace=network -o net.log \
  doomsday --isolate-network run -m model.gguf -p "Hi" --ctx 256 -n 3 --temp 0
grep -E '(socket|connect|sendto|recvfrom|bind|listen|accept)\(' net.log
```

The automated CLI test does exactly this and requires **zero** matching network syscalls
during isolated inference. (The startup selftest is only executed by `network-audit`, not
by every command, so normal runs make no socket calls at all.)

4. Physical disconnection test: disconnect the network interface/Wi-Fi or remove the
cable, start the CLI and the GUI, load a model and chat. This was not performed on this
machine because the user's live network was in use; the `unshare -n` test was also
skipped because unprivileged network namespaces are disabled here. The strace test covers
the same property at the syscall level. Run `unshare -n` manually on a machine that
permits it to repeat the namespace test:

```bash
unshare -n doomsday run -m model.gguf -p "Hi" --ctx 256 -n 3
```

5. Browser: the page's CSP is `default-src 'self'; connect-src 'self'; worker-src 'self'
blob:; script-src 'self' 'wasm-unsafe-eval'`. All assets are loaded from the local server
whose log shows only local file requests. No external URL exists in the HTML, JS, CSS or
WASM.

## What was actually tested here

- Core test `test_network_guard`: in a forked child, install filter, confirm
  `/proc/self/status` reports seccomp filter mode, run selftest (AF_INET and AF_INET6
  blocked with EACCES, AF_UNIX allowed). PASS.
- CLI test: `--isolate-network network-audit --json` reports active and selftest_ok.
  PASS.
- CLI test: isolated `run` produces generation. PASS.
- CLI test: strace during isolated inference shows zero network syscalls. PASS.
- CLI test: `unshare -n` skipped (not permitted in this environment); physical cable
  disconnection not performed. Both are documented above.
