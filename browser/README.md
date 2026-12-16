# PROJECT DOOMSDAY - browser backend

Offline browser inference using locally bundled wllama 4.0.0 and a local WASM build of
llama.cpp. No CDN, no cloud, no telemetry.

## Run

```bash
python3 serve.py --port 8765
# open http://127.0.0.1:8765/
```

Then choose a local `.gguf` file. The file stays on your computer and is read directly by
the browser. The local server binds only to 127.0.0.1 and sends COOP/COEP headers so
multithreading works. If you cannot use `serve.py`, use any local static server with those
headers (single-thread fallback applies without them). `file://` is not supported reliably.

## Files

- `index.html`, `style.css`, `app.js` - interface (choose model, load, chat, export Markdown)
- `vendor/wllama/index.js`, `vendor/wllama/wasm/wllama.wasm`, `vendor/wllama/LICENCE` - pinned wllama 4.0.0 (MIT)
- `serve.py` - local-only static server (Python 3 stdlib)
- `tests/` - automated WASM inference test (headless Chrome + DevTools protocol)

## Test

```bash
python3 tests/run_wasm_test.py --ctx 256 --tokens 8
```

Needs `google-chrome`/`chromium` and Python `websockets`. It serves `tests/fixtures/`
(the SmolLM2-135M GGUF) read-only at `/models/` for the test page only.

```bash
python3 tests/run_handle_restore_test.py --timeout 180
```

Tests Chrome File System Access handle restore across a full browser restart with the
real picker on a private X display. Needs `google-chrome`/`chromium`, `Xephyr`,
`xdotool`, optionally `metacity`, and Python `websockets`.

## Limits

- One WASM instance has at most 4 GiB memory. Large models need multithreading
  (cross-origin isolation) for worker sharding and still depend on browser/OS memory.
- WebGPU is optional and not available in every browser; CPU WASM is the default here.
- Browser inference is slower than native inference.
- Remembering the selected file across reloads needs the File System Access API
  (Chrome/Edge). Other browsers fall back to choosing the file again.
- See `../docs/browser.md` (or `BROWSER.md` in the package documentation) for details.

This backend is independent of the native CLI and GUI. A browser failure does not affect
native inference, and the browser backend is not the only way to run a model.
