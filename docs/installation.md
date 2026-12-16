# Offline Installation Guide

This guide assumes no Internet access and no package manager.

## 1. From the preset preservation package (Linux)

You need: a Linux x86_64 computer (glibc 2.39 or newer for the prebuilt arc; older
systems must rebuild from the preserved source, see `offline-build.md`), the
`DOOMSDAY` folder on an external drive or local disk, and at least one GGUF model.

```bash
# 1. Verify the package
cd /media/<drive>/DOOMSDAY
./application/linux/doomsday verify-package .
# Expected last line: Result: PASS

# 2. Make the CLI available (optional)
chmod +x application/linux/doomsday
./application/linux/doomsday --version

# 3. Tell it where your models are, or pass --model-dir each time
./application/linux/doomsday config add-model-dir /path/to/models
./application/linux/doomsday models

# 4. Run
./application/linux/doomsday run -m /path/to/models/your-model.gguf -p "Hello" --ctx 2048 -n 64
```

Nothing needs to be copied to the system. The `doomsday` CLI is a static link of
llama.cpp and the project core; it needs only the system C/C++ runtime libraries
(`libc`, `libstdc++`, `libm`, `libgcc_s`, `libpthread`, `libdl`).

The GUI binary is in `application/linux/doomsday-gui`. If the package includes
`application/linux/lib/`, start it with the wrapper script
`application/linux/doomsday-gui.sh`, which sets `LD_LIBRARY_PATH` and the Qt plugin path.
The GUI also needs the system display stack (X11 or Wayland, OpenGL/xcb libraries). If the
GUI cannot start, use the CLI: it has every inference and export feature.

## 2. Where data lives

Default data directory: `~/.local/share/doomsday` (or `$XDG_DATA_HOME/doomsday`).
Override with `--data-dir <dir>` or the `DOOMSDAY_DATA_DIR` environment variable.
Contents: `config.json`, `profiles/`, `conversations/`, `knowledge/`.

All files are documented JSON/Markdown; nothing is locked in a proprietary database.
Back them up by copying the directory.

## 3. From source (no Internet)

Use the source archive in the package (or this repository) and a compilers/toolchain that
is already installed. See `offline-build.md` for the exact commands. Required build-time
tools: CMake ≥ 3.20, Ninja or Make, a C++20 compiler, and for the GUI Qt 6 Widgets +
Concurrent development files. No download is performed by the build.

## 4. Browser backend (offline)

1. Copy `application/browser/` (or `browser/`) to the computer.
2. Start the local server: `python3 serve.py --port 8765` (Python 3 standard library only).
   If Python is not available, any static local HTTP server that serves the folder and
   sends `Cross-Origin-Opener-Policy: same-origin` and
   `Cross-Origin-Embedder-Policy: require-corp` works. Without those headers wllama falls
   back to single-thread mode (slower, and large multi-worker models may not load).
3. Open `http://127.0.0.1:8765/` in a modern browser. Choose a local `.gguf` file. The
   file is read in the browser and is never uploaded. No Internet request is made; the
   Content-Security-Policy allows only `'self'` resources.

The page does not work reliably from `file://` because module workers and WASM workers
are restricted there. Use the local server. Do not expose the server to a network; it
binds to 127.0.0.1 only by default.

## 5. Using an existing build without installing

Copy `doomsday` and `doomsday-gui` together with the `documentation/` folder if you want
`doomsday docs` to work (it searches `../documentation`, `../docs`, `./docs`, and
`$DOOMSDAY_DOCS_DIR`). Set `DOOMSDAY_DOCS_DIR` to point at any documentation folder.

## 6. Uninstall

Delete the copied binaries and the data directory. Nothing is written to system
directories, no service or auto-start entry is created, and no registry or daemon is used.
