# Dependency Inventory and Software Bill of Materials

This file lists every component needed to build and run PROJECT DOOMSDAY, why it is
needed, where it came from, its license and its preservation status. A machine-readable
summary is in `SBOM.json`. License texts are in `LICENSES/`.

## Runtime dependencies

| Component | Version | Source | License | Why needed | Preserved? |
|---|---|---|---|---|---|
| PROJECT DOOMSDAY core/CLI/GUI | 1.0.0 | this repository | MIT | Application logic | Yes: source + binaries |
| llama.cpp / ggml | commit `557d16642f31c0de2a1781b6b5a2d9ab403e83c3` | https://github.com/ggml-org/llama.cpp | MIT | Native GGUF inference | Yes: source snapshot + build scripts; static binary in DOOMSDAY package |
| wllama | 4.0.0 (npm `@wllama/wllama`, 2026-11-22) | https://registry.npmjs.org/@wllama/wllama/-/wllama-4.0.0.tgz | MIT | Browser llama.cpp WASM binding | Yes: npm package source `third_party/wllama/4.0.0/`, browser JS+WASM binary, license |
| wllama WASM build (`wllama.wasm`) | from wllama 4.0.0 | included in npm package | MIT (llama.cpp parts MIT) | Browser inference on CPU | Yes: `browser/vendor/wllama/wasm/wllama.wasm` (10,838,652 bytes) |
| Qt 6 Widgets + Concurrent | 6.4.2 (Ubuntu/Mint package) | system packages, LGPL-3.0 | LGPL-3.0 | GUI only | Partially: dynamic libraries and needed plugins can be bundled by `scripts/build_doomsday.sh` into `application/linux/lib`; Qt source not bundled |
| System C/C++ runtime | glibc, libstdc++, libgcc_s, libm, libpthread, libdl | OS | LGPL/GPL-with-exception/MIT-like | Required by native binaries | No: part of target OS; older systems rebuild from source |

System libraries used by the GUI (when not bundled) include X11/xcb, Wayland client,
libxkbcommon, OpenGL/EGL, fontconfig, freetype, ICU, glib. They are required only for the
GUI; the CLI does not need any of them beyond the C/C++ runtime.

## Build-time dependencies (not needed to run)

| Component | Version tested | License | Purpose |
|---|---|---|---|
| CMake | 3.28.3 | BSD-3-Clause | Build configuration |
| Ninja | system | Apache-2.0 | Build executor (Make also works) |
| GCC / g++ | 13.3.0 | GPL-3.0 with runtime exception | Compiler |
| Qt 6 development files | 6.4.2 | LGPL-3.0/GPL-3.0 | GUI compilation only |
| Python 3 | 3.13 (also works with 3.x stdlib) | PSF-2.0 | Local browser server; optional wrappers |
| wasi-sdk | 35.0 (planned; see docs/wasi-feasibility.md) | Apache-2.0 with LLVM/MIT components | Experimental WASI build |
| Wasmtime | 48.0.11 (planned) | Apache-2.0 with LLVM exception | Experimental WASI runtime |

## Development and test tools (not part of the product)

- Google Chrome (headless) + Python `websockets` 13.1: automated browser WASM test only.
- `strace`: syscall-level network audit in CLI tests only.
- `sha256sum` (coreutils) and `sha256sum -c`: independent SHA-256 check and integrity tool.
- Python `http.server`/`socketserver` (stdlib): local browser server.

## No dependency on

- Cloud services, API keys, accounts, remote inference endpoints.
- CDN-hosted JavaScript/CSS/WASM or fonts (browser assets are local; CSP is `'self'`).
- Package managers or repositories at runtime.
- Docker or Electron.
- Embedding APIs, vector databases or network services for the knowledge library.
- QtNetwork in the GUI; no network library is linked by the CLI.

## Provenance details recorded at packaging

- llama.cpp commit: `557d16642f31c0de2a1781b6b5a2d9ab403e83c3` (2026-12-15, "rpc : erase
  the cached graphs on the server when a buffer is freed (#34669)").
- llama.cpp license: MIT, preserved at `third_party/llama.cpp/LICENSE`.
- wllama tarball: `wllama-4.0.0.tgz` from registry.npmjs.org, license MIT, preserved under
  `third_party/wllama/4.0.0/` with `LICENCE` and `package.json`.
- Applied llama.cpp patches: none.
- Test model fixture: `tests/fixtures/SmolLM2-135M-Instruct-Q4_K_M.gguf` from
  `bartowski/SmolLM2-135M-Instruct-GGUF` on Hugging Face (development/test only, not in
  the preservation package). Its checksum is recorded in `MANIFEST.json` of test runs or
  can be recomputed with `doomsday verify`.

## Updating a dependency offline

Replace the source snapshot directory, record the new commit and checksum in this file
and `MANIFEST.json`, rebuild, and re-run all tests. Do not download at build or run time.

## Knowledge base dependencies

- SQLite 3 (system or bundled) for metadata, FTS5 sparse search, chunks and embeddings.
- zlib for PDF FlateDecode and EPUB/ZIP container extraction.
- libcurl for optional connected acquisition commands (runtime dependency only when used).
- Git for repository acquisition (optional, external tool).
