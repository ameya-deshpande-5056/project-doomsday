# WASI Backend Feasibility Report (Backend C)

Status: **experimental; built and run successfully on this machine with the SmolLM2-135M
fixture (upstream `llama-simple` example only).** The WASI backend is never used for
primary inference and is not included in the default build.

## Question

Can llama.cpp run as a WASI WebAssembly module under a standalone runtime such as
Wasmtime, on machines without Emscripten or a browser?

## Evidence from the pinned llama.cpp source

The pinned upstream snapshot (`557d16642f31c0de2a1781b6b5a2d9ab403e83c3`) documents a
WASI target in `third_party/llama.cpp/docs/build.md` ("WASI") and has a CI workflow
`.github/workflows/build-wasi.yml`:

- Requirement: **wasi-sdk 34 or newer**, `WASI_SDK_PATH` set.
- Only the **libraries** build (`llama-common` does **not** support WASI yet), so a small
  program (for example `examples/simple/simple.cpp`) is compiled and linked by hand
  against `build-wasi/src/libllama.a` and `build-wasi/ggml/src/libggml*.a`.
- CMake options used upstream on the pinned commit/CI: toolchain
  `$WASI_SDK_PATH/share/cmake/wasi-sdk-p3.cmake` for the WebGPU job, flags
  `-msimd128 -D_WASI_EMULATED_SIGNAL -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false`,
  `-DCMAKE_HAVE_LIBC_PTHREAD=1 -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF
  -DLLAMA_BUILD_COMMON=OFF`.
- Link command: `$WASI_SDK_PATH/bin/clang++ --target=wasm32-wasip3 -O3 ... -lunwind -ldl
  -Wl,-z,stack-size=8388608 -o llama-simple.wasm`.
- Run command upstream: `wasmtime run -W exceptions=y --dir models llama-simple.wasm
  -m models/model.gguf "Hello"`.
- Optional `wasi:webgpu` requires additional Dawn headers and the `wasi-webgpu-headers`
  project; not attempted here.
- The WASI target uses WASI threads (pthread support in wasi-libc via wasi-threads);
  WebAssembly engines such as Wasmtime support it, though the wasi-threads proposal is
  legacy and separate from the component model. Wasmtime's exception-handling flag is
  required because the build uses `-fwasm-exceptions`.
- Files are reachable only through Wasmtime's preopened directories (`--dir`). There is
  no general filesystem, process, or networking access unless the runtime grants it.

External references:

- llama.cpp WASI discussion: https://github.com/ggml-org/llama.cpp/discussions/25485
- llama.cpp WASI CI: https://github.com/ggml-org/llama.cpp/blob/master/.github/workflows/build-wasi.yml
- wasi-sdk: https://github.com/WebAssembly/wasi-sdk
- wasi-threads background: https://bytecodealliance.org/articles/wasi-threads
- Wasmtime RFC removing legacy wasi-threads:
  https://github.com/bytecodealliance/rfcs/blob/main/accepted/wasmtime-remove-wasi-threads.md

## What was done in this project

- `scripts/build_wasi.sh` implements the documented build:
  configures `third_party/llama.cpp/build-wasi` with wasi-sdk's p2 toolchain file and the
  upstream flags, builds `llama`, links `examples/simple/simple.cpp` into
  `wasi-out/llama-simple.wasm` (program name in the script; also copied to the DOOMSDAY package if
  built).
- The program takes `-m <model-within-preopened-dir> [-n tokens] [prompt]`, decodes with
  llama.cpp, prints generated text and performance data to stderr, and needs a Wasmtime
  runtime with exceptions enabled.

## Test result on the development machine (Linux Mint 22.3, x86_64)

Tools: wasi-sdk 35.0 (`wasi-sdk-35.0-x86_64-linux`), Wasmtime 48.0.11
(`wasmtime-v48.0.11-x86_64-linux`), both downloaded to `/tmp/wasi` for this session (not
part of the package). Model: the 135M test fixture, copied into a preopened directory.

1. **Library build:** `scripts/build_wasi.sh` configured with `wasi-sdk-p3.cmake` resolved
   from `wasi-sdk-35.0-x86_64-linux/share/cmake/`. `libllama.a`, `libggml.a`,
   `libggml-base.a`, `libggml-cpu.a` built for WASI (77 targets, one benign 64-to-32
   constant-conversion warning in `llama-quant.cpp`).
2. **Link attempt with `wasi-sdk-p2.cmake` / `--target=wasm32-wasip2` failed:** wasm-ld
   reported `object file uses globals for thread context, but --cooperative-threading was
   specified` for llama objects. Switching to the upstream CI's p3 toolchain
   (`wasi-sdk-p3.cmake`, `--target=wasm32-wasip3`) succeeded.
3. **Module:** `llama-simple.wasm`, 10,555,816 bytes,
   sha256 `6eb02f2d67817283f6678f3f52a85064a6d17f13a97a9d5ec9f972f369e8fc2a`, copied to
   `DOOMSDAY/wasi/llama-simple.wasm`.
4. **Runtime flag finding:** Wasmtime 48.0.11 rejected the module with
   `context.set immediate must be zero: 1` when run with `-W exceptions=y` or with
   `-W exceptions=y,stack-switching=y` (also with `gc=y` / `function-references=y` added).
   It parsed and ran with `-W all-proposals=y`, which is therefore the documented flag
   here. This is a wasi-sdk-35/toolchain difference from the upstream CI's wasi-sdk 34;
   it was not investigated further.
5. **Run:** `wasmtime run -W all-proposals=y --dir /tmp/wasi/models
   /tmp/wasi/wasi-out/llama-simple.wasm -m
   /tmp/wasi/models/SmolLM2-135M-Instruct-Q4_K_M.gguf -n 8 "Hello"` exited 0:

   ```text
   stdout: "Hello\n\nI'm glad you're enjoying"
   stderr tail:
   main: decoded 8 tokens in 0.16 s, speed: 49.88 t/s
   llama_perf_context_print: load time = 134.89 ms
   llama_perf_context_print: prompt eval time = 0.00 ms / 1 tokens
   llama_perf_context_print: eval time = 158.92 ms / 8 runs (19.86 ms per token, 50.34 tokens per second)
   ```

   The prompt in `simple.cpp` is raw text: no chat template. The model was read through
   the preopened `--dir` path. No model file was modified.

Not tested: larger models, real multi-threaded decode, chat templates, wasi:webgpu (needs
Dawn headers, not attempted), other Wasmtime versions, wasi-sdk 34. A failed build or
runtime does not affect the native or browser backends.

## Expected limitations (regardless of test outcome)

- **Performance:** WASI SIMD is available (`-msimd128`), but standalone Wasmtime
  execution is generally slower than native CPU inference, and single-threaded decode is
  much slower than multi-thread native execution. Not suitable as the primary engine.
- **Feature gap:** `llama-common` (chat templates, argument parsing, sampling helpers) is
  not built for WASI. Chat templates must be applied by the embedding program; the
  upstream `simple.cpp` uses raw prompts only.
- **Filesystem:** only preopened directories are visible; model paths are relative to
  the preopen mapping. The native registry (scanning several drives, SHA-256, external
  USB) is not available inside WASI; it remains on the host.
- **Memory:** 32-bit WASM linear memory limits addressable memory (typically ≤ 4 GiB);
  large models are not practical in a single instance.
- **Threads:** availability depends on the runtime and toolchain; the upstream CI recipe
  sets `CMAKE_HAVE_LIBC_PTHREAD=1` but thread execution requires wasi-threads support in
  the runtime. Do not assume multi-core scaling.
- **GPU:** not supported without wasi:webgpu additions (not attempted).
- **Exceptions:** the module requires Wasmtime `-W exceptions=y` (or equivalent); older
  runtimes will reject it.
- **Runtime availability:** Wasmtime itself is an external dependency that must be
  preserved separately if this backend is used for recovery.

## Recommendation

Keep the WASI backend experimental. For recovery, use the native CLI first (best
compatibility and speed), then the browser backend on machines where native binaries do
not run. Preserve the WASI build script and, if built and tested, the resulting module
together with the pinned Wasmtime binary, because both are needed to run it. Do not
make WASI the only path to inference.

## Appended test log

(To be filled with observed command output.)
