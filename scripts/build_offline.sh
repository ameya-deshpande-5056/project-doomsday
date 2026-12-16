#!/usr/bin/env bash
# PROJECT DOOMSDAY - offline rebuild from the preservation package.
# Usage: build_offline.sh <work-dir> <DOOMSDAY-dir>
# Needs only: bash, tar, cmake, a C++20 compiler and make or ninja (no network).
# Launches from the extracted source archives; the GUI is optional:
#   DOOMSDAY_BUILD_GUI=ON  (default OFF; needs Qt 6 Widgets/Concurrent dev files)
set -euo pipefail

if [ $# -lt 2 ]; then
  echo "Usage: $0 <work-dir> <DOOMSDAY-dir>" >&2
  exit 2
fi
WORK="$1"
PKG="$(cd "$2" && pwd)"

[ -d "$WORK" ] || mkdir -p "$WORK"
WORK="$(cd "$WORK" && pwd)"

APP_ARCHIVE="$(ls "$PKG"/inference/llama.cpp/source/doomsday-*-source.tar.gz 2>/dev/null | head -1 || true)"
LLAMA_ARCHIVE="$(ls "$PKG"/inference/llama.cpp/source/llama.cpp-*.tar.gz 2>/dev/null | head -1 || true)"
if [ -z "$APP_ARCHIVE" ] || [ -z "$LLAMA_ARCHIVE" ]; then
  echo "ERROR: source archives not found under $PKG/inference/llama.cpp/source" >&2
  exit 1
fi

echo "==> Extracting application source: $(basename "$APP_ARCHIVE")"
rm -rf "$WORK/src" "$WORK/build"
mkdir -p "$WORK/src/third_party/llama.cpp"
tar xzf "$APP_ARCHIVE" -C "$WORK/src"
echo "==> Extracting llama.cpp source: $(basename "$LLAMA_ARCHIVE")"
tar xzf "$LLAMA_ARCHIVE" -C "$WORK/src/third_party/llama.cpp" --strip-components=1

GENERATOR="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then GENERATOR="Ninja"; fi
GUI="${DOOMSDAY_BUILD_GUI:-OFF}"
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"

echo "==> Configuring (generator: $GENERATOR, GUI: $GUI, GGML_NATIVE=OFF)"
cmake -S "$WORK/src" -B "$WORK/build" -G "$GENERATOR" \
      -DCMAKE_BUILD_TYPE=Release -DGGML_NATIVE=OFF \
      -DDOOMSDAY_BUILD_GUI="$GUI" -DDOOMSDAY_BUILD_TESTS=OFF

echo "==> Building"
if [ "$GUI" = "ON" ]; then
  cmake --build "$WORK/build" -j "$JOBS" --target doomsday doomsday-gui
else
  cmake --build "$WORK/build" -j "$JOBS" --target doomsday
fi

echo "==> Done. CLI: $WORK/build/doomsday"
"$WORK/build/doomsday" --version
