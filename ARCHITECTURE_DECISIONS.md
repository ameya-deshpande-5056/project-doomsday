# Architecture Decisions

Format: ID, decision, context, consequences. These decisions are revisited only with
evidence.

## ADR-001: Qt 6 Widgets instead of QML for the desktop GUI

- **Context:** The requirement suggests Qt 6 + QML "where appropriate". The development
  and target environment (Linux Mint 22.3) has Qt 6.4.2 Widgets development files
  installed but **no Qt Quick/QML development package**, and recovery machines must not
  depend on installing packages.
- **Decision:** Build the GUI with C++20 and Qt 6 Widgets (`QStackedWidget` pages,
  `QTableWidget`, `QPlainTextEdit`, `QThread`), not QML.
- **Consequences:** The GUI builds and runs with the available Qt packages; native look
  and full keyboard/mouse behavior; less animation flexibility. If a QML toolchain is
  present later, QML views can be added without changing the core, which has no Qt
  dependency.

## ADR-002: Vendor and pin llama.cpp; use only its public `llama.h` API

- **Context:** Normal operation must never download llama.cpp. API churn is high.
- **Decision:** Vendor the upstream snapshot at commit
  `557d16642f31c0de2a1781b6b5a2d9ab403e83c3` (2026-12-15) under `third_party/llama.cpp`,
  build static targets offline, use the current extended batch API
  (`llama_batch_ext_*`, `llama_process`) and sampler chains rather than deprecated
  helpers. No patches are applied.
- **Consequences:** Reproducible pin; only `llama.h` is included from core code; updating
  is a deliberate source swap + test run. The old deprecated batch helpers are avoided
  and the build has no deprecation warnings. GGUF architecture coverage is fixed to this
  snapshot; this is reported in inspect output.

## ADR-003: Own read-only GGUF parser separate from llama.cpp

- **Context:** Model discovery, compatibility diagnostics and RAM estimation must work
  without loading weights (which can exhaust memory), and the registry must be usable
  even if inference fails.
- **Decision:** Implement a small independent GGUF v2/v3 metadata + tensor-table parser
  in `src/core/gguf.cpp`, opening files read-only, with bounds checks and explicit
  limits. Parameter counts come from tensor dimensions; memory estimates use metadata.
- **Consequences:** Inspection is fast and safe; no write path exists to model files.
  It does not validate weight data (that is only detected at load time). Arrays are
  counted but not stored, so per-layer array metadata (for example per-layer KV heads)
  yields an "unknown" KV estimate instead of a guess.

## ADR-004: Dependency-free JSON and SHA-256 in core

- **Context:** The CLI must not require Qt; adding a third-party JSON library or a
  crypto library adds vendoring/license/build work for little gain.
- **Decision:** Implement a compact JSON parser/serializer and FIPS 180-4 SHA-256 in
  `src/core/json.*` and `src/core/sha256.*`, tested against standard SHA-256 vectors and
  the system `sha256sum` output for the fixture model.
- **Consequences:** No new dependency; JSON is a generic value model (good enough for
  config/conversations); SHA-256 is one well-known implementation and is not intended for
  side-channel-sensitive use. Integrity verification is correct as tested. Do not use it
  as a security boundary against a compromised host.

## ADR-005: All data in a documented user data directory

- **Context:** User ownership and recoverability require plain, exportable formats.
- **Decision:** `~/.local/share/doomsday` (override `DOOMSDAY_DATA_DIR` or `--data-dir`)
  holds `config.json`, `profiles/`, `conversations/*.json`, `knowledge/`. Conversation
  format is `doomsday.conversation.v1` with explicit version field; Markdown export is
  human-readable; imports never overwrite an existing conversation id. Writes are
  atomic (`.tmp` + rename).
- **Consequences:** Backup/restore is a folder copy; no database. Conversation files and
  config are plain text and not encrypted (documented).

## ADR-006: Per-model profile keyed by sanitized model filename

- **Context:** Different models need different context lengths (a 128k metadata context
  would exhaust RAM) and sampling. Keys must be stable if a drive mounts at a different
  path.
- **Decision:** Store profile JSON under `profiles/<sanitized basename without .gguf>.json`;
  merge over global defaults; apply it in CLI commands and GUI. CLI flags override both.
- **Consequences:** Profiles survive path changes but two files with the same basename
  share a profile. Reset by deleting the profile file (`profile reset`).

## ADR-007: Memory pre-check before loading

- **Context:** Loading a model larger than available RAM can freeze the machine.
- **Decision:** Estimate memory (file bytes via mmap + f16 KV cache estimate + 128 MiB
  overhead), compare with `MemAvailable`, and refuse with numbers unless
  `allow_ram_overcommit=true` (or user confirms in the GUI). Clearly label estimates.
- **Consequences:** Users get actionable errors and the `--ctx` control; a rough estimate
  can be wrong (actual memory higher) and mmap does not reserve RAM up front. The
  estimator is intentionally conservative about labelling unknowns.

## ADR-008: Native engine processes prompt in chunks and rebuilds context per turn

- **Context:** Prompt processing in one batch with large contexts can fail or use excess
  memory; KV-cache reuse across turns adds complexity and error modes.
- **Decision:** `n_batch = min(n_ctx, 512)`, decode prompt chunk by chunk, request logits
  only for the final prompt token, clear KV memory before each generation, and rebuild
  the full chat prompt from saved messages each turn. Cancel by atomic flag, checked
  between tokens and via llama.cpp's abort callback during decode.
- **Consequences:** Simple, reliable multi-turn behavior and prompt editing; repeated
  prompt processing costs time on long conversations. Cancellation is cooperative and
  cannot interrupt a single long CPU kernel immediately.

## ADR-009: Stream UTF-8 safely by holding incomplete byte sequences

- **Context:** Token pieces can split a multi-byte UTF-8 character; printing piece-by-piece
  can produce invalid text in terminals and Qt.
- **Decision:** `Utf8Streamer` buffers trailing incomplete sequences until the next piece
  or flush.
- **Consequences:** Terminal output and GUI text are valid UTF-8. Memory held is at most
  a few bytes.

## ADR-010: Application-level network isolation with seccomp on IP socket creation

- **Context:** Requirement asks for no unsolicited outbound connections and an optional
  application-level network isolation mode, plus a way to audit it. Blocking all sockets
  would break X11/Wayland for the GUI.
- **Decision:** On Linux x86_64/aarch64 install a seccomp-BPF filter that returns `EACCES`
  for `socket()` with `AF_INET`, `AF_INET6`, `AF_PACKET`; leave `AF_UNIX` allowed. No
  network library is linked. Provide `network-audit` (selftest + loaded-library scan +
  instructions) and an `strace`-based automated test showing zero network syscalls in
  normal isolated inference.
- **Consequences:** Strong in-process barrier for IP sockets without root; does not stop
  inherited sockets, other processes, or a compromised host; not a sandbox. This is
  documented plainly, and no anonymity claim is made. Windows/macOS report "not
  supported".

## ADR-011: wllama 4.0.0 vendored for the browser backend instead of a new binding

- **Context:** wllama already solved llama.cpp WASM + SIMD + WebGPU + workers + memory
  sharding; Emscripten is not installed here.
- **Decision:** Vendor the pinned npm package and its prebuilt `wllama.wasm`; build a
  small local UI on top; no CDN imports; strict CSP; local HTTP server with COOP/COEP.
  Local files are loaded via `File`/`Blob`; the chosen File System Access handle is
  remembered in IndexedDB where supported.
- **Consequences:** Working browser inference with real measured output; browser
  memory/performance constraints remain; rebuilding the WASM requires an environment
  not bundled here. Browser remains a secondary backend, never the sole one.

## ADR-012: WASI treated as experimental, following upstream recipe

- **Context:** Upstream llama.cpp now documents a WASI build, contrary to the initial
  assumption. WASI lacks `llama-common`, uses a distinct SDK/toolchain, needs Wasmtime
  exceptions and preopened directories.
- **Decision:** Keep WASI out of the default build; provide a build script and a
  feasibility report documenting actual attempts/results and limits; never route
  primary inference through it.
- **Consequences:** A failed or unavailable WASI environment does not affect the native
  app. See `docs/wasi-feasibility.md` for the evidence status.

## ADR-013: Knowledge library started as plain text extraction + literal search

- **Context:** Offline document access without external embeddings/vector databases;
  PDF/EPUB extraction and RAG were initially out of scope.
- **Decision (superseded in part by ADR-018):** Implement TXT/MD/HTML/ORG/RST listing,
  extraction and case-insensitive literal search, recomputed from originals. The
  inference engine does not depend on the library. PDF/EPUB extraction and local RAG
  (hybrid retrieval, citations, conflict detection) were later implemented in the `kb`
  subsystem (see ADR-018 and `docs/knowledge-library.md`); the simple `knowledge`
  command still covers only the basic file types.
- **Consequences:** Useful even with no LLM; no opaque index to corrupt for the simple
  library; PDF/EPUB ingestion is available through `doomsday kb import`.

## ADR-014: GUI inference on a worker thread, CLI independent of Qt

- **Context:** Token generation blocks; a broken GUI must not block inference.
- **Decision:** `doomsday` links only `doomsday_core`; `doomsday-gui` adds Qt Widgets and
  runs inference on `ChatWorker` in a dedicated `QThread`, passing a `ChatRequest`
  metatype; cancellation is an atomic request; the GUI never formats model output as
  commands or executes it. Verification hashing runs with `QtConcurrent::run`.
- **Consequences:** Responsive GUI; CLI remains usable if Qt or display fails. GUI worker
  reloads a model when path/ctx/threads/GPU options change.

## ADR-015: No Electron, Docker, automatic startup, or background service

- **Context:** Requirements forbid these as mandatory and value portability.
- **Decision:** Native binaries + local files only; no installer, daemon, auto-start,
  network listener (except the user-started local-only Python server for the browser
  backend), or Electron runtime.
- **Consequences:** Nothing runs in the background; uninstall is deleting files. The
  browser backend needs a local static server for module workers.

## ADR-016: Generic (non-native) release build for the preservation package

- **Context:** `-march=native` binaries can crash on other CPUs.
- **Decision:** Development builds default to `GGML_NATIVE=ON` for speed; the DOOMSDAY package build
  script compiles its own `build-portable` with `GGML_NATIVE=OFF`, static llama.cpp, and
  bundles the GUI's Qt libraries when possible. Source and exact flags are preserved so
  a faster native build can be made on the target machine.
- **Consequences:** Slight performance loss on the packaging machine; wider CPU
  compatibility. Bit-for-bit reproducibility is not claimed.

## ADR-017: Local-only browser server with explicit COOP/COEP headers

- **Context:** Browser multithreading needs cross-origin isolation; arbitrary static
  servers may not send headers; exposing a server to a network is a risk.
- **Decision:** Ship `browser/serve.py` using Python stdlib, binding to `127.0.0.1`,
  serving only the browser folder, adding COOP/COEP/CORP headers, with optional read-only
  `/models/` mapping solely for automated tests. Document fallback behavior without
  headers and that exposing it on a network is not intended.
- **Consequences:** Offline browser multithreading works with only Python; no external
  dependencies; server is a user-started, loopback-only process.

## ADR-018: Local knowledge base is SQLite-backed and optional

Date: 2026-12-15

Status: Accepted

Context: DOOMSDAY needs optional connected knowledge acquisition and offline RAG without
a mandatory vector database or hosted embedding service.

Decision: Store document metadata, chunks, FTS5 sparse index, embedding vectors and
source/sync provenance in a single SQLite database under the knowledge directory.
Use local embedders (built-in hash or a GGUF model) and optional local reranking.
Original documents and normalized text are preserved as files so indexes can be rebuilt.

Consequences: The retrieval subsystem works offline, is portable with the preservation
package, and remains independent of the LLM. Vector spaces are recorded per embedding
model; changing models requires re-indexing.
