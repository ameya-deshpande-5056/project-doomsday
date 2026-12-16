#!/usr/bin/env bash
# PROJECT DOOMSDAY - build the self-contained preservation package DOOMSDAY.
# Usage: scripts/build_doomsday.sh [output-dir]
# Optional env:
#   DOOMSDAY_MODEL_DIRS="/path/a:/path/b"  scan these dirs and record model metadata (models are NOT copied)
#   SKIP_PORTABLE_BUILD=1                      reuse build-portable if present
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKG="${1:-$ROOT/DOOMSDAY}"
LLAMA_COMMIT="$(cd "$ROOT/third_party/llama.cpp" && git rev-parse HEAD 2>/dev/null || echo 557d16642f31c0de2a1781b6b5a2d9ab403e83c3)"
LLAMA_SHORT="${LLAMA_COMMIT:0:12}"
WLLAMA_VERSION="4.0.0"
APP_VERSION="1.0.0"
PORTABLE_BUILD="$ROOT/build-portable"

echo "==> PROJECT DOOMSDAY package builder"
echo "    source: $ROOT"
echo "    output: $PKG"

# 1. Portable native build (generic CPU, no -march=native) for CLI and GUI.
if [ "${SKIP_PORTABLE_BUILD:-0}" != "1" ] || [ ! -x "$PORTABLE_BUILD/doomsday" ] || [ ! -x "$PORTABLE_BUILD/doomsday-gui" ]; then
  echo "==> Building portable native binaries (GGML_NATIVE=OFF)"
  cmake -S "$ROOT" -B "$PORTABLE_BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DGGML_NATIVE=OFF -DDOOMSDAY_BUILD_GUI=ON -DDOOMSDAY_BUILD_TESTS=OFF >/dev/null
  cmake --build "$PORTABLE_BUILD" -j"$(nproc)" --target doomsday doomsday-gui >/dev/null
fi
CLI="$PORTABLE_BUILD/doomsday"
GUI="$PORTABLE_BUILD/doomsday-gui"
[ -x "$CLI" ] || { echo "ERROR: CLI binary not found: $CLI" >&2; exit 1; }

# 2. Clean output tree.
if [ -e "$PKG" ]; then rm -rf "$PKG"; fi
mkdir -p "$PKG"/{LICENSES,application/linux/lib,application/linux/plugins/platforms,application/linux/plugins/platformthemes,application/browser,application/windows,inference/llama.cpp/source,inference/llama.cpp/patches,inference/llama.cpp/build-scripts,inference/llama.cpp/binaries,inference/wasm/binaries,inference/wasm/source,inference/wasm/documentation,inference/dependencies,models/model-metadata,documentation,conversations,configuration,tools/integrity-checker,tools/diagnostics,backups}

# 3. Application binaries.
cp "$CLI" "$PKG/application/linux/doomsday"
if [ -x "$GUI" ]; then
  cp "$GUI" "$PKG/application/linux/doomsday-gui"
  echo "==> Bundling Qt runtime libraries for the GUI"
  # Bundle all shared libraries the GUI needs except the core C/C++ runtime.
  ldd "$GUI" | awk '{for (i=1;i<=NF;i++) if ($i ~ /^\//) print $i}' | sort -u > "$PORTABLE_BUILD/gui-libs.txt" || true
  while read -r lib; do
    [ -f "$lib" ] || continue
    base="$(basename "$lib")"
    case "$base" in
      libc.so.*|libm.so.*|libpthread.so.*|libdl.so.*|librt.so.*|libstdc++.so.*|libgcc_s.so.*|libgomp.so.*|ld-linux*|libresolv.so.*|libutil.so.*) continue ;;
    esac
    cp -L "$lib" "$PKG/application/linux/lib/$base"
  done < "$PORTABLE_BUILD/gui-libs.txt"
  # Qt platform plugins (X11/xcb, Wayland, offscreen) and their own dependencies.
  QTP="$PORTABLE_BUILD/qt-plugins"
  rm -rf "$QTP"; mkdir -p "$QTP"
  for pdir in /usr/lib/x86_64-linux-gnu/qt6/plugins/platforms /usr/lib/x86_64-linux-gnu/qt6/plugins/platformthemes /usr/lib/x86_64-linux-gnu/qt6/plugins/xcbglintegrations; do
    [ -d "$pdir" ] || continue
    mkdir -p "$QTP/$(basename "$pdir")"
    cp -L "$pdir"/*.so "$QTP/$(basename "$pdir")/" 2>/dev/null || true
  done
  cp -a "$QTP"/. "$PKG/application/linux/plugins/" 2>/dev/null || true
  # Plugin dependencies (xcb/xkb/wayland libraries not already in lib/).
  find "$PKG/application/linux/plugins" -name '*.so' -print0 2>/dev/null | while IFS= read -r -d '' plug; do
    ldd "$plug" 2>/dev/null | awk '{for (i=1;i<=NF;i++) if ($i ~ /^\//) print $i}' | sort -u | while read -r lib; do
      [ -f "$lib" ] || continue
      base="$(basename "$lib")"
      case "$base" in
        libc.so.*|libm.so.*|libpthread.so.*|libdl.so.*|librt.so.*|libstdc++.so.*|libgcc_s.so.*|libgomp.so.*|ld-linux*|libresolv.so.*|libutil.so.*) continue ;;
      esac
      [ -f "$PKG/application/linux/lib/$base" ] || cp -L "$lib" "$PKG/application/linux/lib/$base"
    done
  done
  cat > "$PKG/application/linux/doomsday-gui.sh" <<'EOS'
#!/bin/sh
# PROJECT DOOMSDAY GUI launcher: uses the bundled Qt libraries and plugins.
DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
export LD_LIBRARY_PATH="$DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$DIR/plugins"
export QT_QPA_PLATFORM_PLUGIN_PATH="$DIR/plugins/platforms"
exec "$DIR/doomsday-gui" "$@"
EOS
  chmod +x "$PKG/application/linux/doomsday-gui.sh"
fi
cat > "$PKG/application/linux/README.txt" <<'EOS'
PROJECT DOOMSDAY - Linux application files

doomsday          Independent CLI and inference engine. Needs only the system C/C++ runtime.
doomsday-gui      Qt 6 Widgets desktop GUI (if built).
doomsday-gui.sh   Launcher that uses the bundled Qt libraries (lib/) and plugins (plugins/).
lib/, plugins/    Bundled Qt and desktop libraries/plugins for the GUI.

Quick start:
  ./doomsday verify-package ..                 (from application/linux; checks the package)
  ./doomsday --model-dir /path/to/models models
  ./doomsday run -m /path/to/model.gguf -p "Hello" --ctx 2048 -n 64
  ./doomsday-gui.sh --model-dir /path/to/models

If the GUI does not start, use the CLI. All inference and export features are available there.
EOS

# 4. Browser backend (local assets only).
cp -a "$ROOT/browser/." "$PKG/application/browser/"
echo "==> Browser backend copied"

# 5. Windows notes (no Windows binary was built here).
cat > "$PKG/application/windows/README.txt" <<'EOS'
PROJECT DOOMSDAY - Windows

No native Windows binary was built or tested for this package. Options:

1. Browser backend (no build tools needed):
   Copy application/browser to the Windows computer, run  py -3 serve.py --port 8765
   (or another local static server with COOP/COEP headers), and open http://127.0.0.1:8765/
   in Chrome, Edge or Firefox. All assets are local. Exported chats are Markdown files.
2. Rebuild from preserved source:
   See documentation/offline-build.md and documentation/recovery.md. A Windows port needs a
   C++20 toolchain, Qt 6 for Windows, and small POSIX compatibility shims (not implemented
   in this package).
3. WSL: run application/linux/doomsday from a WSL Linux environment.
EOS

# 6. llama.cpp source archive, build scripts, patches, license.
echo "==> Archiving pinned llama.cpp source ($LLAMA_SHORT)"
mkdir -p "$ROOT/build-pkg-tmp"
tar czf "$PKG/inference/llama.cpp/source/llama.cpp-$LLAMA_SHORT.tar.gz" \
    -C "$ROOT/third_party" \
    --exclude='llama.cpp/.git' --exclude='llama.cpp/build' --exclude='llama.cpp/build-*' \
    llama.cpp
cat > "$PKG/inference/llama.cpp/patches/README.txt" <<EOS
Applied patches: NONE.
The pinned upstream snapshot (commit $LLAMA_COMMIT) is used unmodified.
Any future patch should be stored here as a numbered .patch file with a short description
and the reasoning, and listed in MANIFEST.json.
EOS
cp "$ROOT/scripts/build_offline.sh" "$PKG/inference/llama.cpp/build-scripts/build_offline.sh"
chmod +x "$PKG/inference/llama.cpp/build-scripts/build_offline.sh"
cp "$ROOT/scripts/build_wasi.sh" "$PKG/inference/llama.cpp/build-scripts/build_wasi.sh"
chmod +x "$PKG/inference/llama.cpp/build-scripts/build_wasi.sh"
cp "$ROOT/third_party/llama.cpp/LICENSE" "$PKG/inference/llama.cpp/LICENSE-MIT.txt"
cat > "$PKG/inference/llama.cpp/binaries/README.txt" <<'EOS'
The inference engine is linked statically into:
  ../../../application/linux/doomsday       (CLI + engine)
  ../../../application/linux/doomsday-gui   (GUI + engine)
No duplicate copy of the binaries is kept here, to avoid large duplication.
Llama.cpp can also be rebuilt from the preserved source and build scripts.
EOS

# 7. WASM backend: source package, docs, and binaries pointer.
cp "$ROOT/third_party/wllama/4.0.0/package.json" "$PKG/inference/wasm/source/" 2>/dev/null || true
(cd "$ROOT/third_party" && tar czf "$PKG/inference/wasm/source/wllama-4.0.0-npm-package.tar.gz" wllama)
cp "$ROOT/docs/browser.md" "$PKG/inference/wasm/documentation/browser-backend.md"
cp "$ROOT/LICENSES/wllama-MIT.txt" "$PKG/inference/wasm/documentation/wllama-LICENSE.txt"
WASM_PATH="$PKG/application/browser/vendor/wllama/wasm/wllama.wasm"
WASM_SHA="$(sha256sum "$WASM_PATH" | awk '{print $1}')"
cat > "$PKG/inference/wasm/binaries/README.txt" <<EOS
wllama $WLLAMA_VERSION browser WASM binaries and JS are used from:
  ../../../application/browser/vendor/wllama/index.js
  ../../../application/browser/vendor/wllama/wasm/wllama.wasm
wllama.wasm size: $(stat -c%s "$WASM_PATH") bytes
wllama.wasm sha256: $WASM_SHA
The files are not duplicated here. The pinned npm package source is in ../source/.
EOS

# 7b. Experimental WASI binary, if built locally (scripts/build_wasi.sh).
for WASI_BIN in "$ROOT/wasi-out/llama-simple.wasm" "$ROOT/third_party/llama.cpp/build-wasi/llama-simple.wasm"; do
  if [ -f "$WASI_BIN" ]; then
    mkdir -p "$PKG/wasi"
    cp "$WASI_BIN" "$PKG/wasi/llama-simple.wasm"
    WASI_SHA="$(sha256sum "$PKG/wasi/llama-simple.wasm" | awk '{print $1}')"
    cat > "$PKG/wasi/README.txt" <<EOS
Experimental WASI backend (llama.cpp llama-simple example, no chat template).
Built with wasi-sdk 35.0, target wasm32-wasip3, GGML_NATIVE=OFF, SIMD, wasm exceptions.
sha256: $WASI_SHA
Run with Wasmtime 48+ (tested with 48.0.11); the Wasmtime binary is NOT in this package:
  wasmtime run -W all-proposals=y --dir /path/to/models llama-simple.wasm \\
      -m /path/to/models/model.gguf -n 32 "Hello"
This backend is experimental. Use application/linux/doomsday for normal work.
See documentation/wasi-feasibility.md for tested results and limits.
EOS
    echo "==> Included experimental WASI binary: $PKG/wasi/llama-simple.wasm"
    break
  fi
done

# 8. Application source archive (enough to rebuild CLI/GUI offline together with llama.cpp archive).
echo "==> Archiving application source"
tar czf "$PKG/inference/llama.cpp/source/doomsday-$APP_VERSION-source.tar.gz" \
    -C "$ROOT" \
    --exclude='third_party/llama.cpp' --exclude='third_party/wllama' \
    --exclude='build' --exclude='build-*' --exclude='DOOMSDAY' --exclude='.git' \
    --exclude='tests/fixtures' --exclude='.freebuff' \
    CMakeLists.txt README.md LICENSE FEASIBILITY.md ARCHITECTURE.md ARCHITECTURE_DECISIONS.md \
    PROJECT_STATUS.md TEST_RESULTS.md KNOWN_LIMITATIONS.md SBOM.json src tests scripts docs browser tools LICENSES

# 9. Documentation and licenses.
cp "$ROOT"/docs/*.md "$PKG/documentation/"
cp "$ROOT"/README.md "$ROOT"/FEASIBILITY.md "$ROOT"/ARCHITECTURE.md "$ROOT"/ARCHITECTURE_DECISIONS.md \
   "$ROOT"/PROJECT_STATUS.md "$ROOT"/TEST_RESULTS.md "$ROOT"/KNOWN_LIMITATIONS.md "$PKG/documentation/" 2>/dev/null || true
cp "$ROOT"/docs/dependency-inventory.md "$PKG/inference/dependencies/dependency-inventory.md"
cp "$ROOT"/SBOM.json "$PKG/inference/dependencies/SBOM.json" 2>/dev/null || true
cp "$ROOT"/LICENSES/* "$PKG/LICENSES/"
cp "$ROOT/README.md" "$PKG/README.md"

# 10. Model metadata (never copy model files).
echo "==> Recording model metadata (model files are not copied)"
MODEL_DIRS="${DOOMSDAY_MODEL_DIRS:-}"
if [ -n "$MODEL_DIRS" ]; then
  TMPDATA="$(mktemp -d /tmp/dd-pkg-meta-XXXXXX)"
  DIR_ARGS=()
  IFS=':' read -ra DIRS <<< "$MODEL_DIRS"
  for d in "${DIRS[@]}"; do [ -n "$d" ] && DIR_ARGS+=(--model-dir "$d"); done
  DOOMSDAY_DATA_DIR="$TMPDATA" "$CLI" "${DIR_ARGS[@]}" models --json > "$PKG/models/model-metadata/models.json" 2>/dev/null || true
  # Per-model inspect JSON where the file is readable.
  DOOMSDAY_DATA_DIR="$TMPDATA" "$CLI" "${DIR_ARGS[@]}" models --json 2>/dev/null | python3 -c '
import json,sys
try:
    d=json.load(sys.stdin)
except Exception:
    sys.exit(0)
for m in d.get("models", []):
    if m.get("valid"):
        print(m["path"])
' 2>/dev/null | while read -r mp; do
    [ -n "$mp" ] || continue
    out="$PKG/models/model-metadata/$(basename "$mp" .gguf).metadata.json"
    "$CLI" inspect "$mp" --json > "$out" 2>/dev/null || rm -f "$out"
  done
  rm -rf "$TMPDATA"
fi
cat > "$PKG/models/model-metadata/README.txt" <<'EOS'
This folder contains metadata records for models that were present when the package was
built (models.json and *.metadata.json). Model files themselves are NOT copied into the
package. Store your GGUF files on your own drives and point the application at them:
  doomsday --model-dir /path/to/models models
Paths recorded in metadata files are hints only and may not exist on the recovery machine.
Recompute hashes on the original files with: doomsday verify <model.gguf>
EOS

# 11. Default configuration and user data placeholders.
TMPDATA="$(mktemp -d /tmp/dd-pkg-cfg-XXXXXX)"
DOOMSDAY_DATA_DIR="$TMPDATA" "$CLI" config show --json > "$PKG/configuration/default-config.json" 2>/dev/null || true
rm -rf "$TMPDATA"
cat > "$PKG/configuration/README.txt" <<'EOS'
default-config.json is the default configuration. On a new machine, the application creates
config.json in its data directory (~/.local/share/doomsday or DOOMSDAY_DATA_DIR).
Copy and edit it by hand or use: doomsday config set <key> <value>
EOS
cat > "$PKG/conversations/README.txt" <<'EOS'
Optional inbox for exported conversation files (*.json or *.md).
Import with: doomsday conv import <file.json>
The live conversation store is in the application data directory, not here.
EOS
cat > "$PKG/backups/README.txt" <<'EOS'
Recommended backup contents:
  - The whole DOOMSDAY folder on at least two independent drives.
  - Your application data directory (config.json, profiles/, conversations/, knowledge/).
  - Your original GGUF model files and their SHA-256 values (doomsday verify <model>).
Verify a backup with: doomsday verify-package <DOOMSDAY>
EOS

# 12. Tools.
cp "$ROOT/tools/integrity-checker/verify_sha256sums.sh" "$PKG/tools/integrity-checker/"
chmod +x "$PKG/tools/integrity-checker/verify_sha256sums.sh"
cp "$ROOT/tools/integrity-checker/README.txt" "$PKG/tools/integrity-checker/" 2>/dev/null || true
cp "$ROOT/tools/diagnostics/collect_diagnostics.sh" "$PKG/tools/diagnostics/"
chmod +x "$PKG/tools/diagnostics/collect_diagnostics.sh"

# 13. Manifest (written before hashes).
BUILD_TIME="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
COMPILER="$(g++ --version | head -1)"
QTVER="$(qmake6 -query QT_VERSION 2>/dev/null || echo unknown)"
KERNEL="$(uname -srm)"
cat > "$PKG/MANIFEST.json" <<EOF
{
  "format": "project-doomsday.package.v1",
  "package": "DOOMSDAY",
  "application": "PROJECT DOOMSDAY",
  "application_version": "$APP_VERSION",
  "build_time_utc": "$BUILD_TIME",
  "llama_cpp": {
    "upstream": "https://github.com/ggml-org/llama.cpp",
    "commit": "$LLAMA_COMMIT",
    "patches_applied": [],
    "source_archive": "inference/llama.cpp/source/llama.cpp-$LLAMA_SHORT.tar.gz",
    "license": "MIT"
  },
  "wllama": {
    "upstream": "https://github.com/ngxson/wllama",
    "npm_package": "@wllama/wllama",
    "version": "$WLLAMA_VERSION",
    "license": "MIT",
    "source_archive": "inference/wasm/source/wllama-4.0.0-npm-package.tar.gz",
    "wasm_sha256": "$WASM_SHA"
  },
  "application_source_archive": "inference/llama.cpp/source/doomsday-$APP_VERSION-source.tar.gz",
  "build": {
    "type": "Release",
    "llama_cpp_native_simd": false,
    "cmake_flags": "-DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=OFF -DLLAMA_CURL=OFF -DDOOMSDAY_BUILD_GUI=ON",
    "compiler": "$COMPILER",
    "qt_version": "$QTVER",
    "host": "$KERNEL"
  },
  "reproducibility": "Pinned sources and flags. Bit-for-bit reproducibility was NOT independently verified.",
  "runtime_dependencies": {
    "cli": "system C/C++ runtime (glibc, libstdc++, libgcc_s, libm, libgomp)",
    "gui": "bundled Qt libraries/plugins in application/linux/lib and plugins plus system X11/Wayland/OpenGL/glibc stack",
    "browser": "modern browser with WebAssembly; python3 stdlib for local server"
  },
  "windows_binary": "not built in this package",
  "model_files_included": false,
  "licenses_dir": "LICENSES",
  "verify_command": "application/linux/doomsday verify-package .",
  "checksums_file": "SHA256SUMS",
  "sha256sums_cover": "all files in this package except SHA256SUMS itself"
}
EOF

# 14. SHA256SUMS over everything else.
echo "==> Computing SHA256SUMS"
(cd "$PKG" && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > "$PKG/SHA256SUMS")
rm -rf "$ROOT/build-pkg-tmp"
echo "==> Package ready: $PKG"
echo "    files: $(wc -l < "$PKG/SHA256SUMS")   size: $(du -sh "$PKG" | awk '{print $1}')"
echo "    verify with: $PKG/application/linux/doomsday verify-package $PKG"
