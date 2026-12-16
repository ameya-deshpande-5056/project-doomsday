# Recovery Guide

This is the procedure for the target situation:

- You have an external drive containing `DOOMSDAY`.
- The computer has no Internet connection.
- There is no access to GitHub, package repositories, cloud services or online docs.
- You must verify files, start the application, run a local GGUF model, keep a
  conversation, export it and find it again after a restart.

Everything you need is inside `DOOMSDAY`. The commands below do not need a package
manager, network access or the original developers.

## 1. Identify the available runtime

Look in the package:

```text
DOOMSDAY/
├── README.md                      start here
├── MANIFEST.json                  what was built, when, from which pinned sources
├── SHA256SUMS                     integrity list of every packaged file
├── application/linux/doomsday     native CLI (required, no Qt)
├── application/linux/doomsday-gui native GUI (needs Qt/desktop libraries)
├── application/windows/           Windows notes (no Windows binary was built here)
├── application/browser/           browser backend (needs a modern browser + local server)
├── inference/llama.cpp/source/    pinned source archive + build scripts
├── inference/wasm/                browser WASM binaries + source + notes
├── documentation/                 these guides
├── models/model-metadata/         metadata of models known when the package was made
├── tools/integrity-checker/       portable SHA-256 checker
├── tools/diagnostics/             helper to collect system information
└── wasi/                          experimental WASI binary if built
```

Choose a runtime:

| Situation | Runtime to use |
|---|---|
| Linux x86_64, glibc compatible with the build machine | `application/linux/doomsday` (CLI) or `doomsday-gui.sh` |
| GUI fails, no display, or old desktop | `application/linux/doomsday` (CLI) |
| CLI does not start (old glibc/CPU) | Rebuild from `inference/llama.cpp/source` (section 6) |
| No Linux executables work, but a browser exists | `application/browser/` with local server |
| Windows | Use the browser backend, WSL if present, or rebuild on Windows (section 5) |

The CLI is the primary recovery path. A broken GUI never blocks inference.

## 2. Verify the package (Linux)

You need a shell. Use either the packaged CLI or the simple script:

```bash
cd /media/<drive>/DOOMSDAY

# With the packaged CLI:
./application/linux/doomsday verify-package .

# Or with the shell tool:
bash tools/integrity-checker/verify_sha256sums.sh .
# On a system with coreutils, this script can also use: sha256sum -c SHA256SUMS
```

Expected output: every file OK and `Result: PASS`. If any file is missing or mismatched,
do not run that copy; try another copy of the drive or check the drive hardware.

## 3. Start the application and read the docs (Linux)

```bash
# Read a guide offline
less documentation/recovery.md
./application/linux/doomsday docs              # lists bundled docs
./application/linux/doomsday docs recovery.md  # prints one guide

# Use a private data directory on a writable disk (optional)
export DOOMSDAY_DATA_DIR=/home/$USER/doomsday-data
```

## 4. Discover a model, load it and chat (Linux)

Your GGUF models may be on the same drive, an internal disk or another USB drive.

```bash
# List models in a directory (read-only; model files are never modified)
./application/linux/doomsday --model-dir /media/<drive>/models models

# Inspect one model: architecture, quantization, context, RAM estimate
./application/linux/doomsday inspect /media/<drive>/models/my-model.gguf --ctx 2048

# Verify the model against a known hash, if you have one
./application/linux/doomsday verify /media/<drive>/models/my-model.gguf

# One-shot generation (streams tokens)
./application/linux/doomsday run -m /media/<drive>/models/my-model.gguf \
    -p "Summarize what this computer can do offline." --ctx 2048 -n 128

# Interactive chat with automatic saving
./application/linux/doomsday chat -m /media/<drive>/models/my-model.gguf \
    -c my-first-chat --ctx 2048 -n 256
```

In chat: type a message, press Enter; use `/exit` to leave, `/help` for commands,
`/clear` to reset history, `/system <text>` to change the system prompt. Each turn is
saved automatically to `$DOOMSDAY_DATA_DIR/conversations/my-first-chat.json`.

If available free RAM is less than the estimate, the CLI refuses to load with a clear
message. Lower `--ctx` (for example 1024 or 2048), close other programs, or use a smaller
quantization. `--ctx` is the main memory control; do not set it to the model's full
128k context on a small computer.

For the graphical desktop (when Qt libraries are present):

```bash
./application/linux/doomsday-gui.sh --model-dir /media/<drive>/models
# or, if libraries are installed on the system:
./application/linux/doomsday-gui --model-dir /media/<drive>/models
```

Use the pages: **Model Library** to rescan/inspect/verify, **Chat** to talk, **Conversations**
to reopen, **Documentation** to read these guides, **Recovery** to export conversations.

## 5. Save, export and recover the conversation (Linux)

```bash
./application/linux/doomsday conv list
./application/linux/doomsday conv show my-first-chat
./application/linux/doomsday conv export my-first-chat --format md  --out /media/<usb>/chat.md
./application/linux/doomsday conv export my-first-chat --format json --out /media/<usb>/chat.json

# Close the application, unplug, restart later, then:
./application/linux/doomsday conv show my-first-chat --json
./application/linux/doomsday conv import /media/<usb>/chat.json
```

Copies of `conversations/*.json` plus `config.json` and `profiles/` are a complete backup
of your user data. They can be read with any text editor. Conversations exported as
Markdown remain readable without this application.

## 6. Rebuild the runtime offline (Linux, when the binary does not start)

The package includes `inference/llama.cpp/source/llama.cpp-<commit>.tar.gz` and
`inference/llama.cpp/build-scripts/build_offline.sh`. You need a C++20 compiler, CMake and
Make/Ninja already on the machine (or in another preserved package). No Internet is used.

```bash
cd /media/<drive>/DOOMSDAY
mkdir -p /tmp/rebuild && cd /tmp/rebuild
tar xzf /media/<drive>/DOOMSDAY/inference/llama.cpp/source/llama.cpp-*.tar.gz
# Extract the application source archive if present, then:
bash /media/<drive>/DOOMSDAY/inference/llama.cpp/build-scripts/build_offline.sh \
     /tmp/rebuild /media/<drive>/DOOMSDAY
```

`build_offline.sh` configures llama.cpp with `GGML_NATIVE=OFF` (portable CPU build),
`-DBUILD_SHARED_LIBS=OFF`, and builds `doomsday`. See `offline-build.md` for exact
commands. If the application source archive is not in the package, the CLI-only fallback
is to build llama.cpp and use its tools; this is a documented gap (see section 9).

## 7. Windows procedure

This environment did not build a Windows binary. On Windows use one of these paths:

1. **Browser backend (works now, no build tools):**
   - Copy `application/browser/` to the Windows computer.
   - If Python 3 is installed: open a terminal in that folder and run
     `py -3 serve.py --port 8765`.
   - If Python is not installed: any local static server that sends COOP/COEP headers;
     without headers the single-thread fallback works for smaller models.
   - Open `http://127.0.0.1:8765/` in Chrome, Edge or Firefox, choose the local GGUF file,
     wait for loading, then chat. Exported chats are Markdown files.
   - Limits: browser memory (4 GiB per WASM instance), slower than native, no CLI
     features such as model registry or SHA-256 verification. Verify the package on
     Windows with PowerShell if needed:
     `Get-FileHash -Algorithm SHA256 <file>` and compare with `SHA256SUMS`.
2. **Rebuild from preserved source on Windows:**
   - Install a C++ build environment from preserved installers (MSVC Build Tools or
     MSYS2/MinGW + CMake + Qt 6 Widgets). The source uses standard C++20; POSIX-specific
     code is limited to `network_guard.cpp` (returns "not supported" on Windows) and
     `/proc` diagnostics (shows zeros/unknown on Windows). `src/core/util.cpp` currently
     reads `/proc/meminfo` for memory info and `unistd.h` in the CLI for `isatty`; a
     Windows port needs small compatibility shims (`_isatty`, `GetPhysicallyInstalledSystemMemory`).
     This port is **not implemented or tested**.
3. **WSL:** if a Linux environment is present on Windows, copy the Linux binary and run
   it there; GUI needs a WSLg display.

## 8. Emergency: no packaged binary will run

The browser backend and the preserved source are the last resort. If neither a browser
nor a compiler is available, the models and the Markdown/JSON conversations remain
readable and preserved for a later machine. Not reproducible from this package: the Qt 6
source/binaries for arbitrary platforms, a Windows native binary, and the original model
weights (only metadata is stored in `models/model-metadata/`).

## 9. What cannot be fully reproduced from the package

- A Windows native binary and Windows build toolchain (not bundled).
- Qt 6 for platforms other than the bundled Linux libraries.
- The exact build environment of the original machine (glibc version, CPU flags).
- Bit-for-bit reproducible builds: sources and flags are pinned, but a rebuild was not
  independently verified to be binary-identical.
- Large model files: only metadata and hashes recorded at packaging time are stored.
- Online content: none is needed or included.
