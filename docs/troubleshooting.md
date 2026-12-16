# Troubleshooting

All messages below come from real code paths. Start with `doomsday diagnostics` and
`doomsday --isolate-network network-audit` to collect facts.

## "model not found: ..." or a model directory is marked missing

- Use `--model-dir <dir>` or `doomsday config add-model-dir <dir>`.
- External drives can mount at a different path. Run `doomsday models` to see the exact
  configured directories and whether they are present.
- The registry never guesses paths outside configured directories; this is deliberate.

## "invalid GGUF model: not a GGUF file (bad magic)"

- The file is corrupt, empty, truncated, or not a GGUF file (for example a partial
  download, a file of zero bytes, or a different format).
- Check the file size and compare its SHA-256 with a trusted copy:
  `doomsday verify <file>`.
- A real example found during testing: one user file began with all zero bytes. The tool
  reports it cleanly and leaves it untouched.

## "unsupported GGUF version" / "architecture ... is not in the bundled llama.cpp list"

- The GGUF parser supports versions 2 and 3. Newer versions need a rebuild from a newer
  llama.cpp source.
- Model architectures are limited to the pinned llama.cpp snapshot. Inspect shows whether
  the architecture is supported. Multimodal models (for example `qwen2vl`) may load only
  with appropriate projection files or not at all for text-only use; they are not tested.
- The CLI still attempts the load if the architecture is unknown, but warns first.

## "estimated memory ... is larger than available RAM"

- Lower `--ctx` (biggest effect: KV cache grows linearly with context). Example: a model
  whose metadata says context 128000 needs about 15.6 GiB KV cache at that length, but
  only about 0.5 GiB at 4096.
- Close other programs; use a smaller quantization (Q4_K_M instead of Q8_0).
- Check `doomsday inspect <model> --ctx 2048` for the estimate and the `fits` line.
- To override deliberately: `doomsday config set allow_ram_overcommit true` or the GUI
  checkbox. The OS may then kill the process or fail allocations; the CLI reports the
  load failure.

## "failed to load model" / "failed to create context"

- The file may be unsupported or corrupt, or the process ran out of memory at load time.
- Try `--ctx 512 --threads 2` to reduce memory, check the file with `verify`, and run
  `inspect` for architecture support.
- Splits: keep all shards in the same folder and pass the first shard
  (`...-00001-of-0000N.gguf`). Continuation shards are not listed separately.

## "prompt is too long: N tokens, context limit is M tokens"

- Shorten the conversation or the system prompt, use `/clear` in chat, or raise `--ctx`.
- The GUI reports the same condition in the chat status line and transcript.

## Generation is very slow

- Check the stats line (`tok/s`). CPU inference speed depends on model size, quantization
  and thread count. Try `--threads <physical cores>` (not all logical threads). Keep a
  model in Q4 quantization for CPU use.
- Vulkan/CUDA offload is not built/tested here; `--gpu-layers -1` will only help if
  llama.cpp in your build finds a GPU backend.

## GUI does not start

- Check the error on stderr. Common causes: missing Qt 6 platform plugin, missing
  `libqxcb.so`/Wayland libraries, no display (`DISPLAY`/`WAYLAND_DISPLAY` unset), or a
  missing bundled library. Use `doomsday-gui.sh` from the DOOMSDAY package so `LD_LIBRARY_PATH` and
  `QT_QPA_PLATFORM_PLUGIN_PATH` point at the bundled `lib/`.
- If Qt is unavailable on the machine, **use the CLI**. Every inference, registry,
  conversation and export feature exists in the CLI; the GUI is a convenience layer.
- Test a build without a display with
  `QT_QPA_PLATFORM=offscreen doomsday-gui --smoke-test`.

## GUI chat fails but the CLI works

- The GUI shows the error from the same engine. Check free RAM and context length; the
  GUI asks before loading when the estimate exceeds available RAM.
- The GUI worker reloads the model when the model path or options change. Errors from
  loading are shown in the chat status and transcript.
- Copy the conversation JSON from the data directory and continue with
  `doomsday conv show <id>` or `doomsday chat -c <id> -m <model>`.

## Network isolation did not block something

- `--isolate-network` (or `network_isolation=true`) blocks `socket(AF_INET)`,
  `socket(AF_INET6)` and `socket(AF_PACKET)` in the process. It does **not** block
  `AF_UNIX` (needed by the display server) and does not cover inherited sockets or other
  processes.
- Verify with `doomsday --isolate-network network-audit` (selftest must PASS) and
  `strace -f -e trace=network -o net.log doomsday --isolate-network run ...`; the trace
  should contain no socket/connect calls. On non-Linux platforms the feature reports
  "not supported".

## Browser backend problems

- **Blank page or module error**: serve the folder over HTTP with `python3 serve.py`;
  `file://` blocks module workers in most browsers.
- **"Out of memory" / RuntimeError**: the model or context is too large for browser WASM
  (4 GiB per instance). Use a smaller model/quantization or lower n_ctx. With
  `crossOriginIsolated=false` (missing COOP/COEP headers), wllama cannot spread large
  models across workers.
- **Slow generation**: that is expected; browser WASM CPU inference is much slower than
  native. Enable "Use WebGPU when available" only if the browser exposes WebGPU; Firefox
  WebGPU support is experimental. Leave it off for predictable behavior.
- **Remembered model does not load**: browsers require a user gesture to re-grant file
  permission; click "Load remembered" and allow access. Browsers without the File System
  Access API (Firefox/Safari) cannot remember file handles; select the file again.
- **No network requests**: the page has a CSP limited to `'self'`. If you see requests to
  anything other than the local server, do not use that copy.

## Verify or integrity failures

- `verify-package` exits 5 when a file is missing or its hash differs. A mismatch can come
  from a bad copy to the external drive, a failing drive, or a modified file. Compare
  sizes, copy again, or restore from `backups/`.
- `SHA256SUMS` uses paths relative to the `DOOMSDAY` directory. Run the verifier from
  that directory or pass the directory as the argument.

## Data and privacy

- There is no telemetry or crash upload to disable. If a diagnostic report is requested,
  copy the text from `doomsday diagnostics` yourself and read it before sharing.
- Conversations are plain JSON readable by any user on the machine; the app does not
  encrypt them and does not claim protection against a compromised host.
