# Architecture

## 1. Purpose and constraints

PROJECT DOOMSDAY preserves a user's ability to run inference on locally stored GGUF
models and to keep their conversations and configuration readable, exportable and
recoverable without Internet infrastructure. The system is built from three independent
inference backends that share no runtime code with each other:

- **Backend A (native, primary):** C++20, pinned llama.cpp, CPU inference with optional
  GPU layer offload passed to llama.cpp. Used by both the CLI and the Qt GUI.
- **Backend B (browser WebAssembly):** local HTML/CSS/JS page using a vendored wllama
  4.0.0 runtime and a locally bundled `wllama.wasm`. Fully separate from the desktop code.
- **Backend C (standalone WASI, experimental):** llama.cpp compiled with wasi-sdk for
  Wasmtime. See `docs/wasi-feasibility.md`. It never replaces the native engines.

Non-goals: cloud inference, accounts, telemetry, embedding/vector services, remote
administration, arbitrary execution of model output, and claims of anonymity or
protection against a compromised operating system.

## 2. Component diagram

```text
                         +--------------------------------------------------+
                         |                 doomsday (CLI)                    |
                         |  models inspect verify run chat conv profile      |
                         |  config knowledge diagnostics network-audit       |
                         |  verify-package docs                                  |
                         +----------------------+---------------------------+
                                                | links
                         +----------------------v---------------------------+
                         |            doomsday_core (static lib)            |
                         |                                                  |
                         |  gguf.cpp      read-only GGUF metadata + tensors |
                         |  registry.cpp  discovery, resolve, inspect       |
                         |  sha256.cpp    integrity verification            |
                         |  config.cpp    config.json + per-model profiles  |
                         |  conversation  JSON conversation store/export    |
                         |  inference.cpp LlamaEngine (llama.cpp API only)  |
                         |  network_guard seccomp IP-socket blocking        |
                         |  diagnostics   system/runtime/network report     |
                         |  knowledge     local document list/search, kb/RAG |
                         |  json/util     dependency-free helpers           |
                         +---------+----------------------+-----------------+
                                   | links                | links
                    +--------------v---------+   +--------v------------------+
                    | llama (static, pinned  |   | Qt 6 Widgets (GUI only)   |
                    | llama.cpp snapshot)     |   | doomsday-gui              |
                    | ggml + ggml-cpu         |   |  pages: dashboard, models,|
                    +------------------------+   |  chat, conversations,     |
                                               |  config, diagnostics,     |
                                               |  storage, docs, recovery  |
                                               +---------------------------+
                                                                  |
                                                         ChatWorker (QThread)
                                                         -> LlamaEngine

Separate, no shared code with desktop:

  browser/index.html + app.js + style.css
     -> vendor/wllama/index.js  -> vendor/wllama/wasm/wllama.wasm (bundled)
     -> local model file via File System Access API / <input type=file>
     -> optional remembered FileSystemFileHandle in IndexedDB

  WASI (experimental): llama-simple.wasm / doomsday-wasi.wasm
     -> Wasmtime with --dir preopened model access
```

The CLI does **not** link Qt. The GUI does **not** link QtNetwork. No core file opens a
network socket. `network_guard.cpp` only installs a seccomp filter that denies IP socket
creation.

## 3. Interfaces (key C++ types)

- `GgufInfo parse_gguf(path)` — read-only parse of header, metadata and tensor table.
  Never writes to the model file. Rejects non-GGUF, unsupported versions, truncated data
  and oversized counters with an error string.
- `MemoryEstimate estimate_memory(info, n_ctx, file_bytes)` — file size (mmap) + KV cache
  estimate (f16, all layers) + 128 MiB overhead. Reports `known=false` when metadata is
  insufficient.
- `ModelRegistry(dirs).scan()/resolve()/inspect_file()` — recursive discovery, skipping
  split continuation shards (`-00002-of-0000N.gguf` included via first shard), dedupe,
  graceful handling of missing directories and unreadable files.
- `Config` — `<data_dir>/config.json`: model dirs, defaults, network isolation flag,
  RAM overcommit flag. Per-model profiles are JSON under `<data_dir>/profiles/<key>.json`
  where `<key>` is the sanitized model basename without `.gguf`.
- `ConversationStore` — `<data_dir>/conversations/<id>.json`, format
  `doomsday.conversation.v1`: `id, title, model, created_at, updated_at, messages[]`
  where each message is `{role, content, timestamp}`. Exports JSON or Markdown. Import
  never overwrites an existing id.
- `LlamaEngine::load(path, LoadOptions)` / `generate(prompt, GenParams, on_piece, cancel)`
  — model load/reload/unload, context creation, chunked prompt processing, sampling chain,
  streaming UTF-8-safe pieces, cooperative cancellation through an `std::atomic<bool>` and
  llama.cpp's abort callback.
- `install_network_block()` / `network_block_selftest()` — Linux seccomp BPF filter and
  test, described in `docs/network-isolation.md`.
- `KnowledgeLibrary(root)` — list/read/search local text, Markdown and HTML documents
  (tags stripped). Independent of inference.

## 4. Inference pipeline (native)

1. Resolve the model, inspect metadata, merge defaults with the model profile and CLI
   overrides.
2. Estimate memory for the requested context and compare with `MemAvailable` from
   `/proc/meminfo`. Refuse with an explanation unless `allow_ram_overcommit=true`.
3. Load model with llama.cpp (CPU only by default; `--gpu-layers` passes through).
4. Create a context with `n_ctx`, `n_batch = min(n_ctx, 512)`, configured threads,
   `no_perf = true`, and an abort callback bound to the cancellation flag.
5. Build the prompt: either raw text, or messages (`system` + history + user) formatted
   with the model's `tokenizer.chat_template` via `llama_chat_apply_template`; if that
   template is not supported, fall back to ChatML.
6. Tokenize with special tokens enabled. Reject prompts at or above `n_ctx` with token
   counts in the message.
7. Clear KV memory, decode the prompt in `n_batch` chunks (logits requested on the final
   prompt token only).
8. Sample with a chain: penalties (if repeat penalty > 1), top-k, top-p, min-p, temp, dist
   (greedy when temperature ≤ 0). Stream detokenized pieces through a UTF-8 boundary
   buffer. Decode each generated token until EOG, token limit or context limit.
9. Return text, token counts, time and speed; check `cancel` between steps.

Model unloading/switching frees context and model; the GUI worker reuses a loaded model
when path and options match and reloads otherwise.

## 5. Data flow: conversation persistence

```text
CLI run/chat or GUI Chat page
  -> append user message (ISO-8601 UTC)
  -> build prompt from system + saved messages + new user text
  -> generate (assistant may stream)
  -> append assistant message
  -> ConversationStore::save -> atomic write data_dir/conversations/<id>.json
  -> later process reads the same JSON -> conv list/show/export/import/GUI archive
```

GUI chat is executed on `ChatWorker` in a `QThread`; results return as queued signals.
The GUI thread never runs model loading or token generation.

## 6. Storage layout

```text
<data_dir>/                    (default ~/.local/share/doomsday, override DOOMSDAY_DATA_DIR)
├── config.json                global settings
├── profiles/<model-key>.json  per-model overrides
├── conversations/<id>.json    conversations
├── knowledge/                 optional document library (user files, originals untouched)
└── models/                    optional default model directory

DOOMSDAY/                   (portable package, see docs/recovery.md)
├── README.md  MANIFEST.json  SHA256SUMS  LICENSES/
├── application/linux/         doomsday, doomsday-gui (+ bundled Qt libs/plugins when available), lib/
├── application/browser/       browser app + vendor wllama
├── application/windows/       README (no Windows binary built in this environment)
├── inference/llama.cpp/       source archive, patches/ (none), build-scripts/, binaries/
├── inference/wasm/            browser WASM binaries, source package, documentation
├── inference/dependencies/    inventory, SBOM
├── models/model-metadata/     metadata JSON of scanned user models (no model copies)
├── documentation/             these docs
├── configuration/             default config template
├── tools/integrity-checker/   portable SHA-256 verification script + CLI instructions
├── tools/diagnostics/         diagnostics helper
├── conversations/             empty inbox for user exports (optional)
├── backups/                   README only
└── wasi/                      experimental WASI binary/docs if built
```

## 7. Network model and threat model

**Design controls**

- No networking code is linked into the CLI or core. The GUI does not link QtNetwork.
- No analytics, crash reporting, update checks, license checks or remote configuration.
- Browser page uses a strict Content-Security-Policy and only `'self'` resources; the
  local server binds to 127.0.0.1 and sends COOP/COEP.
- Optional seccomp filter returns `EACCES` for `socket(AF_INET/AF_INET6/AF_PACKET)`;
  AF_UNIX remains allowed for the display server. The filter applies to all threads
  created after installation (a seccomp filter is inherited across threads and forks).
- No remote execution interface, no background service, no auto-start entries.
- Model output is shown as text. It is never executed as commands.

**Assets**: model files (integrity), conversations and configuration (confidentiality,
availability), user's ability to run locally (availability), offline package (integrity).

**Adversaries considered**: passive/active network observers (no traffic exists from the
app), a curious OS user (local files are readable by the same user; the app does not add
encryption), a malicious model file (parser is read-only and bounds-checked; llama.cpp
parses weights in-process and is not hardened as a sandbox), an attacker on the local
network (no listener except the optional local-only Python server when the user starts it).

**Limits (explicitly not protected)**: a compromised OS, kernel, hypervisor, display
server, firmware, or another process with access to the same files can read, modify or
exfiltrate everything. Seccomp isolation protects only the current process's IP socket
creation; a compromised host can use existing sockets, other processes, or other means.
The browser backend inherits all browser and OS risks. The app gives no anonymity.

## 8. Build strategy

- One CMake project builds pinned llama.cpp, `doomsday_core`, `doomsday`, `doomsday-gui`
  and `doomsday-tests`. CMake and Ninja are build-time only; runtime needs no package
  manager.
- llama.cpp is built static (`BUILD_SHARED_LIBS=OFF`, examples/tools/server/tests off,
  curl off). Default development build uses `GGML_NATIVE=ON`; the DOOMSDAY package release uses a
  generic build (`GGML_NATIVE=OFF`) for portability.
- Browser assets are copied/vendored, no bundler and no CDN.
- WASI build follows llama.cpp's documented recipe and is kept out of the default build.

## 9. Testing strategy

- `tests/test_core.cpp`: JSON, SHA-256 vectors (empty, `abc`, 448-bit message, 1M `a`,
  file hashing), GGUF metadata/memory estimation/invalid files/split names, config and
  profiles, conversation save/load/export/import/delete, registry discovery/resolve,
  knowledge library, network guard (forked child).
- `tests/run_cli_tests.sh`: end-to-end CLI on the small fixture: discovery, inspect,
  verify vs `sha256sum`, streaming generation, JSON output, chat + persistence + restart,
  export/import, config/profile, diagnostics, isolation selftest, strace audit, failure
  cases (broken file, missing model, too-long prompt), knowledge, docs.
- `browser/tests/run_wasm_test.py`: local server + headless Chrome via DevTools protocol,
  fetches the fixture locally, loads it in wllama, streams a completion and verifies output.
- `scripts/test_recovery.sh`: builds a DOOMSDAY package in a temporary directory, verifies it, copies
  it to another location, removes access to the repository, and runs the recovered CLI
  with a fresh data directory and a model file to prove the offline scenario.
- GUI: `doomsday-gui --smoke-test` with `QT_QPA_PLATFORM=offscreen` constructs all pages
  and exits cleanly. Interactive GUI flows and visual layout were not clicked through.
- CI is not required to build or run the app. Tests are plain CTest/bash/Python.

## 10. Extensibility

The knowledge library is a separate module and CLI command; PDF/EPUB text extraction and
local RAG (hybrid retrieval, citations, conflict detection) are implemented in the
`kb` subsystem and do not touch inference. Embeddings use only local embedders
(built-in hash or a local GGUF model); no external embedding API or cloud vector
database is used. Model capability records and measured load-time resource usage are
stored with the model metadata. Context handling (stop, omit_older/compact, new_conversation)
is shared by the CLI and GUI through the core.
