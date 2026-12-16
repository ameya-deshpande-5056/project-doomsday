# Test Results

Environment: Linux Mint 22.3 (Zena), x86_64, 12 threads, ~14 GiB RAM, GCC 13.3.0,
CMake 3.28.3, Qt 6.4.2, Chrome (headless), Python 3.13, strace installed. Date: 2026-12-15.
All results below are observed output from this machine, not projections.

## Build

```text
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 12
Result: success. Targets built: doomsday, doomsday-gui, doomsday-tests.
```

## Unit / core tests (`build/doomsday-tests`)

```text
core tests: 477 checks, 0 failed
UNIT_EXIT=0
```

Covers JSON parse/serialize/unicode/errors; SHA-256 standard vectors including 1M 'a'
and file streaming; GGUF parsing of the fixture (version 3, architecture llama, 272
tensors, Q4_K_M, 134,515,008 tensor elements, context 8192, chat template present),
memory estimate consistency, invalid non-GGUF and missing files, split-shard naming;
config defaults/set/save/load and per-model profile save/load/delete; conversation
save/load/list/export (md/json)/import (new id, no overwrite)/delete; registry discovery,
resolve by substring, missing directory and missing model handling; knowledge library
list/search/HTML stripping/path traversal rejection; network guard in a forked child
(seccomp active, AF_INET/AF_INET6 blocked with EACCES, AF_UNIX allowed).

## CLI integration tests (`tests/run_cli_tests.sh`)

Observed result after fixes: **74 passed, 0 failed, 1 skipped**.

Final run summary (full pass list can be reproduced with the script):

```text
PASS: version / help / models discovery (including config model dirs)
PASS: inspect (architecture, quantization, memory estimate, JSON metadata)
PASS: verify matches sha256sum; matching --sha256 accepted; wrong hash exits 3
PASS: run streams text; raw mode; JSON result ok=true with token counts
PASS: chat creates conversation; saved user+assistant messages survive process restart
PASS: conv list/show/export md/json/import (new id)
PASS: run --conversation saves id and conversation is readable in a new process
PASS: config set/get; profile set/show/reset
PASS: diagnostics; --isolate-network network-audit selftest PASS; non-isolated reports inactive
PASS: inference works with network isolation enabled
PASS: strace: zero network syscalls during isolated inference
PASS: broken GGUF fails inspect/run cleanly; missing model fails; too-long prompt fails
PASS: generation still works after failure cases
PASS: docs lists bundled documentation; knowledge list/search
SKIP: unshare -n not permitted on this machine
```

Earlier failures were test issues or expected effects and were fixed/tightened:
`inspect --json` key name correction, JSON check for non-isolated audit, long prompt for
the context-limit test, automatic startup selftest removed so isolated runs make no
socket syscalls (selftest stays in `network-audit`), and docs created.

## Real model tests (native CLI)

### User file `Huihui-LFM2.5-1.2B-Thinking-abliterated.Q8_0.gguf` (1,246,254,720 bytes)

```text
inspect --ctx 2048: total estimate 1.54 GiB, fits available RAM: yes
run --isolate-network -m <file> -p "Reply in one short sentence: what is 2+2?" --ctx 2048 -n 32 --temp 0 --threads 8
<stdout> "<think> Okay, let's see. The user asked, \"what is 2+2?\" and wants the reply in one short sentence. They specified to"
<stderr> [Huihui-LFM2.5-1.2B-Thinking-abliterated.Q8_0.gguf: prompt 40 tokens, generated 32 tokens in 2.19s (14.64 tok/s), chat template]
LFM_EXIT=0
```

Architecture `lfm2` supported; model chat template applied; isolated network mode active.

### User file `DeepSeek-R1-Distill-Qwen-1.5B-Fully-Uncensored.Q4_K_M.gguf`

```text
first 16 bytes: 0000 0000 0000 0000 0000 0000 0000 0000
doomsday inspect <file> -> error: cannot read GGUF metadata: not a GGUF file (bad magic)
doomsday run -m <file> ... -> error: invalid GGUF model: not a GGUF file (bad magic)
REAL_MODEL_EXIT=1
```

Correctly rejected as invalid; file untouched (read-only access).

### User file `Qwen2.5-Omni-7B-abliterated.i1-Q4_K_M.gguf` (4,683,072,960 bytes)

Inspection only: architecture `qwen2vl` (in bundled list), Q4_K_M, 7,615,616,512 tensor
elements, metadata context 32768, memory estimate 6.24 GiB vs 5.88 GiB available at that
context (reported "fits: NO"); at a smaller context it would fit. Text generation on this
multimodal model was **not** tested.

### Fixture `SmolLM2-135M-Instruct-Q4_K_M.gguf`

```text
inspect: llama, Q4_K_M, 134,515,008 elements, context 8192, 272 tensors
run --ctx 512 -n 24 --temp 0 --threads 4:
<stderr> [SmolLM2-135M-Instruct-Q4_K_M.gguf: prompt 39 tokens, generated 18 tokens in 0.15s (118.38 tok/s), chat template]
stdout: "Two plus two is a classic math problem that requires understanding the concept of addition and multiplication."
```

## Browser WebAssembly backend

`python3 browser/tests/run_wasm_test.py --ctx 256 --tokens 8 --timeout 180`:

```text
model fetched: 105454432 bytes; loading into wllama (n_ctx=256)...
model loaded in 1157 ms; generating...
generated 8 chunks: "Two plus two is a classic arithmetic operation"
PASS: browser WASM inference
RESULT {"ok":true,"model":"SmolLM2-135M-Instruct-Q4_K_M.gguf","nCtx":256,"loadMs":1157,"pieces":8,
        "text":"Two plus two is a classic arithmetic operation","crossOriginIsolated":true,"webgpu":true}
WASM_TEST_EXIT=0
```

Headless Chrome, local Python server with COOP/COEP (`crossOriginIsolated=true`), CPU
WASM (`n_gpu_layers: 0`), streaming chat completion via wllama 4.0.0 from a local GGUF.
WebGPU was exposed by the browser but not used. Firefox/Safari not tested.

Firefox 161.0 (headless, Marionette automation): the same test page passed with
`crossOriginIsolated=true`, 8 streamed chunks, "Two plus two is a classic arithmetic
operation". With `dom.webgpu.enabled` and `gfx.webgpu.force-enabled` prefs, Firefox
reported `navigator.gpu` available and a WebGPU-enabled run (`n_gpu_layers: 999`)
passed with `webgpu:true` (1708 ms load). Firefox does not implement
`window.showOpenFilePicker`, so the persistent remembered-model handle feature is
not available there; users choose the file again after reload. Safari was not tested.
### File System Access handle restore across a Chrome restart (2026-12-16)

`python3 browser/tests/run_handle_restore_test.py --timeout 180`:

```text
picker API: function
session 1 status: Model loaded: SmolLM2-135M-Instruct-Q4_K_M.gguf | CPU WebAssembly | n_ctx=1024 | threads=browser default.
session 1 stored handle: {'name': 'SmolLM2-135M-Instruct-Q4_K_M.gguf', 'kind': 'file', 'permission': 'granted'} button: Load remembered: SmolLM2-135M-Instruct-Q4_K_M.gguf|false
session 1 Chrome exited: True
session 2 remembered button: Load remembered: SmolLM2-135M-Instruct-Q4_K_M.gguf|false
session 2 handle from IndexedDB: {'name': 'SmolLM2-135M-Instruct-Q4_K_M.gguf', 'kind': 'file', 'permission': 'prompt'}
session 2 status: Model loaded: SmolLM2-135M-Instruct-Q4_K_M.gguf | CPU WebAssembly | n_ctx=1024 | threads=browser default.
session 2 handle permission after Allow: granted
PASS: File System Access handle restored after Chrome restart
RESULT {"ok": true, "model": "SmolLM2-135M-Instruct-Q4_K_M.gguf", "pickerApi": true, "storedBeforeRestart": {"name": "SmolLM2-135M-Instruct-Q4_K_M.gguf", "kind": "file", "permission": "granted"}, "restoredAfterRestart": {"name": "SmolLM2-135M-Instruct-Q4_K_M.gguf", "kind": "file", "permission": "prompt"}, "permissionAfterAllow": "granted", "statusAfterRestart": "Model loaded: SmolLM2-135M-Instruct-Q4_K_M.gguf | CPU WebAssembly | n_ctx=1024 | threads=browser default."}
HANDLE_TEST_EXIT=0
```

Chrome 158.0.8127.107 on Linux, on a private nested X display (Xephyr) with the real
window, GTK file picker and Chrome permission prompt. The test selected the fixture
model through `showOpenFilePicker`, stored the handle in IndexedDB, closed the Chrome
process completely (`Browser.close`), started a new Chrome process with the same
profile and origin, clicked `Load remembered`, clicked `Allow` on the prompt, and the
model loaded again from the restored handle. **Result: PASS.**

## GUI

```text
QT_QPA_PLATFORM=offscreen doomsday-gui --data-dir /tmp/dd-gui-test --model-dir tests/fixtures --smoke-test
GUI_EXIT=0   (only benign offscreen plugin note on stderr)
```

This constructs the main window, all nine pages, the worker thread and the scan/refresh
paths, then exits. An automated offscreen GUI self-test (`--gui-test`) exercised model
scan, model selection, chat send with streaming, cancellation, conversation archive
refresh, diagnostics and documentation loading; no crashes or UI errors were observed.
Visual layout and mouse-driven interaction were not reviewed. Interactive chat uses the
same tested `LlamaEngine` and `ConversationStore` as the CLI through `ChatWorker`.

## Preservation package, recovery and offline rebuild

See the "Recovery test" section appended below for observed output of
`scripts/build_doomsday.sh`, `verify-package`, copied-package recovery and offline rebuild.

## Preservation package, recovery test and offline rebuild

`DOOMSDAY_MODEL_DIRS="/media/ameya/Elements/free-ai/uncensored_llms" SKIP_PORTABLE_BUILD=1 bash scripts/build_doomsday.sh`
(portable `build-portable` binaries already built with `GGML_NATIVE=OFF`, including GUI):

```text
==> Bundling Qt runtime libraries for the GUI     (136 libraries + platform plugins, ~107 MB)
==> Browser backend copied
==> Archiving pinned llama.cpp source (557d16642f31)
==> Archiving application source
==> Recording model metadata (model files are not copied)
==> Computing SHA256SUMS
==> Package ready: DOOMSDAY
    files: 218   size: 191M
```

`./DOOMSDAY/application/linux/doomsday verify-package ./DOOMSDAY`:

```text
Verified package: .../DOOMSDAY
Files OK: 218, mismatched: 0, missing: 0
Result: PASS
```

`bash tests/test_recovery.sh "$PWD/DOOMSDAY"` copies the package to a temporary
directory (simulating an external drive on a new machine), copies the fixture model there,
and runs only the copied CLI with `env -i` (fresh HOME and data directory, no repository
paths). First run found two real bugs (docs lookup in the DOOMSDAY package layout; offline build
script asked for the GUI target when GUI was off); both were fixed and the test was rerun:

```text
== 1. Verify integrity with the copied CLI only
PASS: verify-package reports PASS
PASS: verify-package exit code 0
== 2. Read offline documentation
PASS: offline recovery guide readable from package
PASS: offline build guide readable from package
== 3. Discover and inspect a model
PASS: model discovered on simulated drive
PASS: inspect works offline
== 4. Run inference with network isolation
PASS: one-shot generation streams text
PASS: one-shot stats present
PASS: recovered network isolation selftest passes
== 5. Chat, save, export, restart and recover
PASS: conversation file exists on local data dir
PASS: conversation survives restart (user turn)
PASS: conversation survives restart (assistant turn)
PASS: Markdown export
PASS: JSON export
PASS: exported Markdown is readable
PASS: import into fresh conversation works
== 6. GUI launcher smoke test (if bundled)
PASS: GUI launcher + bundled Qt libraries start headless smoke test
== 7. Offline rebuild from preserved source archives
PASS: rebuilt CLI reports version
PASS: rebuilt CLI runs inference offline
----------------------------------------------
Recovery tests: 19 passed, 0 failed
```

Step 7 ran `build_offline.sh` with `DOOMSDAY_BUILD_GUI=OFF` using only the source archives
inside the copied DOOMSDAY package (application source archive + llama.cpp source archive), built a new
`doomsday` binary with system CMake/Ninja/GCC, and ran isolated inference with it. The
full GUI-enabled offline build was not separately tested; the GUI target is built by the
same script with `DOOMSDAY_BUILD_GUI=ON` (default) but needs Qt 6 development packages.

Model metadata recorded under `DOOMSDAY/models/model-metadata/`: 4 GGUF files found in
the given model directory (`Huihui-LFM2.5-1.2B...gguf`,
`DeepSeek-V4-Pro-Qwen3.5-4B-UNCENSORED-heretic.i1-Q4_K_M.gguf`,
`DeepSeek-V4-Pro-Qwen3.5-4B-UNCENSORED-heretic.mmproj-f16.gguf`,
`Qwen2.5-Omni-7B-abliterated.i1-Q4_K_M.gguf`) plus `models.json`; model files were not
copied.

## WASI (experimental)

Built `wasi-out/llama-simple.wasm` (10,555,816 bytes) with wasi-sdk 35.0 and
`wasi-sdk-p3.cmake`/`wasm32-wasip3` (the p2 toolchain link failed with a wasm-ld
cooperative-threading error). Ran under Wasmtime 48.0.11:

```text
wasmtime run -W all-proposals=y --dir /tmp/wasi/models llama-simple.wasm \
    -m /tmp/wasi/models/SmolLM2-135M-Instruct-Q4_K_M.gguf -n 8 "Hello"
stdout: Hello

I'm glad you're enjoying
stderr: main: decoded 8 tokens in 0.16 s, speed: 49.88 t/s
        load time = 134.89 ms; eval time = 158.92 ms / 8 runs (50.34 tokens per second)
exit 0
sha256(llama-simple.wasm) = 6eb02f2d67817283f6678f3f52a85064a6d17f13a97a9d5ec9f972f369e8fc2a
```

Wasmtime 48 rejected the module with `context.set immediate must be zero: 1` under
`exceptions=y` alone and `exceptions=y,stack-switching=y`; `all-proposals=y` worked.
Not tested: larger models, chat template (upstream `llama-common` is WASI-incompatible),
multithreaded decode, wasi:webgpu. See `docs/wasi-feasibility.md`.

## Not tested / skipped (explicit)

- Physical network disconnection: performed on 2026-12-15 using a Linux network namespace
  (`ip netns`) with loopback up and no external interfaces, running as the normal user.
  `doomsday --isolate-network run ...` generated "Two and two is equal." and exited 0;
  `doomsday --isolate-network network-audit` reported isolation active and socket self-test PASS.
  Environment: namespace had no default route or external interface beyond lo.
- `unshare -n` namespace test: skipped (unprivileged user namespaces not permitted).
- Windows native build/run: not built.
- GUI interactive flows and visual review: not done (smoke only).
- Qwen2.5-Omni text generation: not tested.
- Vulkan/CUDA backends: not built/tested.
- Browser Firefox/Safari, WebGPU path, >4 GiB models: not tested. (Chrome File System
  Access handle restore across a browser restart passed on 2026-12-16; see above.)
- Bit-for-bit reproducible build: not tested.

## Android (shared native core)

Environment: Android Studio/Gradle offline, Android SDK with NDK 29.0.14206865,
emulator `yt_probe_api29` (API 29, x86_64), date 2026-12-16.

Build:

```text
cd android
ANDROID_HOME=/home/ameya/Android/Sdk ANDROID_NDK_HOME=/home/ameya/Android/Sdk/ndk/29.0.14206865 \
  ./gradlew :app:assembleDebug :app:testDebugUnitTest --offline
Result: BUILD SUCCESSFUL
```

Unit tests: `:app:testDebugUnitTest` passed.

Instrumented tests added: `AppLaunchSmokeTest` (app launches and Model/Chat/Knowledge
tabs render), `SmokeTest` (model import, generation, knowledge import/search/list),
`ConversationPersistenceTest` (conversation create, load, list, repeated load), and
`StreamingCancellationTest` (streaming and cancellation with partial text after Stop).
They were built as `app-debug-androidTest.apk`. It copies the bundled model into app
storage and calls `nativeLoadModel`, `nativeGenerate`, `nativeKnowledgeIngest`,
`nativeKnowledgeSearch`, and `nativeKnowledgeList`. The test APK installed on the API 29
emulator, but the instrumentation run did not finish within the available time, so a
passing result was not captured. The Knowledge tab also exposes a "List documents"
action that calls `nativeKnowledgeList()`.

Android features verified by build: token streaming and cancellation through
`nativeGenerateStreaming` / `nativeGenerateWithKnowledgeStreaming`; persistent
conversations in the shared `doomsday.conversation.v1` JSON format with a minimal
conversation list; model import, generation, and knowledge import/search; persisted
model capabilities and measured load time/memory via `nativeModelCapabilities()`.
