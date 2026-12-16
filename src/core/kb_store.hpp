// PROJECT DOOMSDAY - portable SQLite knowledge store (documents, chunks, FTS5 index,
// embeddings, provenance, collections, sources and synchronization history).
// Originals and normalized text are stored as plain files next to the database, so the
// vector/FTS indexes can always be rebuilt from them.
#pragma once

#include "kb_chunk.hpp"
#include "kb_embed.hpp"
#include "json.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct sqlite3;

namespace dd {

struct KbConfig {
    EmbedderProfile embedder;
    ChunkOptions chunk;
    int top_k = 6;
    int candidate_k = 30;
    int rerank_depth = 20;
    int context_chars = 3000;
    int max_per_doc = 2;
    int batch_size = 8;
    double dense_weight = 0.5;
    double min_score = 0.0;
    bool rerank = true;
    std::string search_command;   // optional external search command (explicit user config)

    Json to_json() const;
    static KbConfig from_json(const Json& j);
};

struct KbCollection {
    std::string id;
    std::string name;
    std::string description;
    std::string created_at;
};

struct KbDocument {
    std::string id;
    std::string collection_id;
    std::string title;
    std::string url;
    std::string domain;
    std::string author;
    std::string publication_date;
    std::string retrieval_date;
    std::string mime_type;
    int http_status = 0;
    std::string content_hash;
    std::string extraction_method;
    std::string license;
    std::string acquisition_status;  // acquired, imported, changed, duplicate-skipped, ...
    std::string kind;                // html, pdf, epub, markdown, text, csv, json, code
    uint64_t bytes = 0;
    std::string tags;
    int version = 1;
    std::string original_path;       // relative to library root
    std::string normalized_path;     // relative to library root
    std::string created_at;
    std::string updated_at;
    int chunk_count = 0;
};

struct KbDocumentVersion {
    int id = 0;
    std::string doc_id;
    int version = 1;
    std::string content_hash;
    std::string retrieved_at;
    std::string original_path;
    std::string normalized_path;
    std::string status;
};

struct KbChunkRecord {
    int id = 0;
    std::string doc_id;
    int ordinal = 0;
    std::string text;
    std::string heading;
    std::string location;
    int page = 0;
    int line_start = 0;
    int line_end = 0;
    size_t char_start = 0;
    size_t char_end = 0;
    std::string chunk_hash;
    // Denormalized document fields filled by fetch_chunks().
    std::string doc_title;
    std::string doc_url;
    std::string doc_author;
    std::string doc_publication_date;
    std::string doc_retrieval_date;
    std::string doc_kind;
    std::string doc_license;
    std::string collection_id;
};

struct KbSource {
    std::string id;
    std::string collection_id;
    std::string type;             // page, feed, sitemap, crawl, repo
    std::string url;
    std::string settings_json;
    std::string last_sync_at;
    std::string etag;
    std::string last_modified;
    std::string last_hash;
    std::string status;
    std::string created_at;
};

struct KbSyncLog {
    int id = 0;
    std::string source_id;
    std::string started_at;
    std::string finished_at;
    std::string status;
    std::string details;
};

struct KbSparseHit {
    int chunk_id = 0;
    double score = 0.0;
};

struct KbEmbeddingRow {
    int chunk_id = 0;
    std::string doc_id;
    std::string collection_id;
    std::string blob;
};

struct KbStoreStats {
    int collections = 0;
    int documents = 0;
    int chunks = 0;
    int versions = 0;
    int sources = 0;
    int embedding_rows = 0;
    uint64_t db_bytes = 0;
    uint64_t library_bytes = 0;
};

class KnowledgeStore {
public:
    explicit KnowledgeStore(std::string root);
    ~KnowledgeStore();
    KnowledgeStore(const KnowledgeStore&) = delete;

    const std::string& root() const { return root_; }
    std::string db_path() const;
    std::string originals_dir() const;
    std::string normalized_dir() const;
    std::string versions_dir() const;
    std::string config_path() const;

    bool open(std::string* err = nullptr);
    void close();
    bool is_open() const { return db_ != nullptr; }
    bool init(std::string* err = nullptr);
    bool integrity_check(std::string* detail = nullptr);

    bool load_config(KbConfig& out, std::string* err = nullptr) const;
    bool save_config(const KbConfig& cfg, std::string* err = nullptr) const;

    // Collections.
    bool create_collection(KbCollection& out, const std::string& name, const std::string& description,
                           std::string* err = nullptr);
    std::vector<KbCollection> list_collections(std::string* err = nullptr);
    bool find_collection(const std::string& id_or_name, KbCollection& out, std::string* err = nullptr);
    bool delete_collection(const std::string& id_or_name, bool delete_documents, std::string* err = nullptr);

    // Documents.
    std::vector<KbDocument> list_documents(const std::string& collection_id = "",
                                           std::string* err = nullptr);
    bool get_document(const std::string& id, KbDocument& out, std::string* err = nullptr);
    bool find_document_by_url(const std::string& url, KbDocument& out);
    bool find_document_by_hash(const std::string& hash, KbDocument& out);
    bool insert_document(const KbDocument& doc, const std::vector<KbChunk>& chunks,
                         const std::vector<std::vector<float>>& embeddings,
                         const std::string& embedder_name, std::string* err = nullptr);
    bool replace_document(const KbDocument& doc, const std::vector<KbChunk>& chunks,
                          const std::vector<std::vector<float>>& embeddings,
                          const std::string& embedder_name, std::string* err = nullptr);
    bool log_version(const KbDocumentVersion& v, std::string* err = nullptr);
    std::vector<KbDocumentVersion> list_versions(const std::string& doc_id, std::string* err = nullptr);
    bool delete_document(const std::string& id, std::string* err = nullptr);
    bool update_document_metadata(const KbDocument& doc, std::string* err = nullptr);

    bool get_chunk(int chunk_id, KbChunkRecord& out, std::string* err = nullptr);
    std::vector<KbChunkRecord> fetch_chunks(const std::vector<int>& ids, std::string* err = nullptr);
    std::vector<KbChunkRecord> document_chunks(const std::string& doc_id, std::string* err = nullptr);
    std::vector<KbSparseHit> sparse_search(const std::string& query, const std::vector<std::string>& collection_ids,
                                           int limit, std::string* err = nullptr);
    std::vector<KbEmbeddingRow> load_embeddings(const std::string& model,
                                                const std::vector<std::string>& collection_ids,
                                                std::string* err = nullptr);
    int count_embeddings(const std::string& model);
    bool clear_index(const std::string& doc_id, std::string* err = nullptr);

    // Sources and sync log.
    bool save_source(const KbSource& s, std::string* err = nullptr);
    std::vector<KbSource> list_sources(std::string* err = nullptr);
    bool get_source(const std::string& id, KbSource& out);
    bool add_sync_log(const std::string& source_id, const std::string& started_at,
                      const std::string& finished_at, const std::string& status,
                      const std::string& details, std::string* err = nullptr);
    std::vector<KbSyncLog> list_sync_log(const std::string& source_id = "", int limit = 50,
                                         std::string* err = nullptr);

    KbStoreStats stats(std::string* err = nullptr);
    bool export_library(const std::string& dir, std::string* err = nullptr);
    bool import_library(const std::string& dir, bool force, std::string* err = nullptr);

private:
    bool exec(const std::string& sql, std::string* err = nullptr);
    std::string root_;
    sqlite3* db_ = nullptr;
};

std::string kb_make_collection_id(const std::string& name);
std::string kb_new_source_id();

} // namespace dd
