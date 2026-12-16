# PROJECT DOOMSDAY

An offline-first, self-sustaining AI preservation and inference system.

PROJECT DOOMSDAY keeps locally stored GGUF models usable without Internet access, cloud
accounts, API keys, telemetry, package managers or vendor infrastructure. It is a digital
preservation project with an inference engine, not a chat wrapper.

## What is in this repository

| Path | Contents |
|---|---|
| `src/core/` | Dependency-free core: GGUF reader, model registry, SHA-256, JSON, config, conversations, native llama.cpp engine, network isolation, diagnostics, knowledge library |
| `src/cli/` | Independent command-line interface (`doomsday`) |
| `src/gui/` | Native Qt 6 Widgets desktop application (`doomsday-gui`) |
| `browser/` | Offline browser WebAssembly backend (local HTML/CSS/JS + bundled wllama 4.0.0 + local WASM) |
| `third_party/llama.cpp/` | Pinned llama.cpp source snapshot (commit `557d16642f31c0de2a1781b6b5a2d9ab403e83c3`) |
| `third_party/wllama/4.0.0/` | Pinned wllama npm package source (MIT) used by the browser backend |
| `tools/`, `scripts/` | Integrity checker wrapper, DOOMSDAY package builder, isolated environment helpers |
| `tests/` | C++ core tests, CLI integration tests, browser test runner; small test model fixture |
| `docs/` | Offline documentation (installation, recovery, build, troubleshooting, architecture, dependencies, network, browser, WASI, knowledge) |
| `DOOMSDAY/` | Built self-contained preservation package (created by `scripts/build_doomsday.sh`) |
| `FEASIBILITY.md`, `ARCHITECTURE.md`, `ARCHITECTURE_DECISIONS.md`, `PROJECT_STATUS.md`, `TEST_RESULTS.md`, `KNOWN_LIMITATIONS.md` | Research, design, decisions, status, evidence and risks |

## Quick start (no network needed once built)

```bash
# CLI: discover and inspect local models
./build/doomsday --model-dir /path/to/models models
./build/doomsday inspect /path/to/models/model.gguf --ctx 2048

# CLI: one-shot inference (streams tokens to stdout)
./build/doomsday run -m /path/to/models/model.gguf -p "Hello" --ctx 2048 -n 64

# CLI: interactive chat with automatic local saving
./build/doomsday chat -m /path/to/models/model.gguf

# CLI: verify a model against a known SHA-256
./build/doomsday verify /path/to/models/model.gguf --sha256 <expected>

# GUI (X11/Wayland desktop)
./build/doomsday-gui --model-dir /path/to/models

# CLI with application-level network isolation (Linux seccomp)
./build/doomsday --isolate-network run -m /path/to/models/model.gguf -p "Hello"
./build/doomsday --isolate-network network-audit
```

Browser backend (local server only, never a public interface):

```bash
python3 browser/serve.py --port 8765
# open http://127.0.0.1:8765/ in Chrome/Firefox
```

Linux (Debian/Ubuntu) build prerequisites:

```bash
sudo apt-get install -y cmake ninja-build g++ qt6-base-dev qt6-base-dev-tools libgl-dev
```

Build and test:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
python3 browser/tests/run_wasm_test.py      # needs Chrome + python websockets
```

Android (optional, requires Android SDK + NDK):

```bash
cd android
ANDROID_HOME=/path/to/Android/Sdk ANDROID_NDK_HOME=/path/to/Android/Sdk/ndk/29.0.14206865 \
  ./gradlew :app:assembleDebug :app:testDebugUnitTest --offline
```

## How to use

1. Get a GGUF model file and note its path.
2. Discover and inspect models:
   `./build/doomsday --model-dir /path/to/models models`
   `./build/doomsday inspect /path/to/models/model.gguf --ctx 2048`
3. Run one-shot inference:
   `./build/doomsday run -m /path/to/models/model.gguf -p "Hello" --ctx 2048 -n 64`
4. Chat (saves conversations automatically):
   `./build/doomsday chat -m /path/to/models/model.gguf`
5. Manage conversations:
   `./build/doomsday conv list` / `conv show <id>` / `conv export <id> --format md`
6. Use the GUI:
   `./build/doomsday-gui --model-dir /path/to/models`
7. Use the browser backend (offline):
   `python3 browser/serve.py --port 8765` then open http://127.0.0.1:8765/
8. Use the Android app: install the APK, import a model, and chat. Conversations persist
   across app restarts.

To update the app, download the new release from the GitHub releases page and replace
the binaries (or install the new APK over the old one). Keep your data directory
(`~/.local/share/doomsday` or `DOOMSDAY_DATA_DIR`) so conversations and config survive.
Android APKs are signed with a release key stored in repository secrets; the same key
must be used for every release so the new APK installs over the old one.

## Preservation package

`scripts/build_doomsday.sh` creates `DOOMSDAY/` with the application binaries, the pinned
llama.cpp source archive, the browser backend, build scripts, docs, model metadata,
SHA256SUMS and license texts. Verify it offline with:

```bash
./DOOMSDAY/application/linux/doomsday verify-package ./DOOMSDAY
```

See `docs/recovery.md` for the full recovery procedure (Linux and Windows).

## Honest status summary

See `PROJECT_STATUS.md` and `TEST_RESULTS.md` for the detailed status of every deliverable.
The native CLI and GUI, GGUF registry, local conversation storage, network isolation,
browser WASM backend, and the offline knowledge library (text, HTML, PDF and EPUB
extraction with hybrid retrieval/RAG) are implemented and tested on this machine with
the included SmolLM2-135M fixture and a local 1.2B LFM2.5 model. The WASI backend is
experimental (built and tested on the SmolLM2-135M fixture under Wasmtime; see
`docs/wasi-feasibility.md`). Android reuses the shared C++ core and is built with
Gradle; it provides model load, streaming chat with Stop, RAG, conversation persistence,
persisted model capabilities and measured load time/memory; see TEST_RESULTS.md.
Nothing here provides anonymity or protection against a compromised operating system.

## License

Project code: MIT (see `LICENSE`). Third-party components keep their own licenses; see
`docs/dependency-inventory.md` and `LICENSES/`.
