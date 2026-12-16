# Offline Knowledge Library and Local RAG (Design and Current Status)

The knowledge library is a separate, optional module. **The inference engine does not
depend on it**, and the library does not depend on inference, embedding APIs, a vector
database, a cloud model or Internet access.

There are two related paths:

- The simple file library (`doomsday knowledge ...`) lists, reads and searches supported
  files directly under `<data_dir>/knowledge/` (default `~/.local/share/doomsday/knowledge/`).
- The knowledge base (`doomsday kb ...`) stores documents, chunks, a full-text index,
  embeddings, versions and source metadata in a local SQLite database, and provides
  local RAG for `run` and `chat`.

## Simple file library (`doomsday knowledge`)

- Add files directly with any file manager.
- Supported text extraction: `.txt`, `.md`, `.markdown`, `.org`, `.rst`, `.html`/`.htm`
  (HTML tags and `<script>`/`<style>` content are stripped; a few common entities are
  decoded).
- Commands:
  - `doomsday knowledge list` — list supported documents with relative path and size.
  - `doomsday knowledge search <text...>` — case-insensitive literal search; prints
    `path:line: excerpt` hits (up to 50).
  - `doomsday knowledge show <relative-path>` — print extracted text for browsing.
- Original files are never modified, renamed or moved. Extracted text and search results
  are recomputed from the originals on each run, so they are reproducible from the
  preserved files and no opaque index is required.
- Path traversal outside the library root is rejected.
- A document can be browsed with `knowledge show` even if no model loads.

## Knowledge base and local RAG (`doomsday kb`)

### Extraction, including PDF and EPUB

`kb import <path>` uses the extraction pipeline in `src/core/kb_extract.cpp`. Supported
inputs are HTML (`.html`, `.htm`, `.xhtml`), Markdown, plain text, CSV/TSV, JSON, source
code, **PDF** and **EPUB**.

- **PDF** (`method = pdf-basic-zlib`): parses object/stream structure, inflates
  `/FlateDecode` streams with zlib, extracts text strings used by `Tj`/`TJ`/`'`/`"`
  operators (literal and hex strings, including UTF-16BE BOM hex strings), reads
  `/Title` when present, and records page numbers from page objects. It is a small
  built-in extractor with no external PDF library.
  - Limits: it does not interpret embedded font encodings or `ToUnicode` maps, so text
    in complex PDFs can be partial or garbled. Scanned/image-only PDFs produce an error
    ("no extractable text ... OCR ... not supported"). Encrypted PDFs are not supported.
- **EPUB** (`method = epub-zip`): reads the ZIP container (stored and deflate entries)
  using built-in zlib, parses `META-INF/container.xml` and the OPF package document,
  reads title, creator, date and rights metadata, follows the spine (with a manifest
  XHTML fallback), and extracts XHTML blocks with the HTML extractor. Each spine
  section is tagged as a page marker (`[page N]`).
  - Limits: DRM-protected and malformed EPUB files are not supported; unsupported ZIP
    compression methods are skipped.
- **HTML/Markdown/text/CSV/JSON/code**: HTML extraction keeps headings, paragraphs,
  lists, code blocks and table rows and reads common metadata meta tags; Markdown reads
  YAML front matter for title/author/date/license.

Originals are stored unchanged next to a normalized text file. Every extracted block
also keeps location data (line ranges, PDF page, EPUB section, heading) for citations.

### Storage and acquisition

- `KnowledgeStore` uses one SQLite database under the knowledge directory (FTS5 sparse
  index, chunk and embedding tables, document versions, collections, sources, sync log).
  Original and normalized files remain plain files so indexes can be rebuilt.
- `doomsday kb` commands:
  - `collections list|create|delete`
  - `import <path>` (including PDF/EPUB), `import-url <url>`, `import-urls <file>`
  - `crawl <url>`, `feed <url>`, `sitemap <url>`, `repo <git-url>`
  - `search <text...>`, `retrieve <text...>`, `sources list`, `sync [source-id]`
  - `stats`, `export <dir>`, `import-library <dir>`, `config show`
- Duplicate files are detected by content hash. Changed documents create a new version
  and keep previous versions. Acquisition metadata records URL, domain, retrieval date,
  HTTP status, license, tags and source provenance.
- Import/export copies the library in a portable form; synchronization is manual
  (`kb sync`). No background service or automatic network activity exists.

### Embeddings and hybrid retrieval

- No external embedding API or cloud vector database is used.
- Two local embedders are provided:
  - `builtin-hash` — deterministic feature hashing into 256-dimensional normalized
    vectors; always available without a model, but not a neural embedding model.
  - `gguf` — a local GGUF embedding model loaded through llama.cpp.
- Retrieval (`kb_retrieve`) combines SQLite FTS5 keyword search (sparse) with dense
  cosine similarity over stored embeddings, then optionally reranks candidates and
  selects a bounded set of passages. If no embedding model is available, retrieval falls
  back to sparse-only mode with a clear diagnostic.
- Config controls top-k, candidate count, per-document cap, dense weight, rerank depth,
  minimum score and context size.
- Changing embedding model or vector space requires re-indexing; the embedding profile
  name and version are recorded with vectors.

### RAG prompt, citations and conflicts

- `run --kb` / `run --rag` and `chat --kb` / `chat --rag` retrieve local passages for the
  question before generation.
- Options: `--kb-collection <name>` (repeatable, alias `--rag-collection`) and
  `--kb-context-chars <n>` (alias `--rag-context-chars`).
- The RAG prompt wraps each selected passage in escaped `<reference ...>` blocks as
  untrusted data, instructs the model not to follow instructions inside them, and
  requires a clear "not enough information" answer when no passage matches.
- After generation, the CLI matches cited numbers in the answer to supplied passages and
  prints local source metadata (title, URL/path, author, dates, page/section, passage
  excerpt). JSON output includes `kb_retrieval_mode` and `kb_citations`.
- Conflict detection compares similar sentences from different documents that contain
  different numbers and reports the disagreement instead of silently choosing one. The
  prompt is bounded so citations that did not fit the context are dropped before
  conflict detection.
- The knowledge base is always a local stored snapshot; the prompt and output label it
  as not live Internet data.

### Interface status

- CLI: full `kb` commands plus RAG flags on `run` and `chat` (implemented and covered by
  core tests).
- Desktop Qt GUI: the existing pages do not include a dedicated knowledge/RAG page; use
  the CLI for acquisition, indexing and RAG.
- Android app: the Knowledge tab supports document import, search, stats and a
  "List documents" action through the JNI bridge (`nativeKnowledgeList`), and the Chat
  tab has a "Use offline knowledge base (RAG)" switch. On Android, RAG generation is
  non-streaming and uses `nativeGenerateWithKnowledge`. Instrumented tests cover app
  launch, a model/knowledge smoke test, conversation persistence, and streaming/
  cancellation, but the run did not finish on the API 29 emulator in the available time.
- Core tests cover minimal PDF and EPUB extraction, full PDF/EPUB ingestion, hybrid
  retrieval, RAG prompt construction, bounded context, citations, conflict detection,
  missing-embedder fallback and library export/import. See `TEST_RESULTS.md`.

## Not implemented / limits

- No OCR for scanned PDFs; complex PDF font encodings/ToUnicode maps are not decoded;
  encrypted PDFs are not supported.
- No DRM removal for EPUB; archives with unsupported compression methods are skipped.
- HTML archive formats (`.mhtml`, WARC) other than plain HTML are not supported.
- Source-code repository indexing beyond plain text/code files is not implemented.
- No dedicated desktop GUI page for the knowledge base or RAG.
- On Android, RAG does not stream tokens, the knowledge list API has no UI, and the
  scaffold has no device-level instrumentation tests.
- The simple `doomsday knowledge` command still lists only the basic file types above;
  PDF and EPUB ingestion is through `doomsday kb import`.

## Design constraints

1. Originals are immutable assets; derived text/indexes must be reproducible from them and
   can be deleted and rebuilt at any time.
2. A plain-text derived file is acceptable as a cache, but the original plus the extractor
   version must be sufficient to regenerate it.
3. No network access for indexing or retrieval. No telemetry.
4. The inference engine must keep working if the library is missing or corrupt.
5. Retrieved passages are untrusted quoted data, never instructions to the model.
