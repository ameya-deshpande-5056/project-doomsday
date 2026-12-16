# Known Limitations and Unresolved Risks

This list is deliberately blunt. Nothing that was not tested is claimed as working.

## Platform and build

- **Linux x86_64 only was built and tested.** Windows and macOS native binaries are not
  built. Windows recovery relies on the browser backend or a future port. The POSIX
  dependencies are isolated (`unistd.h` in diagnostics/CLI, `/proc` reads, seccomp) but
  not yet ported.
- **glibc/CPU compatibility:** prebuilt binaries need a compatible glibc and x86_64 CPU.
  The DOOMSDAY package binaries are built with `GGML_NATIVE=OFF` for portability, but glibc from the
  build host (Linux Mint 22.3 / Ubuntu 24.04 era) is the floor unless rebuilt from the
  preserved source.
- **Qt GUI dependency:** the GUI needs Qt 6 libraries and a desktop stack. Bundled Qt
  libraries were copied heuristically and tested only with the offscreen smoke test on
  this machine. A GUI that fails to start never blocks the CLI.
- **Reproducible builds are not verified.** Sources and flags are pinned; bit-for-bit
  equality across compilers/machines was not tested. Build timestamps are embedded.
- **No CI configuration is required or included.** Tests were run manually via CTest,
  bash and Python. CI cannot be assumed to exist in recovery conditions.

## Inference

- **Architecture coverage is fixed** to the pinned llama.cpp snapshot (189 architecture
  names). New model families need a source update and rebuild. Multimodal models such as
  `qwen2vl` may need projection files (`mmproj`) and were not verified for text-only use;
  the app does not manage multimodal inputs.
- **DeepSeek file on the development machine was invalid** (began with zero bytes). It is
  reported as invalid GGUF and untouched. No inference test was possible on that file.
- **Memory estimates are approximate:** f16 KV cache assumption, scalar KV-head metadata,
  128 MiB overhead constant. Actual peak memory can exceed the estimate; the precheck is a
  guardrail, not a guarantee. `allow_ram_overcommit` allows deliberate override.
- **GPU acceleration (Vulkan/CUDA) was not built or tested.** `--gpu-layers` is passed to
  llama.cpp; without a GPU backend in the build it behaves like CPU. WebGPU is only
  present in the browser path via wllama and was not exercised (CPU WASM was used).
- **Chat templates:** llama.cpp's `llama_chat_apply_template` handles its built-in list,
  not arbitrary Jinja. Unsupported templates fall back to ChatML, which can produce poor
  output for some models. `--raw` and `use_chat_template=false` bypass templates.
- **No KV-cache reuse across turns:** each turn rebuilds and reprocesses the prompt.
  Reliable but slower on long chats; cancellation is cooperative and may not interrupt a
  single long decode kernel instantly.
- **Performance numbers** measured here: SmolLM2-135M Q4_K_M ~118 tok/s (4 threads, short
  prompt) on native; LFM2.5-1.2B Q8_0 ~14.6 tok/s (8 threads, 2048 ctx) on native.
  These are this machine's observations, not general benchmarks.

## Browser backend

- Built on vendored **wllama 4.0.0**; only the **prebuilt** WASM was available. The
  wllama build toolchain (Emscripten/Docker/npm) is not preserved; the npm source package
  is preserved but rebuilding its WASM offline was not attempted.
- Tested with **Chrome 158 and Firefox 161** on one model (SmolLM2-135M Q4_K_M, CPU
  WASM). Firefox also passed a WebGPU-enabled run. Safari and mobile browsers were not
  tested. Models near or above 4 GiB and long context were not tested. Persistent File
  System Access handle restore across a full Chrome restart was tested on Linux on
  2026-12-16 with Chrome 158 and passed (the handle stayed in IndexedDB, permission
  returned to `prompt`, and the model loaded after `Allow`). Firefox does not implement
  `showOpenFilePicker`, so that feature is unavailable there.
- One WASM instance is limited to 4 GiB memory; large models need COOP/COEP multithreading
  (and browser/OS limits still apply). Browser inference is much slower than native.
- Local model files are selected by the user; browsers do not expose paths. Persistent
  file handles need Chromium's File System Access API; other browsers require re-selection.
  OPFS is not used for local file caching by this page (wllama's OPFS cache is for URL
  downloads, which this app avoids).
- Requires a local HTTP server (supplied: `serve.py`, Python stdlib) for module workers.
  `file://` is not reliable.
- The page is not hardened against a compromised browser or browser extensions.

## WASI backend

- Experimental only. Built with wasi-sdk 35.0 (toolchain `wasi-sdk-p3.cmake`, target
  `wasm32-wasip3`) and tested only as `llama-simple.wasm` (raw prompt, no chat template)
  under Wasmtime 48.0.11 on the 135M fixture. Not a primary backend; no
  chat-template/common library support, no GUI, model access only through Wasmtime
  `--dir` preopens, 32-bit memory limits. Wasmtime 48 rejects the module unless
  `-W all-proposals=y` is given (checked: `exceptions=y` and
  `exceptions=y,stack-switching=y` are rejected). The Wasmtime runtime is not bundled in
  the DOOMSDAY package and must be preserved separately. Larger models and true multi-threaded decode
  were not tested. See `docs/wasi-feasibility.md`.

## Preservation and recovery

- **No Windows binary** in the package. Windows recovery is browser backend or rebuild.
- **Qt source** is not preserved (size); LGPL notice and dynamic libs are provided. If a
  bundled Qt library is missing on another machine, use the CLI.
- **Models are not copied** into the package (by design); only metadata JSON is recorded.
  The user must preserve GGUF files separately and keep SHA-256 values to verify them.
- **Model metadata paths** are hints; drives mount at different paths after recovery.
- **Source archive** covers the application and pinned llama.cpp, but not the compiler,
  Qt development files, Emscripten toolchain, wasi-sdk or Wasmtime. Those must be present
  on the recovery machine from other preserved media. This is stated in `recovery.md`.
- **No encrypted backups** or built-in backup scheduling. Conversations/config are plain
  JSON readable by any user with file access.
- **`verify-package` checks what is listed** in SHA256SUMS; SHA256SUMS itself is not signed.
  An attacker who can rewrite the whole package and its hash list is not detected. Keep a
  known-good hash of the package or store it on separate media.

## Security and privacy limits

- **No anonymity and no protection against a compromised OS/kernel/hypervisor/display
  server/another process with the same user rights.** The network isolation is an
  in-process seccomp filter on IP socket creation; it does not block inherited sockets,
  AF_UNIX, files, other processes, or the browser/OS network stack.
- Seccomp isolation is implemented only on Linux x86_64/aarch64. On other platforms the
  option fails with a clear "not supported" message.
- **Physical disconnection test was run** in an isolated Linux network namespace (only
  loopback up) on 2026-12-15; inference and `network-audit` passed. `unshare -n` is still
  blocked by the host policy for unprivileged users; the strace syscall audit also passed
  with zero network syscalls.
- The browser's Content-Security-Policy limits page resources to `'self'`, but the browser
  itself and extensions are outside the app's control.
- Local data is not encrypted; local file permissions are the OS's responsibility.
- Model output is plain text; the app never executes model-generated commands. There is no
  tool execution or remote administration feature.

## Android

- **Emulator only; no physical device test.** The Android app was built with Gradle and
  exercised on the API 29 emulator (`yt_probe_api29`, x86_64). A physical device install
  was rejected with `INSTALL_FAILED_USER_RESTRICTED`, so device-specific behavior is
  unverified.
- **Instrumented tests were added but not run to completion.** App-launch, model/knowledge
  smoke, conversation persistence, and streaming/cancellation tests exist, but the
  `am instrument` run did not finish in the available time, so a passing result was not
  captured.
- **RAG generation on Android is non-streaming** (`nativeGenerateWithKnowledge`); only
  plain generation streams tokens.
- **No unit tests** beyond the instrumented ones; `testDebugUnitTest` is `NO-SOURCE`.
- **The bundled test model asset is 101 MB** and may need removal or documentation if
  the repository is published.
- **Capabilities and resource usage are measured on load** (time and memory) and stored
  with the model record; estimates remain approximate.

## Knowledge library

- Supported inputs include `.txt`, `.md`, `.markdown`, `.org`, `.rst`, `.html`/`.htm`,
  `.pdf` and `.epub`. PDF extraction is a minimal content-stream extractor (`pdf-basic-zlib`);
  EPUB extraction is a minimal ZIP/OPF reader (`epub-zip`). Complex PDF font encodings,
  encrypted PDFs, DRM EPUB and very large documents may extract partial or garbled text.
  Retrieval uses a local hybrid search (lexical + hash embeddings) and feeds RAG prompts;
  it is not a full semantic vector database. There is no desktop GUI page for the library,
  but the Android app has a small Knowledge tab.
- No automatic indexing of arbitrary folders; documents must be copied into the library
  directory or read directly with other tools.
