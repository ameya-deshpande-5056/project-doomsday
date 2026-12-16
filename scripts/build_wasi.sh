#!/usr/bin/env bash
# PROJECT DOOMSDAY - experimental WASI backend build (requires wasi-sdk 34+).
# Usage: WASI_SDK_PATH=/path/to/wasi-sdk scripts/build_wasi.sh [output-dir]
# Follows the upstream llama.cpp "WASI" recipe (third_party/llama.cpp/docs/build.md).
# Produces a llama-simple.wasm. Run it with Wasmtime 48+ and model access via --dir:
#   wasmtime run -W all-proposals=y --dir /path/to/models llama-simple.wasm \
#       -m /path/to/models/model.gguf -n 32 "Hello"
# (-W all-proposals=y is required with wasi-sdk 35 output; exceptions=y alone is rejected.)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$ROOT/wasi-out}"
if [ -z "${WASI_SDK_PATH:-}" ]; then
  echo "ERROR: set WASI_SDK_PATH to a wasi-sdk 34+ directory" >&2
  exit 2
fi
LLAMA="$ROOT/third_party/llama.cpp"
FLAGS="-msimd128 -D_WASI_EMULATED_SIGNAL -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false"

echo "==> Configuring llama.cpp for WASI ($WASI_SDK_PATH)"
cmake -S "$LLAMA" -B "$LLAMA/build-wasi" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$WASI_SDK_PATH/share/cmake/wasi-sdk-p3.cmake" \
  -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" \
  -DCMAKE_HAVE_LIBC_PTHREAD=1 \
  -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF -DLLAMA_BUILD_COMMON=OFF \
  -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_SERVER=OFF \
  -DLLAMA_BUILD_TOOLS=OFF -DLLAMA_BUILD_APP=OFF -DLLAMA_CURL=OFF

echo "==> Building libllama for WASI"
cmake --build "$LLAMA/build-wasi" -j"$(nproc)" --target llama

echo "==> Linking llama-simple.wasm"
mkdir -p "$OUT"
"$WASI_SDK_PATH/bin/clang++" --target=wasm32-wasip3 -O3 $FLAGS \
  -I "$LLAMA/include" -I "$LLAMA/ggml/include" \
  "$LLAMA/examples/simple/simple.cpp" \
  "$LLAMA/build-wasi/src/libllama.a" \
  "$LLAMA"/build-wasi/ggml/src/libggml*.a \
  -lunwind -ldl -Wl,-z,stack-size=8388608 \
  -o "$OUT/llama-simple.wasm"
echo "==> Built $OUT/llama-simple.wasm"
echo "    Run: wasmtime run -W all-proposals=y --dir <model-dir> $OUT/llama-simple.wasm -m <model-dir>/model.gguf -n 32 \"Hello\""
ls -la "$OUT/llama-simple.wasm"
