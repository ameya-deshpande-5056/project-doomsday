# Offline Build Guide

Everything here works without Internet access once the source and build tools exist on
the machine. No build step downloads code, models or dependencies.

## 1. Required tools (build time only)

- CMake ≥ 3.20, Ninja or Make
- C++20 compiler: GCC ≥ 11 or Clang ≥ 14 (tested with GCC 13.3.0)
- For the GUI only: Qt 6 Widgets and Concurrent development files (tested with 6.4.2)
- For the experimental WASI backend only: wasi-sdk 34+ and Wasmtime 48+
- For the browser backend rebuild only: Node/npm and Docker/Emscripten are needed to
  rebuild wllama itself; this is **not** part of the normal build (prebuilt WASM is
  vendored). See `docs/browser.md`.

Runtime does not need CMake, compilers, Python, Node, Docker, git or a package manager.

## 2. Build the native application (Linux)

From the repository root (or from an extracted source tree that contains `third_party/llama.cpp`):

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGGML_NATIVE=OFF \
      -DDOOMSDAY_BUILD_GUI=ON -DDOOMSDAY_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`-DGGML_NATIVE=OFF` produces a generic x86_64 CPU binary that runs on more machines.
`-DGGML_NATIVE=ON` (default) enables `-march=native` SIMD for the build machine and is
faster there, but the binary may crash with illegal instructions on older CPUs. Use OFF
for anything you will carry to other computers.

Outputs: `build/doomsday`, `build/doomsday-gui`, `build/doomsday-tests`.

To build only the CLI/engine without Qt:

```bash
cmake -B build-cli -G Ninja -DCMAKE_BUILD_TYPE=Release -DGGML_NATIVE=OFF -DDOOMSDAY_BUILD_GUI=OFF
cmake --build build-cli -j --target doomsday
```

To rebuild llama.cpp separately with the same pinned configuration:

```bash
cd third_party/llama.cpp
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
      -DLLAMA_BUILD_EXAMPLES=OFF -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_SERVER=OFF \
      -DLLAMA_BUILD_TOOLS=OFF -DLLAMA_BUILD_APP=OFF -DLLAMA_CURL=OFF -DGGML_NATIVE=OFF
cmake --build build -j --target llama
```

## 3. Pinned dependency record

- llama.cpp upstream: `https://github.com/ggml-org/llama.cpp`
- Commit: `557d16642f31c0de2a1781b6b5a2d9ab403e83c3`
- Source archive preserved in the DOOMSDAY package: `inference/llama.cpp/source/llama.cpp-557d16642f31.tar.gz`
- Applied patches: **none** (upstream snapshot used unmodified)
- wllama: npm `@wllama/wllama@4.0.0`, MIT, tarball stored in `third_party/wllama/4.0.0/`;
  browser uses `vendor/wllama/index.js` and `vendor/wllama/wasm/wllama.wasm` copied from it.

## 4. Pack the preservation package

```bash
bash scripts/build_doomsday.sh
# Creates ./DOOMSDAY with binaries, source archives, browser backend, docs, tools, hashes
./build/doomsday verify-package ./DOOMSDAY
```

The script builds a portable CLI first if `build-portable/doomsday` is missing
(`GGML_NATIVE=OFF`), copies the GUI and bundled Qt libraries when available, archives the
pinned llama.cpp source without `.git` or build output, writes `MANIFEST.json` and
`SHA256SUMS`, and copies offline docs.

## 5. WASI build (experimental)

Requires wasi-sdk 34+ (tested with 35.0, toolchain `wasi-sdk-p3.cmake`) and Wasmtime 48+.
The upstream recipe is in `third_party/llama.cpp/docs/build.md` section "WASI". The
project build script is `scripts/build_wasi.sh`. It expects `WASI_SDK_PATH` and produces
`wasi-out/llama-simple.wasm`; run it with Wasmtime, a preopened model directory and
`-W all-proposals=y`:

```bash
WASI_SDK_PATH=/path/to/wasi-sdk-35.0-x86_64-linux bash scripts/build_wasi.sh
wasmtime run -W all-proposals=y --dir /path/to/models wasi-out/llama-simple.wasm \
    -m /path/to/models/model.gguf -n 32 "Hello"
```

The module has no chat template (upstream `llama-common` is not available for WASI).
See `docs/wasi-feasibility.md` for the tested result and limits.

## 6. Browser backend

No build step is required: `browser/` is plain HTML/CSS/JS plus the vendored wllama JS and
WASM. To rebuild wllama from source you would need the wllama source package (preserved in
`third_party/wllama/4.0.0/`), npm packages and Emscripten/its Docker build environment —
those are not bundled. Replacing the WASM requires an environment that can run the wllama
build; the existing binary is pinned and works offline.

## 7. Reproducible builds — honest status

Pinned sources and fixed CMake options are used, but bit-for-bit reproducibility has
**not** been independently verified. Build date strings (`__DATE__`, `__TIME__`) are
embedded in diagnostics; they are not reproducible without a fixed timestamp. The source
archive, build flags and compiler version are recorded so a rebuild is possible; a rebuild
on the same compiler/distribution is expected to be functionally equivalent, not proven
binary-identical.

## 8. Cross-building for Windows

Not provided. CMake is portable, but the current source uses three POSIX details:
`unistd.h` (`readlink` in diagnostics, `isatty` in the CLI), `sys/utsname.h`, and
`/proc` reads in `util.cpp`/`diagnostics.cpp`. These are isolated and need small
platform shims for a Windows port. The core inference and storage code has no POSIX
dependency. Building on Windows requires Qt 6 for Windows and MSVC/MinGW; that toolchain
is not preserved here.

## 9. Android build (shared C++ core)

Prerequisites: Android SDK with NDK (tested with NDK 29.0.14206865), JDK 17, and
Gradle (wrapper included). No network access is required after the SDK/NDK are installed.

From the repository root:

```bash
cd android
ANDROID_HOME=/path/to/Android/Sdk \
ANDROID_NDK_HOME=/path/to/Android/Sdk/ndk/29.0.14206865 \
  ./gradlew :app:assembleDebug :app:testDebugUnitTest --offline
```

Outputs: `android/app/build/outputs/apk/debug/app-debug.apk`.

To run the instrumented tests on an emulator or device:

```bash
cd android
ANDROID_HOME=/path/to/Android/Sdk \
  ./gradlew :app:connectedDebugAndroidTest --offline
# or, with adb:
adb install -r app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb shell am instrument -w com.doomsday.app.test/androidx.test.runner.AndroidJUnitRunner
```

The C++ core is built by CMake through the Android Gradle plugin (`externalNativeBuild`)
with llama.cpp and SQLite (FTS5 enabled). The app targets `minSdk 29`, `targetSdk 36`,
ABIs `arm64-v8a` and `x86_64`. Native methods are declared in
`com.doomsday.app.DoomsdayBridge` and implemented in `doomsday_jni.cpp`.

The bundled test model asset (`android/app/src/androidTest/assets/model.gguf`, ~101 MB)
is used by the instrumented smoke tests only.
