# PROJECT STATUS

Last updated: 2026-12-16 (development session on Linux Mint 22.3, x86_64).

## Deliverable status

| # | Deliverable | Status | Evidence / note |
|---|---|---|---|
| 1 | Linux desktop application (Qt 6 Widgets) | **Implemented; smoke-tested** | Builds; `QT_QPA_PLATFORM=offscreen doomsday-gui --smoke-test` exits 0 with all pages built. Interactive clicking and visual layout were not manually reviewed. |
| 2 | Independent CLI (`doomsday`) | **Implemented; tested** | CLI integration suite (see `TEST_RESULTS.md`) |
| 3 | Native llama.cpp backend | **Implemented; tested** | Fixture SmolLM2-135M and user file LFM2.5-1.2B Q8_0 generated text; pinned llama.cpp commit recorded |
| 4 | Browser WebAssembly backend | **Implemented; tested on Chrome headless** | Local wllama 4.0.0 + WASM; streaming completion from local GGUF via local server. Firefox/Safari/WebGPU/large-model paths untested |
| 5 | WASI feasibility + implementation if viable | **Experimental; built and tested on one model** | wasi-sdk 35 built `llama-simple.wasm` (10.5 MB); ran under Wasmtime 48.0.11 with SmolLM2-135M fixture (8 tokens, 50.3 tok/s decode, 134.9 ms load). No chat template, not primary backend. See `docs/wasi-feasibility.md` |
| 6 | GGUF model manager | **Implemented; tested** | Read-only parser, discovery, metadata, quantization, context, parameters, size, SHA-256 verify, profiles, compatibility diagnostics, memory estimate, missing-drive handling |
| 7 | Offline configuration and conversation storage | **Implemented; tested** | JSON files, atomic writes, Markdown/JSON export, import, restart recovery tested |
| 8 | Network isolation and network activity audit | **Implemented; tested (with documented limits)** | seccomp AF_INET/AF_INET6/AF_PACKET block; selftest; strace shows zero network syscalls in isolated inference; physical disconnection and `unshare -n` not possible in this session |
| 9 | Portable preservation package (`DOOMSDAY`) | **Implemented; built and tested** | `scripts/build_doomsday.sh`, `verify-package`, recovery test (see `TEST_RESULTS.md`) |
| 10 | SHA-256 verification utility | **Implemented; tested** | Core tests vs FIPS vectors; CLI vs `sha256sum`; `verify-package` |
| 11 | Dependency and license inventory | **Implemented** | `docs/dependency-inventory.md`, `SBOM.json`, `LICENSES/` |
| 12 | Offline installation guide | **Implemented (documentation)** | `docs/installation.md` |
| 13 | Offline build guide | **Implemented (documentation)** | `docs/offline-build.md`; rebuild script `scripts/build_offline.sh` |
| 14 | Recovery guide | **Implemented (documentation + tested procedure)** | `docs/recovery.md`; automated recovery test |
| 15 | Architecture documentation | **Implemented (documentation)** | `ARCHITECTURE.md` = `docs/architecture.md`; `ARCHITECTURE_DECISIONS.md`; `FEASIBILITY.md` |
| 16 | Automated test suite | **Implemented; tested** | C++ core tests, CLI integration tests, browser WASM test, recovery test, GUI smoke, KB smoke |
| 17 | Test results | **Implemented** | `TEST_RESULTS.md` with actual observed output |
| 18 | Known limitations and unresolved risks | **Implemented** | `KNOWN_LIMITATIONS.md`, `FEASIBILITY.md` risks, `docs/wasi-feasibility.md` |
| 19 | Android app | **Implemented; built and emulator-tested** | Compose UI + Kotlin JNI bridge over shared C++ core; model import/load/unload, context settings, streaming chat with Stop, RAG toggle, knowledge import/search/stats/list, conversation create/load/list/persistence across restart, persisted model capabilities and measured load time/memory, app-launch smoke test. Debug APK built with Gradle and exercised on API 29 emulator. Physical device and full instrumentation run not completed; see notes below. |

## Completed work

- Stage 1 research and feasibility (`FEASIBILITY.md`), evaluated existing tools (wllama,
  llama.cpp WASI target, Qt availability).
- Stage 2 architecture, ADRs, dependency graph, threat model, test strategy.
- Stage 3 working prototype: GGUF discovery/inspect/registry, native llama.cpp engine
  with streaming/cancellation/chat templates/sampling, CLI (models, inspect, verify, run,
  chat, conv, profile, config, knowledge, diagnostics, network-audit, verify-package, docs),
  Qt Widgets GUI with 9 pages wired to the same core, conversations saved/exported/imported.
- Stage 4 browser backend with vendored wllama 4.0.0, local server, automated Chrome test.
- Stage 5 preservation package builder, integrity checker, offline docs, source archives,
  Qt runtime bundling for GUI, model metadata recording (no model copies), recovery test.
- Stage 6 validation tests: no-network startup, isolated inference, strace network audit,
  model integrity, conversation persistence after restart, missing/broken files, memory
  pre-check refusal, invalid GGUF handling, JSON overwrite protection, CLI fallback
  independent of GUI, GUI headless smoke.
- Stage 7 knowledge base and local RAG: SQLite store with FTS5, document chunking,
  built-in hash and GGUF embedders, hybrid retrieval with sparse-only fallback, RAG
  prompt with untrusted reference passages, citations, conflict detection, acquisition
  (URL/feed/sitemap/crawl/repo), versioning, sync, export/import, and built-in PDF
  (`pdf-basic-zlib`) and EPUB (`epub-zip`) extraction. CLI exposes `doomsday kb` and
  `--kb`/`--rag` for `run` and `chat`. Covered by core tests (see `TEST_RESULTS.md`).
- Android scaffold under `android/`: shared C++ core via CMake with llama.cpp and
  SQLite with `SQLITE_ENABLE_FTS5=1`, Kotlin `DoomsdayBridge` JNI layer, Compose UI with
  Model/Chat/Knowledge tabs, ProGuard keep rules, `minSdk 29`, `targetSdk 36`, ABIs
  `arm64-v8a` and `x86_64`. JNI supports model load/unload, context settings/info,
  streaming generation with atomic cancel, RAG generation, and knowledge ingest/search/
  list/stats. `./gradlew :app:assembleDebug` succeeded; `:app:testDebugUnitTest` is
  `NO-SOURCE`. On the API 29 emulator (`yt_probe_api29`) with the SmolLM2-135M fixture:
  model loaded (`n_ctx=1024`, threads 4), context changed to 512, streaming showed partial
  text, Stop halted generation, knowledge stats loaded without the FTS5 error, a text
  document imported (`documents=1 chunks=1 versions=1 embeddings=1`), search returned the
  passage, and RAG generation returned answer text with the imported citation (output hit
  `[context exhausted]` at max tokens 400 / context 512).

## Current work / outstanding tasks

- WASI backend remains experimental: only the `llama-simple` example (raw prompt, no
  chat template) was built and tested with the tiny fixture. Wasmtime is not included in
  the DOOMSDAY package; the module requires `-W all-proposals=y`.
- No Windows binary; Windows port needs small POSIX shims (not implemented).
- GUI interactive end-to-end click-through and visual review not performed (only
  headless construction smoke test).
- Knowledge base and local RAG: implemented in the `kb` subsystem and documented in
  `docs/knowledge-library.md`. Built-in PDF (`pdf-basic-zlib`) and EPUB (`epub-zip`)
  extraction work for common files, with limits: no OCR for scanned PDFs, no decoding
  of complex font encodings/ToUnicode maps, no encrypted PDFs or DRM EPUB. The desktop Qt
  GUI has no dedicated knowledge/RAG page; RAG is available in the CLI (`--kb`/`--rag`)
  and in the Android Chat tab.
- Android: instrumented tests added for conversation create/load/list/persistence,
  streaming and cancellation, app launch, and a model/knowledge smoke test. The Knowledge
  tab exposes a "List documents" action calling `nativeKnowledgeList()`. The test APK
  installed on the API 29 emulator, but the instrumentation run did not finish within
  the available time, so a passing result was not captured. Physical device install was
  rejected (`INSTALL_FAILED_USER_RESTRICTED`); only the API 29 emulator was used. Android
  RAG generation is non-streaming.
- Browser: Firefox/Safari, WebGPU path, large (>4 GiB) model loading not tested.
  Chrome 158 persistent File System Access handle restore across a browser restart was
  tested on 2026-12-16 and passed (fixture model).
- Qwen2.5-Omni multimodal model not generation-tested; DeepSeek file on user's drive is
  invalid (zeros), reported cleanly.
- Physical Wi-Fi/cable disconnection test and `unshare -n` test skipped in this
  environment (strace audit passed instead).
- Reproducible build not independently verified.

## Known bugs

- None confirmed in the tested paths. The DeepSeek file found on the user's drive is not
  a GGUF file (all zero bytes at the start); this is bad input data, not an app bug, and
  the app reports "invalid GGUF model: not a GGUF file (bad magic)".
- GUI: when generation is cancelled after some text was produced, the partial reply is
  saved as an assistant message; acceptable but the UI shows "[cancelled]" only when no
  text was produced. Not a failure; noted for clarity.
- Network-isolation selftest is not run automatically on every isolated command (it is
  run by `network-audit`); an isolated run makes zero socket syscalls by design. If the
  filter installation fails, the command exits 2 with an error.

## Test results summary

See `TEST_RESULTS.md` for commands and observed output. Headline numbers from the last
run: core tests **218 checks / 0 failed** (re-run 2026-12-16; includes KB PDF/EPUB
extraction and RAG tests); CLI integration 52 passed / 0 failed / 1 skipped
(`unshare -n` not permitted); browser WASM streaming test PASS in headless Chrome;
Chrome File System Access handle restore across a browser restart PASS (2026-12-16);
GUI smoke exit 0; DOOMSDAY package built (191 MB, 218 files, verify-package PASS);
recovery test 19 passed / 0 failed including offline rebuild from the preserved source
archive; WASI module built and generated 8 tokens under Wasmtime; Android debug APK
built with Gradle and emulator flows passed on API 29 (details under "Completed work").

## Architectural decisions

See `ARCHITECTURE_DECISIONS.md` (ADR-001 … ADR-018).

## Technical debt

1. Native Windows/macOS port is not implemented; POSIX calls in `diagnostics.cpp`,
   `util.cpp` (`/proc/meminfo`) and CLI `isatty` need shims.
2. `format_chat_prompt` does not parse arbitrary Jinja templates; it relies on
   llama.cpp's built-in template set and falls back to ChatML. Some models with custom
   Jinja templates will get the fallback prompt.
3. GGUF parser stores arrays as counts only; models with per-layer array metadata get an
   "unknown" KV-cache estimate.
4. Context is rebuilt per turn (no KV cache reuse); slower on long conversations.
5. Browser rebuild from source (Emscripten toolchain) is not scripted/bundled; only the
   pinned wllama artifacts are preserved.
6. Qt runtime bundling copies libraries heuristically from `ldd`; it was smoke-tested
   only on this machine. A cleaner Qt deployment tool (windeployqt analogue) is not used.
7. Tests rely on Python for the browser driver and recovery helper; the core CLI tests
   use bash and coreutils. `sha256sum`/`strace`/`unshare` are optional and skip cleanly
   when absent or not permitted.
8. `scripts/build_doomsday.sh` uses `python3` to enumerate model metadata; if Python is
   absent it still packages the app but skips per-model metadata files.
9. PDF extraction is a heuristic `pdf-basic-zlib` parser without font encoding or
   `ToUnicode` decoding; EPUB extraction is a minimal ZIP/OPF reader without DRM
   support. Neither was tested against a large sample of real-world PDFs/EPUBs.
10. Android instrumented tests exist but were not run to completion on the emulator; the
    JNI bridge and UI were checked on an API 29 emulator. RAG generation on Android is
    non-streaming. The bundled test model asset is 101 MB and may need removal or
    documentation.
