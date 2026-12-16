# Browser WebAssembly Backend

## What was evaluated and chosen

The browser backend compiles **no new code** and does not reimplement llama.cpp bindings.
It evaluates and vendors **wllama 4.0.0** (`@wllama/wllama`, MIT), an existing
llama.cpp-to-WebAssembly project, because it already provides:

- llama.cpp CPU inference in the browser with WebAssembly SIMD / relaxed SIMD.
- Optional WebGPU backend with mixed CPU + WebGPU placement.
- A Web Worker design (UI stays responsive) and automatic single/multi-thread selection.
- A 4 GiB-per-instance memory model with automatic model sharding across worker instances
  when multithreading is available.
- GGUF loading from local `Blob`/`File` objects (`loadModel([file])`), no network needed.
- OPFS caching for models downloaded by URL (not used for local files in this app).

Vendored files (exact, offline):

```text
browser/vendor/wllama/index.js           ESM bundle (196,172 bytes)
browser/vendor/wllama/wasm/wllama.wasm   WASM binary (10,838,652 bytes)
browser/vendor/wllama/LICENCE            MIT
third_party/wllama/4.0.0/                full npm package source + package.json
```

Nothing is loaded from a CDN. `browser/index.html` has a strict CSP with `default-src
'self'`, `connect-src 'self'`, `worker-src 'self' blob:` and `script-src 'self'
'wasm-unsafe-eval'`. No external URL appears in the page, styles, JavaScript or WASM.

## Files

| File | Purpose |
|---|---|
| `index.html`, `style.css`, `app.js` | Offline browser UI: choose a local GGUF model, load it, chat, export Markdown |
| `vendor/wllama/` | Pinned wllama JS + WASM + license |
| `serve.py` | Local-only static server on 127.0.0.1 with COOP/COEP headers; optional `--model-dir` for tests |
| `tests/wasm-test.html`, `tests/wasm-test.js` | Automated inference test page |
| `tests/run_wasm_test.py` | Headless Chrome test driver over the DevTools protocol |
| `tests/run_handle_restore_test.py` | Chrome restart test for File System Access handle restore |

## How to run offline

```bash
cd DOOMSDAY/application/browser      # or ./browser in the repository
python3 serve.py --port 8765
# open http://127.0.0.1:8765/
```

Then click **Choose GGUF model file...**. In Chrome/Edge this uses the File System Access
API; the selected `FileSystemFileHandle` is stored in IndexedDB so the same file can be
offered as "Load remembered" after a reload (the browser asks for read permission again,
as required by the browser security model). Firefox/Safari do not implement
`showOpenFilePicker`; the page falls back to `<input type="file">` and the file must be
chosen again after a reload. Model files are never copied, uploaded or modified.

The server binds only to `127.0.0.1` and sends
`Cross-Origin-Opener-Policy: same-origin`, `Cross-Origin-Embedder-Policy: require-corp`
and `Cross-Origin-Resource-Policy: cross-origin`. With these headers
`crossOriginIsolated=true`, SharedArrayBuffer exists and wllama can use multithreading.
Without them (for example another static server, or `file://`), wllama falls back to
single-threaded operation and models whose CPU part exceeds 4 GiB will not fit. `file://`
is not supported by module workers in current browsers; use HTTP.

## Feature detection and diagnostics in the page

The page shows: WebAssembly available, Web Workers, cross-origin isolation,
SharedArrayBuffer, WebGPU availability, persistent file handle API availability, reported
CPU threads and approximate device memory. It disables inference with an explanation if
WebAssembly or Workers are missing. Errors are classified: out-of-memory messages give
specific advice (smaller model/quantization, lower n_ctx, close tabs, use native app);
worker/header errors point to `serve.py`.

## Model loading parameters used by the page

- `n_ctx` from the input (128–8192, default 1024).
- `n_parallel: 1`, `n_batch: 256`.
- `n_threads`: omitted when 0 ("browser default"), otherwise the chosen value.
- `n_gpu_layers: 0` for CPU-only unless "Use WebGPU when available" is checked and
  `navigator.gpu` exists (then all layers are offered to WebGPU).
- `wllama.loadModel([file], params)` with a `File`/`Blob`; no URL fetch.
- Chat uses `createChatCompletion({messages, max_tokens, temperature, top_k, top_p,
  stream: true})` and streams deltas to the page.

## Browser-specific restrictions (documented, not assumed away)

- **Memory:** 32-bit WASM linear memory is limited to 4 GiB per instance. Browser tab
  memory, `ArrayBuffer` limits and the OS also apply. Large models may fail even if
  wllama supports sharding; worker-based sharding requires cross-origin isolation
  (COOP/COEP) and a browser with the needed features.
- **Threads:** require `SharedArrayBuffer` and `crossOriginIsolated`. Without COOP/COEP
  headers, single-thread fallback is used.
- **WebGPU:** not universal. Firefox WebGPU is limited/experimental; the page treats
  WebGPU as optional and defaults to CPU WASM for predictable behavior. Browser WASM CPU
  inference is much slower than native CPU inference.
- **Persistent storage:** remembering file handles needs the File System Access API
  (Chromium). OPFS is used by wllama for URL-downloaded model caches, not by this page
  for local files; the page relies on the original file remaining on disk. A model copied
  into OPFS is not implemented.
- **Old browsers:** no WebAssembly SIMD, Workers or module scripts means browser inference
  is unavailable; the page says so and points to the native app.
- **Path/selection:** browsers hide real file paths from pages; local model files are
  selected by the user each session (or via the remembered handle).
- **Serving:** `file://` is unreliable; a local static server is required. The page is not
  designed to be exposed on a network.

## Test evidence (this machine, 2026-12-15)

`python3 browser/tests/run_wasm_test.py --ctx 256 --tokens 8` starts `serve.py`, launches
headless Chrome, fetches the 105 MB SmolLM2 Llama-architecture GGUF from the local
server, loads it in wllama with `n_gpu_layers: 0` (CPU WASM), and streams a chat
completion. Observed result:

```text
model fetched: 105454432 bytes; loading into wllama (n_ctx=256)...
model loaded in 1157 ms; generating...
generated 8 chunks: "Two plus two is a classic arithmetic operation"
RESULT {"ok":true,"model":"SmolLM2-135M-Instruct-Q4_K_M.gguf","nCtx":256,"loadMs":1157,"pieces":8,
        "text":"Two plus two is a classic arithmetic operation","crossOriginIsolated":true,"webgpu":true}
```

File System Access handle restore across a full Chrome restart was tested on 2026-12-16
with Chrome 158.0.8127.107 on Linux, on a private nested X display with the real window,
GTK file picker and permission prompt:

```text
python3 browser/tests/run_handle_restore_test.py --timeout 180
session 1 status: Model loaded: SmolLM2-135M-Instruct-Q4_K_M.gguf | CPU WebAssembly | n_ctx=1024 | threads=browser default.
session 2 remembered button: Load remembered: SmolLM2-135M-Instruct-Q4_K_M.gguf|false
session 2 handle from IndexedDB: {'name': 'SmolLM2-135M-Instruct-Q4_K_M.gguf', 'kind': 'file', 'permission': 'prompt'}
session 2 status: Model loaded: SmolLM2-135M-Instruct-Q4_K_M.gguf | CPU WebAssembly | n_ctx=1024 | threads=browser default.
session 2 handle permission after Allow: granted
PASS: File System Access handle restored after Chrome restart
HANDLE_TEST_EXIT=0
```

The test picks the fixture model through `showOpenFilePicker`, closes Chrome completely,
starts a new Chrome process with the same profile, clicks `Load remembered`, clicks
`Allow` on the permission prompt, and checks the loaded model. Requires `Xephyr`,
`xdotool`, optionally `metacity`, and Python `websockets`. **Result: PASS.**

Not tested here: Firefox interactive loading, Safari, mobile browsers, models larger than
4 GiB, WebGPU execution path, OPFS caching, File System Access handle restore in browsers
other than Chrome 158. A 1.2B model in the browser was not timed. These remain open items
in `PROJECT_STATUS.md`.
