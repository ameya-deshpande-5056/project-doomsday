#include "kb_ingest.hpp"
#include "kb_extract.hpp"
#include "sha256.hpp"
#include "util.hpp"

#include <filesystem>

namespace fs = std::filesystem;

namespace dd {

namespace {

std::string file_ext(const std::string& mime, const std::string& kind, const std::string& path) {
    std::string ext = to_lower(fs::path(path).extension().string());
    if (ext.size() >= 2 && ext.size() <= 8 && ext.find('/') == std::string::npos) return ext;
    if (mime.find("pdf") != std::string::npos) return ".pdf";
    if (mime.find("epub") != std::string::npos) return ".epub";
    if (kind == "html") return ".html";
    if (kind == "markdown") return ".md";
    if (kind == "json") return ".json";
    if (kind == "csv") return ".csv";
    return ".bin";
}

std::string domain_from_url(const std::string& url) {
    size_t p = url.find("://");
    if (p == std::string::npos) return "";
    size_t start = p + 3;
    size_t end = url.find('/', start);
    std::string host = end == std::string::npos ? url.substr(start) : url.substr(start, end - start);
    // strip userinfo and port
    size_t at = host.rfind('@');
    if (at != std::string::npos) host = host.substr(at + 1);
    size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    return to_lower(host);
}

std::string kind_from(const KbExtracted& ex) {
    if (ex.method == "html") return "html";
    if (ex.method == "markdown") return "markdown";
    if (ex.method == "pdf-basic-zlib") return "pdf";
    if (ex.method == "epub-zip") return "epub";
    if (ex.method == "csv") return "csv";
    if (ex.method == "json") return "json";
    if (ex.method == "code") return "code";
    return "text";
}

bool embed_chunks(const Embedder* embedder, const KbConfig& cfg, const std::vector<KbChunk>& chunks,
                  std::vector<std::vector<float>>& out, std::string& err) {
    out.clear();
    if (!embedder) {
        err = "no embedder configured";
        return false;
    }
    out.resize(chunks.size());
    size_t batch = static_cast<size_t>(std::max(1, cfg.batch_size));
    for (size_t start = 0; start < chunks.size(); start += batch) {
        size_t end = std::min(chunks.size(), start + batch);
        std::vector<std::string> texts;
        for (size_t i = start; i < end; ++i) texts.push_back(chunks[i].text);
        std::vector<std::vector<float>> vecs;
        if (!embedder->embed(texts, vecs, &err)) return false;
        if (vecs.size() != texts.size()) {
            err = "embedder returned an unexpected number of vectors";
            return false;
        }
        for (size_t i = 0; i < vecs.size(); ++i) out[start + i] = std::move(vecs[i]);
    }
    return true;
}

} // namespace

IngestResult kb_ingest_bytes(KnowledgeStore& store, const std::string& bytes,
                             const IngestOptions& opts_in, const Embedder* embedder,
                             const KbConfig& cfg) {
    IngestResult res;
    IngestOptions opts = opts_in;
    std::string err;
    if (!store.init(&err)) { res.error = err; return res; }

    // Resolve or create the collection.
    KbCollection coll;
    if (opts.collection.empty()) opts.collection = "general";
    if (!store.find_collection(opts.collection, coll, nullptr)) {
        if (!store.create_collection(coll, opts.collection, "", &err)) { res.error = err; return res; }
    }

    std::string hash = Sha256::hex(bytes);
    KbDocument existing;
    bool has_existing = false;
    if (!opts.url.empty() && store.find_document_by_url(opts.url, existing)) has_existing = true;

    if (has_existing && existing.content_hash == hash) {
        res.ok = true;
        res.unchanged = true;
        res.doc_id = existing.id;
        res.chunks = existing.chunk_count;
        return res;
    }
    if (!has_existing) {
        KbDocument same;
        if (store.find_document_by_hash(hash, same)) {
            res.ok = true;
            res.duplicate = true;
            res.doc_id = same.id;
            res.warning = "duplicate content already stored as " + same.id;
            return res;
        }
    }

    KbExtracted ex = kb_extract_document(bytes, opts.mime_type.empty() ? opts.url : opts.mime_type, opts.title);
    if (!ex.ok) {
        res.error = "extraction failed: " + ex.error;
        return res;
    }
    std::vector<KbChunk> chunks = kb_chunk_document(ex, cfg.chunk);
    if (chunks.empty()) {
        res.error = "extraction produced no usable text";
        return res;
    }

    std::vector<std::vector<float>> vectors;
    std::string embed_err;
    bool embedded = embed_chunks(embedder, cfg, chunks, vectors, embed_err);
    std::string embedder_name = embedder ? embedder->profile().name : "";
    if (!embedded) {
        vectors.clear();
        embedder_name.clear();
        res.retrieval_mode = "sparse-only";
        res.warning = "embedding unavailable (" + embed_err + "); chunks stored for keyword-only retrieval";
    }

    KbDocument doc;
    std::string now = iso_utc_now();
    doc.collection_id = coll.id;
    doc.title = ex.title.empty() ? (opts.title.empty() ? (opts.url.empty() ? "Untitled document" : opts.url) : opts.title) : ex.title;
    if (!opts.title.empty() && ex.title.empty()) doc.title = opts.title;
    doc.url = opts.url;
    doc.domain = domain_from_url(opts.url);
    doc.author = ex.author.empty() ? opts.author : ex.author;
    doc.publication_date = ex.publication_date.empty() ? opts.publication_date : ex.publication_date;
    doc.license = ex.license.empty() ? opts.license : ex.license;
    doc.retrieval_date = opts.retrieval_date.empty() ? now : opts.retrieval_date;
    doc.mime_type = ex.mime;
    doc.http_status = opts.http_status;
    doc.content_hash = hash;
    doc.extraction_method = ex.method;
    doc.acquisition_status = opts.acquisition_status;
    doc.kind = kind_from(ex);
    doc.bytes = bytes.size();
    doc.tags = opts.tags;

    bool updating = has_existing;
    if (updating) {
        doc.id = existing.id;
        doc.created_at = existing.created_at;
        doc.version = existing.version + 1;
        doc.updated_at = now;
        // Preserve the previous version files without overwriting them.
        std::string old_orig = path_join(store.root(), existing.original_path);
        std::string old_norm = path_join(store.root(), existing.normalized_path);
        std::string vdir_rel = "versions/" + existing.id + "-v" + std::to_string(existing.version);
        make_dirs(path_join(store.root(), vdir_rel));
        std::error_code ec;
        std::string archived_orig = vdir_rel + "/original" + fs::path(existing.original_path).extension().string();
        std::string archived_norm = vdir_rel + "/normalized.txt";
        if (fs::is_regular_file(old_orig, ec)) fs::copy_file(old_orig, path_join(store.root(), archived_orig), fs::copy_options::overwrite_existing, ec);
        if (fs::is_regular_file(old_norm, ec)) fs::copy_file(old_norm, path_join(store.root(), archived_norm), fs::copy_options::overwrite_existing, ec);
        KbDocumentVersion v;
        v.doc_id = existing.id;
        v.version = existing.version;
        v.content_hash = existing.content_hash;
        v.retrieved_at = existing.retrieval_date;
        v.original_path = archived_orig;
        v.normalized_path = archived_norm;
        v.status = "replaced";
        store.log_version(v, nullptr);
    } else {
        doc.id = "doc-" + hash.substr(0, 16);
        // Extremely unlikely collision: add suffix if a different id exists.
        KbDocument tmp;
        if (store.get_document(doc.id, tmp, nullptr)) doc.id = "doc-" + hash.substr(0, 12) + "-" + timestamp_for_id();
        doc.created_at = now;
        doc.updated_at = now;
        doc.version = 1;
    }

    std::string ext = file_ext(ex.mime, doc.kind, opts.url);
    std::string orig_rel = "originals/" + doc.id + ext;
    std::string norm_rel = "normalized/" + doc.id + ".txt";
    doc.original_path = orig_rel;
    doc.normalized_path = norm_rel;
    if (!write_file_atomic(path_join(store.root(), orig_rel), bytes, &err)) { res.error = err; return res; }
    if (!write_file_atomic(path_join(store.root(), norm_rel), ex.text, &err)) { res.error = err; return res; }

    bool ok;
    if (updating) {
        ok = store.replace_document(doc, chunks, vectors, embedder_name, &err);
        res.updated = ok;
    } else {
        ok = store.insert_document(doc, chunks, vectors, embedder_name, &err);
        res.added = ok;
    }
    if (!ok) { res.error = err; return res; }

    if (!updating) {
        KbDocumentVersion v;
        v.doc_id = doc.id;
        v.version = doc.version;
        v.content_hash = doc.content_hash;
        v.retrieved_at = doc.retrieval_date;
        v.original_path = doc.original_path;
        v.normalized_path = doc.normalized_path;
        v.status = "stored";
        store.log_version(v, nullptr);
    } else {
        KbDocumentVersion v;
        v.doc_id = doc.id;
        v.version = doc.version;
        v.content_hash = doc.content_hash;
        v.retrieved_at = doc.retrieval_date;
        v.original_path = doc.original_path;
        v.normalized_path = doc.normalized_path;
        v.status = "stored";
        store.log_version(v, nullptr);
    }

    res.ok = true;
    res.doc_id = doc.id;
    res.chunks = static_cast<int>(chunks.size());
    res.embedded = embedded ? static_cast<int>(vectors.size()) : 0;
    return res;
}

IngestResult kb_ingest_file(KnowledgeStore& store, const std::string& path,
                            const IngestOptions& opts_in, const Embedder* embedder,
                            const KbConfig& cfg) {
    IngestResult res;
    IngestOptions opts = opts_in;
    std::string abs = absolute_path(expand_user(path));
    std::string bytes, err;
    if (!read_file(abs, bytes, &err)) { res.error = err; return res; }
    if (opts.title.empty()) opts.title = fs::path(abs).filename().string();
    if (opts.mime_type.empty()) opts.mime_type = kb_detect_mime(abs, "", bytes);
    if (opts.acquisition_status == "imported") opts.acquisition_status = "imported";
    if (opts.url.empty()) opts.url = "file://" + abs;
    res = kb_ingest_bytes(store, bytes, opts, embedder, cfg);
    return res;
}

} // namespace dd
