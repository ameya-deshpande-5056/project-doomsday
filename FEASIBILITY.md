# Feasibility Assessment (Stage 1)

Date: 2026-12-15. Environment examined: Linux Mint 22.3 (Zena), x86_64, 12 CPU threads,
about 14 GiB RAM, GCC 13.3.0, CMake 3.28.3, Ninja, Qt 6.4.2 (Widgets, Concurrent, SQL,
Network libraries installed; **no Qt Quick/QML development files**), Python 3.13, Node 18,
Chrome and Firefox present, no Emscripten SDK, no wasi-sdk, no Wasmtime.

Three GGUF files were present on the user's drive (outside the repository):

- `DeepSeek-R1-Distill-Qwen-1.5B-Fully-Uncensored.Q4_K_M.gguf`: starts with zero bytes,
  not a valid GGUF file. The registry reports this cleanly. The file was not modified.
- `Huihui-LFM2.5-1.2B-Thinking-abliterated.Q8_0.gguf`: valid GGUF, architecture `lfm2`,
  1.17B tensor elements, metadata context 128000.
- `Qwen2.5-Omni-7B-abliterated.i1-Q4_K_M.gguf`: valid GGUF, architecture `qwen2vl`,
  7.6B tensor elements, metadata context 32768, 4.68 GB.

A small test model (`SmolLM2-135M-Instruct-Q4_K_M.gguf`, 105,454,432 bytes, llama
architecture) was downloaded during development into `tests/fixtures/` for automated
tests and browser tests. No test model is bundled into the preservation package.

## Findings

### llama.cpp

- Upstream: `https://github.com/ggml-org/llama.cpp`, pinned commit
  `557d16642f31c0de2a1781b6b5a2d9ab403e83c3` (2026-12-15), MIT license.
- Build system: CMake. Static `llama` target builds with C++17/20 on GCC 13. The current
  API uses `llama_model_load_from_file`, `llama_init_from_model`, the extended batch API
  (`llama_batch_ext_*`, `llama_process` with `LLAMA_PROCESS_TYPE_DECODE`), and sampler
  chains (`llama_sampler_chain_init`, `llama_sampler_sample`). The old `llama_batch_get_one`
  helper is deprecated in this snapshot, so the engine uses the new API.
- GGUF v2/v3 metadata and tensor tables are simple enough to parse independently for
  read-only inspection and memory estimates without loading weights (implemented in
  `src/core/gguf.cpp`). The pinned source's architecture list was extracted into
  `src/core/supported_archs.inc` (189 names) for compatibility diagnostics.
- Chat templates: `llama_chat_apply_template` supports a built-in list of templates (it is
  not a Jinja interpreter). The engine uses the GGUF `tokenizer.chat_template` when
  supported and falls back to ChatML. Both tested models (SmolLM2 `llama`, LFM2.5 `lfm2`)
  used their model template successfully in tests.
- CPU segment is the universal fallback. Vulkan/CUDA were not built or tested in this
  environment; the `--gpu-layers` option is passed through to llama.cpp and is untested on
  GPU hardware here.

### Qt 6 desktop

- Qt 6.4.2 is installed with Widgets development files. Qt Quick (QML) development files
  are **not** installed, and the system has no package installation planned for recovery
  machines. Therefore the GUI is implemented with Qt 6 Widgets and C++20, not QML. This is
  a deviation from "QML where appropriate", recorded in `ARCHITECTURE_DECISIONS.md`.
- `QThread`, `QtConcurrent::run` and standard widgets cover streaming, cancellation and
  background SHA-256. QtNetwork is deliberately not linked.
- A GUI with bundled Qt libraries still depends on system X11/Wayland/xcb/glibc
  libraries. The CLI is the primary fully portable recovery interface.

### Browser WebAssembly

- Existing implementation evaluated: **wllama 4.0.0** (npm `@wllama/wllama`, MIT, released
  2026-11-22). It already compiles llama.cpp to WebAssembly with SIMD/relaxed SIMD,
  WebGPU support, worker-based inference, automatic single/multi-thread selection, OPFS
  caching for downloaded models, and model sharding for models beyond 4 GB. Reimplementing
  it would add risk without benefit, so it is vendored (JS + 10.8 MB `wllama.wasm` +
  license) under `browser/vendor/wllama/` and pinned in `third_party/wllama/4.0.0/`.
- No Emscripten SDK is installed here. Building wllama/llama.cpp from source for the
  browser was not attempted; the pinned prebuilt wllama WASM binary is used instead and
  its exact version and checksum are recorded in the dependency inventory and DOOMSDAY package manifest.
- Requirements and limitations from upstream documentation and tests: multithreading needs
  COOP/COEP headers (`crossOriginIsolated`); one WASM instance has at most 4 GiB memory;
  WebGPU is optional and uneven across browsers; inference runs in a worker; local serving
  avoids `file://` worker restrictions. `browser/serve.py` binds only to 127.0.0.1 and
  sends COOP/COEP.
- Tested result: headless Chrome on this machine, cross-origin isolated, loaded the
  105 MB SmolLM2 fixture from a local server and generated 8 streaming chunks on CPU WASM
  in about 1.2 s after load. WebGPU was exposed by the browser but not used (CPU path).

### WASI

- Upstream llama.cpp now documents a WASI build (see `third_party/llama.cpp/docs/build.md`,
  section "WASI"), requiring wasi-sdk 34+ and building only the libraries (`llama-common`
  is not supported for WASI), with `-msimd128 -D_WASI_EMULATED_SIGNAL -fwasm-exceptions`
  and linking a program by hand. This changes the earlier assumption that WASI was
  impossible.
- A real build attempt with wasi-sdk 35.0 and Wasmtime 48.0.11 was performed in this
  project. Results, commands, performance and restrictions are recorded in
  `docs/wasi-feasibility.md`. It remains an experimental backend; native inference is not
  sacrificed for it.

### Existing offline AI applications

llama.cpp itself and wllama cover inference. The gap this project fills is preservation
and recovery: self-contained model discovery, integrity verification, portable
configuration/conversations, an independent CLI fallback, network isolation, and a
verifiable offline package. No existing tool was found that combines these with a
recovery-oriented package while staying dependency-light.

### Licenses

| Component | License | Note |
|---|---|---|
| llama.cpp / ggml | MIT | Source snapshot preserved |
| wllama | MIT | JS/WASM and source package preserved |
| Qt 6 | LGPL-3.0 (dynamic linking) | GUI only; system-provided libraries are bundled where possible; source not bundled due to size |
| Project code | MIT | Own code |

## Unresolved technical risks

1. **Binary portability of native builds.** `GGML_NATIVE=ON` uses `-march=native` SIMD.
   The release DOOMSDAY package must use a generic build (`GGML_NATIVE=OFF`) or the binary may crash on
   older CPUs. Mitigation: the DOOMSDAY package build script builds a generic CPU binary; native tuned
   builds can be made on the target machine from preserved source.
2. **Old operating systems and glibc.** Prebuilt Linux binaries link against the build
   machine's glibc (Ubuntu 24.04 era). Older distributions (and Windows) need a rebuild
   from the preserved source. Windows support is designed for (portable core, no POSIX
   calls in UI logic) but was **not built or tested** here.
3. **Qt dependency for the GUI.** The GUI needs Qt 6 and desktop platform plugins. Bundling
   works only for compatible CPU/glibc; the CLI does not depend on Qt.
4. **Model architecture coverage.** A model's architecture must be in the pinned
   llama.cpp list. The Qwen2.5-Omni file uses `qwen2vl` (multimodal) and was not verified
   for text-only inference; vision/audio projection files are not managed.
5. **Memory estimates are estimates.** KV cache estimation assumes f16 K/V and scalar
   `head_count_kv`. Actual memory may be higher; the loader checks estimates before load
   but cannot guarantee fits.
6. **WASI backend.** Experimental; no GUI, no common library, needs Wasmtime with
   exceptions enabled and preopened directories; performance below native.
7. **Browser limits.** Browser memory caps, lack of WebGPU on some browsers, user-gesture
   requirements for persistent file handles, and dependence on browser vendors' WASM
   support over decades.
8. **Compromised host.** Application-level seccomp blocking of IP socket creation does not
   protect against a compromised OS, kernel, display server or inherited file descriptors.
9. **Reproducible builds** were not independently verified (no second machine or
   bit-for-bit rebuild test). Only deterministic pinned sources are claimed.
10. **File-system access for old tools.** If model paths live on drives that are missing at
    startup, scanning must tolerate it (implemented and tested with a missing path).

## Conclusion

The project is feasible as designed with one architecture change (Qt Widgets instead of
QML due to missing QML development files) and one scope clarification (WASI remains
experimental and depends on upstream support). PDF/EPUB extraction and local RAG are
implemented in the `kb` subsystem. Native CPU inference, browser WASM inference, local
persistence, integrity verification and offline recovery packaging are all achievable
with the pinned components and were demonstrated on this machine.
