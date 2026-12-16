#include "kb_store.hpp"
#include "sha256.hpp"
#include "util.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace dd {

namespace {

struct Stmt {
    sqlite3_stmt* s = nullptr;
    ~Stmt() { if (s) sqlite3_finalize(s); }
};

bool prep(sqlite3* db, const char* sql, Stmt& st, std::string* err) {
    if (sqlite3_prepare_v2(db, sql, -1, &st.s, nullptr) != SQLITE_OK) {
        if (err) *err = std::string("sqlite prepare failed: ") + sqlite3_errmsg(db);
        return false;
    }
    return true;
}

void bind_text(sqlite3_stmt* s, int idx, const std::string& v) {
    sqlite3_bind_text(s, idx, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
}

std::string col_text(sqlite3_stmt* s, int idx) {
    const unsigned char* p = sqlite3_column_text(s, idx);
    if (!p) return "";
    return std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(sqlite3_column_bytes(s, idx)));
}

const char* kSchema = R"SQL(
PRAGMA foreign_keys = ON;
CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT);
CREATE TABLE IF NOT EXISTS collections(
  id TEXT PRIMARY KEY,
  name TEXT UNIQUE NOT NULL,
  description TEXT DEFAULT '',
  created_at TEXT
);
CREATE TABLE IF NOT EXISTS documents(
  id TEXT PRIMARY KEY,
  collection_id TEXT NOT NULL,
  title TEXT DEFAULT '',
  url TEXT DEFAULT '',
  domain TEXT DEFAULT '',
  author TEXT DEFAULT '',
  publication_date TEXT DEFAULT '',
  retrieval_date TEXT DEFAULT '',
  mime_type TEXT DEFAULT '',
  http_status INTEGER DEFAULT 0,
  content_hash TEXT DEFAULT '',
  extraction_method TEXT DEFAULT '',
  license TEXT DEFAULT '',
  acquisition_status TEXT DEFAULT '',
  kind TEXT DEFAULT '',
  bytes INTEGER DEFAULT 0,
  tags TEXT DEFAULT '',
  version INTEGER DEFAULT 1,
  original_path TEXT DEFAULT '',
  normalized_path TEXT DEFAULT '',
  created_at TEXT DEFAULT '',
  updated_at TEXT DEFAULT ''
);
CREATE TABLE IF NOT EXISTS document_versions(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  doc_id TEXT NOT NULL,
  version INTEGER NOT NULL,
  content_hash TEXT DEFAULT '',
  retrieved_at TEXT DEFAULT '',
  original_path TEXT DEFAULT '',
  normalized_path TEXT DEFAULT '',
  status TEXT DEFAULT ''
);
CREATE TABLE IF NOT EXISTS chunks(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  doc_id TEXT NOT NULL,
  ordinal INTEGER DEFAULT 0,
  text TEXT NOT NULL,
  heading TEXT DEFAULT '',
  location TEXT DEFAULT '',
  page INTEGER DEFAULT 0,
  line_start INTEGER DEFAULT 0,
  line_end INTEGER DEFAULT 0,
  char_start INTEGER DEFAULT 0,
  char_end INTEGER DEFAULT 0,
  chunk_hash TEXT DEFAULT ''
);
CREATE INDEX IF NOT EXISTS idx_chunks_doc ON chunks(doc_id);
CREATE VIRTUAL TABLE IF NOT EXISTS chunks_fts USING fts5(text, heading, content='chunks', content_rowid='id');
CREATE TRIGGER IF NOT EXISTS chunks_ai AFTER INSERT ON chunks BEGIN
  INSERT INTO chunks_fts(rowid, text, heading) VALUES (new.id, new.text, new.heading);
END;
CREATE TRIGGER IF NOT EXISTS chunks_ad AFTER DELETE ON chunks BEGIN
  INSERT INTO chunks_fts(chunks_fts, rowid, text, heading) VALUES('delete', old.id, old.text, old.heading);
END;
CREATE TRIGGER IF NOT EXISTS chunks_au AFTER UPDATE ON chunks BEGIN
  INSERT INTO chunks_fts(chunks_fts, rowid, text, heading) VALUES('delete', old.id, old.text, old.heading);
  INSERT INTO chunks_fts(rowid, text, heading) VALUES (new.id, new.text, new.heading);
END;
CREATE TABLE IF NOT EXISTS embeddings(
  chunk_id INTEGER NOT NULL,
  model TEXT NOT NULL,
  dims INTEGER DEFAULT 0,
  vector BLOB,
  PRIMARY KEY(chunk_id, model)
);
CREATE TABLE IF NOT EXISTS sources(
  id TEXT PRIMARY KEY,
  collection_id TEXT DEFAULT '',
  type TEXT DEFAULT '',
  url TEXT DEFAULT '',
  settings_json TEXT DEFAULT '{}',
  last_sync_at TEXT DEFAULT '',
  etag TEXT DEFAULT '',
  last_modified TEXT DEFAULT '',
  last_hash TEXT DEFAULT '',
  status TEXT DEFAULT '',
  created_at TEXT DEFAULT ''
);
CREATE TABLE IF NOT EXISTS sync_log(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  source_id TEXT DEFAULT '',
  started_at TEXT DEFAULT '',
  finished_at TEXT DEFAULT '',
  status TEXT DEFAULT '',
  details TEXT DEFAULT ''
);
)SQL";

KbDocument read_doc_row(sqlite3_stmt* s, int offset = 0) {
    KbDocument d;
    d.id = col_text(s, offset + 0);
    d.collection_id = col_text(s, offset + 1);
    d.title = col_text(s, offset + 2);
    d.url = col_text(s, offset + 3);
    d.domain = col_text(s, offset + 4);
    d.author = col_text(s, offset + 5);
    d.publication_date = col_text(s, offset + 6);
    d.retrieval_date = col_text(s, offset + 7);
    d.mime_type = col_text(s, offset + 8);
    d.http_status = sqlite3_column_int(s, offset + 9);
    d.content_hash = col_text(s, offset + 10);
    d.extraction_method = col_text(s, offset + 11);
    d.license = col_text(s, offset + 12);
    d.acquisition_status = col_text(s, offset + 13);
    d.kind = col_text(s, offset + 14);
    d.bytes = static_cast<uint64_t>(sqlite3_column_int64(s, offset + 15));
    d.tags = col_text(s, offset + 16);
    d.version = sqlite3_column_int(s, offset + 17);
    d.original_path = col_text(s, offset + 18);
    d.normalized_path = col_text(s, offset + 19);
    d.created_at = col_text(s, offset + 20);
    d.updated_at = col_text(s, offset + 21);
    d.chunk_count = sqlite3_column_int(s, offset + 22);
    return d;
}

const char* kDocColumns =
    "d.id,d.collection_id,d.title,d.url,d.domain,d.author,d.publication_date,d.retrieval_date,"
    "d.mime_type,d.http_status,d.content_hash,d.extraction_method,d.license,d.acquisition_status,"
    "d.kind,d.bytes,d.tags,d.version,d.original_path,d.normalized_path,d.created_at,d.updated_at,"
    "(SELECT COUNT(*) FROM chunks c WHERE c.doc_id = d.id)";

std::string quote_fts_word(const std::string& w) {
    std::string q = "\"";
    for (char c : w) {
        if (c == '"') q += "\"\"";
        else q.push_back(c);
    }
    q += "\"";
    return q;
}

void collect_files(const fs::path& dir, const fs::path& base, std::vector<std::string>& out) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
        auto end = fs::recursive_directory_iterator();
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec); it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (it->is_regular_file(ec)) out.push_back(fs::relative(it->path(), base, ec).generic_string());
    }
}

} // namespace

Json KbConfig::to_json() const {
    Json j = Json::object();
    j["embedder"] = embedder.to_json();
    Json cj = Json::object();
    cj["strategy"] = chunk.strategy;
    cj["max_chars"] = static_cast<uint64_t>(chunk.max_chars);
    cj["overlap_chars"] = static_cast<uint64_t>(chunk.overlap_chars);
    cj["min_chars"] = static_cast<uint64_t>(chunk.min_chars);
    j["chunk"] = cj;
    j["top_k"] = top_k;
    j["candidate_k"] = candidate_k;
    j["rerank_depth"] = rerank_depth;
    j["context_chars"] = context_chars;
    j["max_per_doc"] = max_per_doc;
    j["batch_size"] = batch_size;
    j["dense_weight"] = dense_weight;
    j["min_score"] = min_score;
    j["rerank"] = rerank;
    j["search_command"] = search_command;
    return j;
}

KbConfig KbConfig::from_json(const Json& j) {
    KbConfig c;
    if (!j.is_object()) return c;
    if (j.contains("embedder")) c.embedder = EmbedderProfile::from_json(j.at("embedder"));
    if (j.contains("chunk")) {
        const Json& cj = j.at("chunk");
        c.chunk.strategy = cj.at("strategy").as_string(c.chunk.strategy);
        c.chunk.max_chars = static_cast<size_t>(cj.at("max_chars").as_u64(c.chunk.max_chars));
        c.chunk.overlap_chars = static_cast<size_t>(cj.at("overlap_chars").as_u64(c.chunk.overlap_chars));
        c.chunk.min_chars = static_cast<size_t>(cj.at("min_chars").as_u64(c.chunk.min_chars));
    }
    c.top_k = j.at("top_k").as_int32(c.top_k);
    c.candidate_k = j.at("candidate_k").as_int32(c.candidate_k);
    c.rerank_depth = j.at("rerank_depth").as_int32(c.rerank_depth);
    c.context_chars = j.at("context_chars").as_int32(c.context_chars);
    c.max_per_doc = j.at("max_per_doc").as_int32(c.max_per_doc);
    c.batch_size = j.at("batch_size").as_int32(c.batch_size);
    c.dense_weight = j.at("dense_weight").as_double(c.dense_weight);
    c.min_score = j.at("min_score").as_double(c.min_score);
    c.rerank = j.at("rerank").as_bool(c.rerank);
    c.search_command = j.at("search_command").as_string(c.search_command);
    return c;
}

std::string kb_make_collection_id(const std::string& name) {
    std::string s = sanitize_filename(to_lower(trim(name)));
    if (s.empty()) s = "collection";
    return s;
}

std::string kb_new_source_id() {
    return "src-" + timestamp_for_id();
}

KnowledgeStore::KnowledgeStore(std::string root) : root_(std::move(root)) {}
KnowledgeStore::~KnowledgeStore() { close(); }

std::string KnowledgeStore::db_path() const { return path_join(root_, "kb.sqlite"); }
std::string KnowledgeStore::originals_dir() const { return path_join(root_, "originals"); }
std::string KnowledgeStore::normalized_dir() const { return path_join(root_, "normalized"); }
std::string KnowledgeStore::versions_dir() const { return path_join(root_, "versions"); }
std::string KnowledgeStore::config_path() const { return path_join(root_, "config.json"); }

bool KnowledgeStore::exec(const std::string& sql, std::string* err) {
    char* msg = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &msg) != SQLITE_OK) {
        if (err) *err = std::string("sqlite: ") + (msg ? msg : "unknown error");
        if (msg) sqlite3_free(msg);
        return false;
    }
    return true;
}

bool KnowledgeStore::open(std::string* err) {
    if (db_) return true;
    if (!make_dirs(root_)) {
        if (err) *err = "cannot create knowledge library directory: " + root_;
        return false;
    }
    if (sqlite3_open(db_path().c_str(), &db_) != SQLITE_OK) {
        if (err) *err = std::string("cannot open knowledge database: ") + (db_ ? sqlite3_errmsg(db_) : "unknown");
        if (db_) { sqlite3_close(db_); db_ = nullptr; }
        return false;
    }
    sqlite3_busy_timeout(db_, 5000);
    make_dirs(originals_dir());
    make_dirs(normalized_dir());
    make_dirs(versions_dir());
    if (!exec(kSchema, err)) return false;
    if (!exec("INSERT OR IGNORE INTO meta(key,value) VALUES('schema_version','1');", err)) return false;
    return true;
}

void KnowledgeStore::close() {
    if (db_) { sqlite3_close(db_); db_ = nullptr; }
}

bool KnowledgeStore::init(std::string* err) {
    if (!open(err)) return false;
    make_dirs(originals_dir());
    make_dirs(normalized_dir());
    make_dirs(versions_dir());
    if (!exec(kSchema, err)) return false;
    // Record schema version.
    return exec("INSERT OR IGNORE INTO meta(key,value) VALUES('schema_version','1');", err);
}

bool KnowledgeStore::integrity_check(std::string* detail) {
    if (!open()) { if (detail) *detail = "cannot open database"; return false; }
    Stmt st;
    if (!prep(db_, "PRAGMA integrity_check;", st, nullptr)) { if (detail) *detail = sqlite3_errmsg(db_); return false; }
    std::string result;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        if (!result.empty()) result += "; ";
        result += col_text(st.s, 0);
    }
    if (detail) *detail = result;
    return result == "ok";
}

bool KnowledgeStore::load_config(KbConfig& out, std::string* err) const {
    out = KbConfig();
    std::string text;
    if (!file_exists(config_path())) return true;
    if (!read_file(config_path(), text, err)) return false;
    Json j;
    std::string perr;
    if (!Json::parse(text, j, &perr)) {
        if (err) *err = "invalid knowledge config: " + perr;
        return false;
    }
    out = KbConfig::from_json(j);
    return true;
}

bool KnowledgeStore::save_config(const KbConfig& cfg, std::string* err) const {
    make_dirs(root_);
    return write_file_atomic(config_path(), cfg.to_json().dump(2) + "\n", err);
}

bool KnowledgeStore::create_collection(KbCollection& out, const std::string& name,
                                       const std::string& description, std::string* err) {
    if (!open(err)) return false;
    std::string n = trim(name);
    if (n.empty()) { if (err) *err = "collection name is empty"; return false; }
    KbCollection existing;
    if (find_collection(n, existing, nullptr)) {
        if (existing.name == n) { out = existing; return true; }
    }
    std::string id = kb_make_collection_id(n);
    // If the id belongs to another collection, append a suffix.
    for (int i = 2;; ++i) {
        Stmt st;
        if (!prep(db_, "SELECT id FROM collections WHERE id=?;", st, err)) return false;
        bind_text(st.s, 1, id);
        bool taken = sqlite3_step(st.s) == SQLITE_ROW;
        if (!taken) break;
        id = kb_make_collection_id(n) + "-" + std::to_string(i);
    }
    Stmt st;
    if (!prep(db_, "INSERT INTO collections(id,name,description,created_at) VALUES(?,?,?,?);", st, err)) return false;
    bind_text(st.s, 1, id);
    bind_text(st.s, 2, n);
    bind_text(st.s, 3, description);
    bind_text(st.s, 4, iso_utc_now());
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        if (err) *err = std::string("cannot create collection: ") + sqlite3_errmsg(db_);
        return false;
    }
    out.id = id;
    out.name = n;
    out.description = description;
    out.created_at = iso_utc_now();
    return true;
}

std::vector<KbCollection> KnowledgeStore::list_collections(std::string* err) {
    std::vector<KbCollection> out;
    if (!open(err)) return out;
    Stmt st;
    if (!prep(db_, "SELECT id,name,description,created_at FROM collections ORDER BY name;", st, err)) return out;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        KbCollection c;
        c.id = col_text(st.s, 0);
        c.name = col_text(st.s, 1);
        c.description = col_text(st.s, 2);
        c.created_at = col_text(st.s, 3);
        out.push_back(std::move(c));
    }
    return out;
}

bool KnowledgeStore::find_collection(const std::string& id_or_name, KbCollection& out, std::string* err) {
    if (!open(err)) return false;
    Stmt st;
    if (!prep(db_, "SELECT id,name,description,created_at FROM collections WHERE id=? OR name=? LIMIT 1;", st, err)) return false;
    bind_text(st.s, 1, id_or_name);
    bind_text(st.s, 2, id_or_name);
    if (sqlite3_step(st.s) != SQLITE_ROW) {
        if (err) *err = "collection not found: " + id_or_name;
        return false;
    }
    out.id = col_text(st.s, 0);
    out.name = col_text(st.s, 1);
    out.description = col_text(st.s, 2);
    out.created_at = col_text(st.s, 3);
    return true;
}

bool KnowledgeStore::delete_collection(const std::string& id_or_name, bool delete_documents, std::string* err) {
    KbCollection c;
    if (!find_collection(id_or_name, c, err)) return false;
    if (delete_documents) {
        auto docs = list_documents(c.id, err);
        for (const auto& d : docs) if (!delete_document(d.id, err)) return false;
    } else {
        Stmt st;
        if (!prep(db_, "UPDATE documents SET collection_id='' WHERE collection_id=?;", st, err)) return false;
        bind_text(st.s, 1, c.id);
        if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); return false; }
    }
    Stmt st;
    if (!prep(db_, "DELETE FROM collections WHERE id=?;", st, err)) return false;
    bind_text(st.s, 1, c.id);
    if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); return false; }
    return true;
}

std::vector<KbDocument> KnowledgeStore::list_documents(const std::string& collection_id, std::string* err) {
    std::vector<KbDocument> out;
    if (!open(err)) return out;
    std::string sql = std::string("SELECT ") + kDocColumns + " FROM documents d";
    std::string filter;
    if (!collection_id.empty()) {
        KbCollection c;
        if (!find_collection(collection_id, c, nullptr)) {
            if (err) *err = "collection not found: " + collection_id;
            return out;
        }
        filter = c.id;
    }
    if (!filter.empty()) sql += " WHERE d.collection_id=?";
    sql += " ORDER BY d.title, d.id;";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, err)) return out;
    if (!filter.empty()) bind_text(st.s, 1, filter);
    while (sqlite3_step(st.s) == SQLITE_ROW) out.push_back(read_doc_row(st.s));
    return out;
}

bool KnowledgeStore::get_document(const std::string& id, KbDocument& out, std::string* err) {
    if (!open(err)) return false;
    std::string sql = std::string("SELECT ") + kDocColumns + " FROM documents d WHERE d.id=?;";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, err)) return false;
    bind_text(st.s, 1, id);
    if (sqlite3_step(st.s) != SQLITE_ROW) {
        if (err) *err = "document not found: " + id;
        return false;
    }
    out = read_doc_row(st.s);
    return true;
}

bool KnowledgeStore::find_document_by_url(const std::string& url, KbDocument& out) {
    if (url.empty() || !open()) return false;
    std::string sql = std::string("SELECT ") + kDocColumns + " FROM documents d WHERE d.url=? LIMIT 1;";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, nullptr)) return false;
    bind_text(st.s, 1, url);
    if (sqlite3_step(st.s) != SQLITE_ROW) return false;
    out = read_doc_row(st.s);
    return true;
}

bool KnowledgeStore::find_document_by_hash(const std::string& hash, KbDocument& out) {
    if (hash.empty() || !open()) return false;
    std::string sql = std::string("SELECT ") + kDocColumns + " FROM documents d WHERE d.content_hash=? LIMIT 1;";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, nullptr)) return false;
    bind_text(st.s, 1, hash);
    if (sqlite3_step(st.s) != SQLITE_ROW) return false;
    out = read_doc_row(st.s);
    return true;
}

static bool insert_chunks_and_embeddings(KnowledgeStore*, sqlite3* db, const std::string& doc_id,
                                         const std::vector<KbChunk>& chunks,
                                         const std::vector<std::vector<float>>& embeddings,
                                         const std::string& embedder_name, std::string* err) {
    Stmt ci;
    if (!prep(db, "INSERT INTO chunks(doc_id,ordinal,text,heading,location,page,line_start,line_end,char_start,char_end,chunk_hash) VALUES(?,?,?,?,?,?,?,?,?,?,?);", ci, err)) return false;
    sqlite3_int64 chunk_id = 0;
    for (const auto& c : chunks) {
        sqlite3_reset(ci.s);
        sqlite3_clear_bindings(ci.s);
        bind_text(ci.s, 1, doc_id);
        sqlite3_bind_int(ci.s, 2, c.ordinal);
        bind_text(ci.s, 3, c.text);
        bind_text(ci.s, 4, c.heading);
        bind_text(ci.s, 5, c.location);
        sqlite3_bind_int(ci.s, 6, c.page);
        sqlite3_bind_int(ci.s, 7, c.line_start);
        sqlite3_bind_int(ci.s, 8, c.line_end);
        sqlite3_bind_int64(ci.s, 9, static_cast<sqlite3_int64>(c.char_start));
        sqlite3_bind_int64(ci.s, 10, static_cast<sqlite3_int64>(c.char_end));
        bind_text(ci.s, 11, c.hash);
        if (sqlite3_step(ci.s) != SQLITE_DONE) {
            if (err) *err = std::string("cannot insert chunk: ") + sqlite3_errmsg(db);
            return false;
        }
        chunk_id = sqlite3_last_insert_rowid(db);
        if (chunk_id > 0 && static_cast<size_t>(chunk_id) >= 1 && !embedder_name.empty() &&
            chunks.size() == embeddings.size()) {
            size_t idx = static_cast<size_t>(&c - chunks.data());
            if (idx < embeddings.size() && !embeddings[idx].empty()) {
                Stmt ei;
                if (!prep(db, "INSERT OR REPLACE INTO embeddings(chunk_id,model,dims,vector) VALUES(?,?,?,?);", ei, err)) return false;
                sqlite3_bind_int64(ei.s, 1, chunk_id);
                bind_text(ei.s, 2, embedder_name);
                sqlite3_bind_int(ei.s, 3, static_cast<int>(embeddings[idx].size()));
                std::string blob = kb_vector_to_blob(embeddings[idx]);
                sqlite3_bind_blob(ei.s, 4, blob.data(), static_cast<int>(blob.size()), SQLITE_TRANSIENT);
                if (sqlite3_step(ei.s) != SQLITE_DONE) {
                    if (err) *err = std::string("cannot insert embedding: ") + sqlite3_errmsg(db);
                    return false;
                }
            }
        }
    }
    return true;
}

bool KnowledgeStore::insert_document(const KbDocument& doc, const std::vector<KbChunk>& chunks,
                                     const std::vector<std::vector<float>>& embeddings,
                                     const std::string& embedder_name, std::string* err) {
    if (!open(err)) return false;
    if (!exec("BEGIN IMMEDIATE;", err)) return false;
    Stmt st;
    if (!prep(db_, "INSERT INTO documents(id,collection_id,title,url,domain,author,publication_date,retrieval_date,mime_type,http_status,content_hash,extraction_method,license,acquisition_status,kind,bytes,tags,version,original_path,normalized_path,created_at,updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);", st, err)) {
        exec("ROLLBACK;"); return false;
    }
    bind_text(st.s, 1, doc.id);
    bind_text(st.s, 2, doc.collection_id);
    bind_text(st.s, 3, doc.title);
    bind_text(st.s, 4, doc.url);
    bind_text(st.s, 5, doc.domain);
    bind_text(st.s, 6, doc.author);
    bind_text(st.s, 7, doc.publication_date);
    bind_text(st.s, 8, doc.retrieval_date);
    bind_text(st.s, 9, doc.mime_type);
    sqlite3_bind_int(st.s, 10, doc.http_status);
    bind_text(st.s, 11, doc.content_hash);
    bind_text(st.s, 12, doc.extraction_method);
    bind_text(st.s, 13, doc.license);
    bind_text(st.s, 14, doc.acquisition_status);
    bind_text(st.s, 15, doc.kind);
    sqlite3_bind_int64(st.s, 16, static_cast<sqlite3_int64>(doc.bytes));
    bind_text(st.s, 17, doc.tags);
    sqlite3_bind_int(st.s, 18, doc.version);
    bind_text(st.s, 19, doc.original_path);
    bind_text(st.s, 20, doc.normalized_path);
    bind_text(st.s, 21, doc.created_at);
    bind_text(st.s, 22, doc.updated_at);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        if (err) *err = std::string("cannot insert document: ") + sqlite3_errmsg(db_);
        exec("ROLLBACK;"); return false;
    }
    if (!insert_chunks_and_embeddings(this, db_, doc.id, chunks, embeddings, embedder_name, err)) {
        exec("ROLLBACK;"); return false;
    }
    return exec("COMMIT;", err);
}

bool KnowledgeStore::replace_document(const KbDocument& doc, const std::vector<KbChunk>& chunks,
                                      const std::vector<std::vector<float>>& embeddings,
                                      const std::string& embedder_name, std::string* err) {
    if (!open(err)) return false;
    if (!exec("BEGIN IMMEDIATE;", err)) return false;
    Stmt delc;
    if (!prep(db_, "DELETE FROM embeddings WHERE chunk_id IN (SELECT id FROM chunks WHERE doc_id=?);", delc, err)) { exec("ROLLBACK;"); return false; }
    bind_text(delc.s, 1, doc.id);
    if (sqlite3_step(delc.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); exec("ROLLBACK;"); return false; }
    Stmt del;
    if (!prep(db_, "DELETE FROM chunks WHERE doc_id=?;", del, err)) { exec("ROLLBACK;"); return false; }
    bind_text(del.s, 1, doc.id);
    if (sqlite3_step(del.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); exec("ROLLBACK;"); return false; }
    Stmt up;
    if (!prep(db_, "UPDATE documents SET collection_id=?,title=?,url=?,domain=?,author=?,publication_date=?,retrieval_date=?,mime_type=?,http_status=?,content_hash=?,extraction_method=?,license=?,acquisition_status=?,kind=?,bytes=?,tags=?,version=?,original_path=?,normalized_path=?,updated_at=? WHERE id=?;", up, err)) { exec("ROLLBACK;"); return false; }
    bind_text(up.s, 1, doc.collection_id);
    bind_text(up.s, 2, doc.title);
    bind_text(up.s, 3, doc.url);
    bind_text(up.s, 4, doc.domain);
    bind_text(up.s, 5, doc.author);
    bind_text(up.s, 6, doc.publication_date);
    bind_text(up.s, 7, doc.retrieval_date);
    bind_text(up.s, 8, doc.mime_type);
    sqlite3_bind_int(up.s, 9, doc.http_status);
    bind_text(up.s, 10, doc.content_hash);
    bind_text(up.s, 11, doc.extraction_method);
    bind_text(up.s, 12, doc.license);
    bind_text(up.s, 13, doc.acquisition_status);
    bind_text(up.s, 14, doc.kind);
    sqlite3_bind_int64(up.s, 15, static_cast<sqlite3_int64>(doc.bytes));
    bind_text(up.s, 16, doc.tags);
    sqlite3_bind_int(up.s, 17, doc.version);
    bind_text(up.s, 18, doc.original_path);
    bind_text(up.s, 19, doc.normalized_path);
    bind_text(up.s, 20, doc.updated_at);
    bind_text(up.s, 21, doc.id);
    if (sqlite3_step(up.s) != SQLITE_DONE) {
        if (err) *err = std::string("cannot update document: ") + sqlite3_errmsg(db_);
        exec("ROLLBACK;"); return false;
    }
    if (!insert_chunks_and_embeddings(this, db_, doc.id, chunks, embeddings, embedder_name, err)) {
        exec("ROLLBACK;"); return false;
    }
    return exec("COMMIT;", err);
}

bool KnowledgeStore::log_version(const KbDocumentVersion& v, std::string* err) {
    if (!open(err)) return false;
    Stmt st;
    if (!prep(db_, "INSERT INTO document_versions(doc_id,version,content_hash,retrieved_at,original_path,normalized_path,status) VALUES(?,?,?,?,?,?,?);", st, err)) return false;
    bind_text(st.s, 1, v.doc_id);
    sqlite3_bind_int(st.s, 2, v.version);
    bind_text(st.s, 3, v.content_hash);
    bind_text(st.s, 4, v.retrieved_at);
    bind_text(st.s, 5, v.original_path);
    bind_text(st.s, 6, v.normalized_path);
    bind_text(st.s, 7, v.status);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        if (err) *err = std::string("cannot record version: ") + sqlite3_errmsg(db_);
        return false;
    }
    return true;
}

std::vector<KbDocumentVersion> KnowledgeStore::list_versions(const std::string& doc_id, std::string* err) {
    std::vector<KbDocumentVersion> out;
    if (!open(err)) return out;
    Stmt st;
    if (!prep(db_, "SELECT id,doc_id,version,content_hash,retrieved_at,original_path,normalized_path,status FROM document_versions WHERE doc_id=? ORDER BY version DESC;", st, err)) return out;
    bind_text(st.s, 1, doc_id);
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        KbDocumentVersion v;
        v.id = sqlite3_column_int(st.s, 0);
        v.doc_id = col_text(st.s, 1);
        v.version = sqlite3_column_int(st.s, 2);
        v.content_hash = col_text(st.s, 3);
        v.retrieved_at = col_text(st.s, 4);
        v.original_path = col_text(st.s, 5);
        v.normalized_path = col_text(st.s, 6);
        v.status = col_text(st.s, 7);
        out.push_back(std::move(v));
    }
    return out;
}

bool KnowledgeStore::update_document_metadata(const KbDocument& doc, std::string* err) {
    if (!open(err)) return false;
    Stmt st;
    if (!prep(db_, "UPDATE documents SET title=?,tags=?,author=?,publication_date=?,license=?,collection_id=?,updated_at=? WHERE id=?;", st, err)) return false;
    bind_text(st.s, 1, doc.title);
    bind_text(st.s, 2, doc.tags);
    bind_text(st.s, 3, doc.author);
    bind_text(st.s, 4, doc.publication_date);
    bind_text(st.s, 5, doc.license);
    bind_text(st.s, 6, doc.collection_id);
    bind_text(st.s, 7, iso_utc_now());
    bind_text(st.s, 8, doc.id);
    if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); return false; }
    return true;
}

bool KnowledgeStore::delete_document(const std::string& id, std::string* err) {
    if (!open(err)) return false;
    KbDocument d;
    if (!get_document(id, d, err)) return false;
    if (!exec("BEGIN IMMEDIATE;", err)) return false;
    for (const char* sql : {
             "DELETE FROM embeddings WHERE chunk_id IN (SELECT id FROM chunks WHERE doc_id=?);",
             "DELETE FROM chunks WHERE doc_id=?;",
             "DELETE FROM document_versions WHERE doc_id=?;",
             "DELETE FROM documents WHERE id=?;"}) {
        Stmt st;
        if (!prep(db_, sql, st, err)) { exec("ROLLBACK;"); return false; }
        bind_text(st.s, 1, id);
        if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); exec("ROLLBACK;"); return false; }
    }
    if (!exec("COMMIT;", err)) return false;
    // Explicit user deletion also removes the stored original and normalized files.
    std::error_code ec;
    if (!d.original_path.empty()) fs::remove(path_join(root_, d.original_path), ec);
    if (!d.normalized_path.empty()) fs::remove(path_join(root_, d.normalized_path), ec);
    return true;
}

bool KnowledgeStore::get_chunk(int chunk_id, KbChunkRecord& out, std::string* err) {
    auto v = fetch_chunks({chunk_id}, err);
    if (v.empty()) return false;
    out = std::move(v[0]);
    return true;
}

std::vector<KbChunkRecord> KnowledgeStore::fetch_chunks(const std::vector<int>& ids, std::string* err) {
    std::vector<KbChunkRecord> out;
    if (!open(err) || ids.empty()) return out;
    for (int id : ids) {
        Stmt st;
        if (!prep(db_, "SELECT c.id,c.doc_id,c.ordinal,c.text,c.heading,c.location,c.page,c.line_start,c.line_end,c.char_start,c.char_end,c.chunk_hash,d.title,d.url,d.author,d.publication_date,d.retrieval_date,d.kind,d.license,d.collection_id FROM chunks c JOIN documents d ON d.id=c.doc_id WHERE c.id=?;", st, err)) return out;
        sqlite3_bind_int(st.s, 1, id);
        if (sqlite3_step(st.s) == SQLITE_ROW) {
            KbChunkRecord r;
            r.id = sqlite3_column_int(st.s, 0);
            r.doc_id = col_text(st.s, 1);
            r.ordinal = sqlite3_column_int(st.s, 2);
            r.text = col_text(st.s, 3);
            r.heading = col_text(st.s, 4);
            r.location = col_text(st.s, 5);
            r.page = sqlite3_column_int(st.s, 6);
            r.line_start = sqlite3_column_int(st.s, 7);
            r.line_end = sqlite3_column_int(st.s, 8);
            r.char_start = static_cast<size_t>(sqlite3_column_int64(st.s, 9));
            r.char_end = static_cast<size_t>(sqlite3_column_int64(st.s, 10));
            r.chunk_hash = col_text(st.s, 11);
            r.doc_title = col_text(st.s, 12);
            r.doc_url = col_text(st.s, 13);
            r.doc_author = col_text(st.s, 14);
            r.doc_publication_date = col_text(st.s, 15);
            r.doc_retrieval_date = col_text(st.s, 16);
            r.doc_kind = col_text(st.s, 17);
            r.doc_license = col_text(st.s, 18);
            r.collection_id = col_text(st.s, 19);
            out.push_back(std::move(r));
        }
    }
    return out;
}

std::vector<KbChunkRecord> KnowledgeStore::document_chunks(const std::string& doc_id, std::string* err) {
    std::vector<KbChunkRecord> out;
    if (!open(err)) return out;
    Stmt st;
    if (!prep(db_, "SELECT id FROM chunks WHERE doc_id=? ORDER BY ordinal,id;", st, err)) return out;
    bind_text(st.s, 1, doc_id);
    std::vector<int> ids;
    while (sqlite3_step(st.s) == SQLITE_ROW) ids.push_back(sqlite3_column_int(st.s, 0));
    return fetch_chunks(ids, err);
}

std::vector<KbSparseHit> KnowledgeStore::sparse_search(const std::string& query,
                                                       const std::vector<std::string>& collection_ids,
                                                       int limit, std::string* err) {
    std::vector<KbSparseHit> out;
    if (!open(err) || limit <= 0) return out;
    auto words = kb_embed_query_tokens(query);
    if (words.empty()) return out;
    std::string match;
    for (const auto& w : words) {
        if (!match.empty()) match += " OR ";
        match += quote_fts_word(w);
    }
    std::string sql =
        "SELECT c.id, bm25(chunks_fts) AS score FROM chunks_fts "
        "JOIN chunks c ON c.id = chunks_fts.rowid JOIN documents d ON d.id = c.doc_id "
        "WHERE chunks_fts MATCH ?";
    if (!collection_ids.empty()) {
        sql += " AND d.collection_id IN (";
        for (size_t i = 0; i < collection_ids.size(); ++i) sql += (i ? ",?" : "?");
        sql += ")";
    }
    sql += " ORDER BY score LIMIT ?;";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, err)) return out;
    bind_text(st.s, 1, match);
    int idx = 2;
    for (const auto& c : collection_ids) bind_text(st.s, idx++, c);
    sqlite3_bind_int(st.s, idx, limit);
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        KbSparseHit h;
        h.chunk_id = sqlite3_column_int(st.s, 0);
        h.score = -sqlite3_column_double(st.s, 1);  // bm25 is negative; higher is better
        out.push_back(h);
    }
    return out;
}

std::vector<KbEmbeddingRow> KnowledgeStore::load_embeddings(const std::string& model,
                                                            const std::vector<std::string>& collection_ids,
                                                            std::string* err) {
    std::vector<KbEmbeddingRow> out;
    if (!open(err)) return out;
    std::string sql =
        "SELECT e.chunk_id, c.doc_id, d.collection_id, e.vector FROM embeddings e "
        "JOIN chunks c ON c.id=e.chunk_id JOIN documents d ON d.id=c.doc_id WHERE e.model=?";
    if (!collection_ids.empty()) {
        sql += " AND d.collection_id IN (";
        for (size_t i = 0; i < collection_ids.size(); ++i) sql += (i ? ",?" : "?");
        sql += ")";
    }
    sql += ";";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, err)) return out;
    bind_text(st.s, 1, model);
    int idx = 2;
    for (const auto& c : collection_ids) bind_text(st.s, idx++, c);
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        KbEmbeddingRow r;
        r.chunk_id = sqlite3_column_int(st.s, 0);
        r.doc_id = col_text(st.s, 1);
        r.collection_id = col_text(st.s, 2);
        const void* blob = sqlite3_column_blob(st.s, 3);
        int bytes = sqlite3_column_bytes(st.s, 3);
        if (blob && bytes > 0) r.blob.assign(static_cast<const char*>(blob), static_cast<size_t>(bytes));
        out.push_back(std::move(r));
    }
    return out;
}

int KnowledgeStore::count_embeddings(const std::string& model) {
    if (!open()) return 0;
    Stmt st;
    if (!prep(db_, "SELECT COUNT(*) FROM embeddings WHERE model=?;", st, nullptr)) return 0;
    bind_text(st.s, 1, model);
    if (sqlite3_step(st.s) == SQLITE_ROW) return sqlite3_column_int(st.s, 0);
    return 0;
}

bool KnowledgeStore::clear_index(const std::string& doc_id, std::string* err) {
    if (!open(err)) return false;
    if (!exec("BEGIN IMMEDIATE;", err)) return false;
    for (const char* sql : {
             "DELETE FROM embeddings WHERE chunk_id IN (SELECT id FROM chunks WHERE doc_id=?);",
             "DELETE FROM chunks WHERE doc_id=?;"}) {
        Stmt st;
        if (!prep(db_, sql, st, err)) { exec("ROLLBACK;"); return false; }
        if (!doc_id.empty()) bind_text(st.s, 1, doc_id);
        if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); exec("ROLLBACK;"); return false; }
    }
    return exec("COMMIT;", err);
}

bool KnowledgeStore::save_source(const KbSource& s, std::string* err) {
    if (!open(err)) return false;
    Stmt st;
    if (!prep(db_, "INSERT OR REPLACE INTO sources(id,collection_id,type,url,settings_json,last_sync_at,etag,last_modified,last_hash,status,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?);", st, err)) return false;
    bind_text(st.s, 1, s.id);
    bind_text(st.s, 2, s.collection_id);
    bind_text(st.s, 3, s.type);
    bind_text(st.s, 4, s.url);
    bind_text(st.s, 5, s.settings_json);
    bind_text(st.s, 6, s.last_sync_at);
    bind_text(st.s, 7, s.etag);
    bind_text(st.s, 8, s.last_modified);
    bind_text(st.s, 9, s.last_hash);
    bind_text(st.s, 10, s.status);
    bind_text(st.s, 11, s.created_at);
    if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); return false; }
    return true;
}

std::vector<KbSource> KnowledgeStore::list_sources(std::string* err) {
    std::vector<KbSource> out;
    if (!open(err)) return out;
    Stmt st;
    if (!prep(db_, "SELECT id,collection_id,type,url,settings_json,last_sync_at,etag,last_modified,last_hash,status,created_at FROM sources ORDER BY created_at;", st, err)) return out;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        KbSource s;
        s.id = col_text(st.s, 0);
        s.collection_id = col_text(st.s, 1);
        s.type = col_text(st.s, 2);
        s.url = col_text(st.s, 3);
        s.settings_json = col_text(st.s, 4);
        s.last_sync_at = col_text(st.s, 5);
        s.etag = col_text(st.s, 6);
        s.last_modified = col_text(st.s, 7);
        s.last_hash = col_text(st.s, 8);
        s.status = col_text(st.s, 9);
        s.created_at = col_text(st.s, 10);
        out.push_back(std::move(s));
    }
    return out;
}

bool KnowledgeStore::get_source(const std::string& id, KbSource& out) {
    if (!open()) return false;
    Stmt st;
    if (!prep(db_, "SELECT id,collection_id,type,url,settings_json,last_sync_at,etag,last_modified,last_hash,status,created_at FROM sources WHERE id=?;", st, nullptr)) return false;
    bind_text(st.s, 1, id);
    if (sqlite3_step(st.s) != SQLITE_ROW) return false;
    out.id = col_text(st.s, 0);
    out.collection_id = col_text(st.s, 1);
    out.type = col_text(st.s, 2);
    out.url = col_text(st.s, 3);
    out.settings_json = col_text(st.s, 4);
    out.last_sync_at = col_text(st.s, 5);
    out.etag = col_text(st.s, 6);
    out.last_modified = col_text(st.s, 7);
    out.last_hash = col_text(st.s, 8);
    out.status = col_text(st.s, 9);
    out.created_at = col_text(st.s, 10);
    return true;
}

bool KnowledgeStore::add_sync_log(const std::string& source_id, const std::string& started_at,
                                  const std::string& finished_at, const std::string& status,
                                  const std::string& details, std::string* err) {
    if (!open(err)) return false;
    Stmt st;
    if (!prep(db_, "INSERT INTO sync_log(source_id,started_at,finished_at,status,details) VALUES(?,?,?,?,?);", st, err)) return false;
    bind_text(st.s, 1, source_id);
    bind_text(st.s, 2, started_at);
    bind_text(st.s, 3, finished_at);
    bind_text(st.s, 4, status);
    bind_text(st.s, 5, details);
    if (sqlite3_step(st.s) != SQLITE_DONE) { if (err) *err = sqlite3_errmsg(db_); return false; }
    return true;
}

std::vector<KbSyncLog> KnowledgeStore::list_sync_log(const std::string& source_id, int limit,
                                                     std::string* err) {
    std::vector<KbSyncLog> out;
    if (!open(err)) return out;
    std::string sql = "SELECT id,source_id,started_at,finished_at,status,details FROM sync_log";
    if (!source_id.empty()) sql += " WHERE source_id=?";
    sql += " ORDER BY id DESC LIMIT ?;";
    Stmt st;
    if (!prep(db_, sql.c_str(), st, err)) return out;
    int idx = 1;
    if (!source_id.empty()) bind_text(st.s, idx++, source_id);
    sqlite3_bind_int(st.s, idx, limit);
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        KbSyncLog l;
        l.id = sqlite3_column_int(st.s, 0);
        l.source_id = col_text(st.s, 1);
        l.started_at = col_text(st.s, 2);
        l.finished_at = col_text(st.s, 3);
        l.status = col_text(st.s, 4);
        l.details = col_text(st.s, 5);
        out.push_back(std::move(l));
    }
    return out;
}

KbStoreStats KnowledgeStore::stats(std::string* err) {
    KbStoreStats s;
    if (!open(err)) return s;
    auto count = [&](const char* table) -> int {
        Stmt st;
        if (!prep(db_, (std::string("SELECT COUNT(*) FROM ") + table + ";").c_str(), st, nullptr)) return 0;
        if (sqlite3_step(st.s) == SQLITE_ROW) return sqlite3_column_int(st.s, 0);
        return 0;
    };
    s.collections = count("collections");
    s.documents = count("documents");
    s.chunks = count("chunks");
    s.versions = count("document_versions");
    s.sources = count("sources");
    s.embedding_rows = count("embeddings");
    std::error_code ec;
    if (fs::is_regular_file(db_path(), ec)) s.db_bytes = fs::file_size(db_path(), ec);
    for (const char* sub : {"originals", "normalized", "versions"}) {
        std::vector<std::string> files;
        collect_files(path_join(root_, sub), root_, files);
        for (const auto& f : files) {
            std::error_code e2;
            if (fs::is_regular_file(path_join(root_, f), e2)) s.library_bytes += fs::file_size(path_join(root_, f), e2);
        }
    }
    s.library_bytes += s.db_bytes;
    return s;
}

bool KnowledgeStore::export_library(const std::string& dir_in, std::string* err) {
    if (!open(err)) return false;
    std::string dir = absolute_path(expand_user(dir_in));
    std::error_code ec;
    if (fs::exists(dir, ec) && !fs::is_directory(dir, ec)) {
        if (err) *err = "export target exists and is not a directory: " + dir;
        return false;
    }
    make_dirs(dir);
    if (file_exists(path_join(dir, "kb.sqlite"))) {
        if (err) *err = "export target already contains kb.sqlite (choose a new directory): " + dir;
        return false;
    }
    // Consistent database copy with the SQLite online backup API.
    sqlite3* dst = nullptr;
    if (sqlite3_open(path_join(dir, "kb.sqlite").c_str(), &dst) != SQLITE_OK) {
        if (err) *err = "cannot create export database";
        if (dst) sqlite3_close(dst);
        return false;
    }
    sqlite3_backup* backup = sqlite3_backup_init(dst, "main", db_, "main");
    bool ok = backup != nullptr;
    if (ok) {
        sqlite3_backup_step(backup, -1);
        ok = sqlite3_backup_finish(backup) == SQLITE_OK;
    }
    sqlite3_close(dst);
    if (!ok) { if (err) *err = "database backup failed"; return false; }
    for (const auto& pair : {std::pair<const char*, std::string>{"originals", originals_dir()},
                             {"normalized", normalized_dir()},
                             {"versions", versions_dir()}}) {
        fs::path src = pair.second;
        if (!fs::is_directory(src, ec)) continue;
        fs::create_directories(fs::path(dir) / pair.first, ec);
        auto end = fs::recursive_directory_iterator();
        for (auto it = fs::recursive_directory_iterator(src, ec); it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (!it->is_regular_file(ec)) continue;
            fs::path rel = fs::relative(it->path(), src, ec);
            fs::path target = fs::path(dir) / pair.first / rel;
            fs::create_directories(target.parent_path(), ec);
            fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
            if (ec) { if (err) *err = "copy failed: " + it->path().string(); return false; }
        }
    }
    if (file_exists(config_path())) fs::copy_file(config_path(), path_join(dir, "config.json"), fs::copy_options::overwrite_existing, ec);
    // Manifest with hashes for integrity checks.
    Json manifest = Json::object();
    manifest["format"] = "doomsday.knowledge.v1";
    manifest["created_at"] = iso_utc_now();
    manifest["application"] = "PROJECT DOOMSDAY";
    KbStoreStats st = stats();
    manifest["documents"] = st.documents;
    manifest["chunks"] = st.chunks;
    manifest["collections"] = st.collections;
    std::string db_hash;
    Sha256::file_hex(path_join(dir, "kb.sqlite"), db_hash);
    manifest["db_sha256"] = db_hash;
    Json files = Json::array();
    std::vector<std::string> rels;
    for (const char* sub : {"originals", "normalized", "versions"}) collect_files(path_join(dir, sub), dir, rels);
    std::sort(rels.begin(), rels.end());
    for (const auto& rel : rels) {
        std::string hash;
        Sha256::file_hex(path_join(dir, rel), hash);
        Json f = Json::object();
        f["path"] = rel;
        f["sha256"] = hash;
        files.push_back(f);
    }
    manifest["files"] = files;
    if (!write_file_atomic(path_join(dir, "manifest.json"), manifest.dump(2) + "\n", err)) return false;
    return true;
}

bool KnowledgeStore::import_library(const std::string& dir_in, bool force, std::string* err) {
    std::string dir = absolute_path(expand_user(dir_in));
    std::string manifest_text;
    if (!read_file(path_join(dir, "manifest.json"), manifest_text, err)) return false;
    Json manifest;
    std::string perr;
    if (!Json::parse(manifest_text, manifest, &perr)) {
        if (err) *err = "invalid export manifest: " + perr;
        return false;
    }
    if (manifest.at("format").as_string() != "doomsday.knowledge.v1") {
        if (err) *err = "unsupported knowledge export format";
        return false;
    }
    if (file_exists(db_path()) && !force) {
        if (err) *err = "a knowledge library already exists at " + root_ + " (use --force to replace)";
        return false;
    }
    std::string db_hash;
    if (!Sha256::file_hex(path_join(dir, "kb.sqlite"), db_hash, err)) return false;
    if (db_hash != manifest.at("db_sha256").as_string()) {
        if (err) *err = "export database hash mismatch";
        return false;
    }
    for (const auto& f : manifest.at("files").array_items()) {
        std::string rel = f.at("path").as_string();
        std::string hash;
        if (!Sha256::file_hex(path_join(dir, rel), hash, err)) return false;
        if (hash != f.at("sha256").as_string()) {
            if (err) *err = "export file hash mismatch: " + rel;
            return false;
        }
    }
    close();
    std::error_code ec;
    if (fs::exists(root_, ec) && force) {
        // Remove only the files managed by the library.
        fs::remove(db_path(), ec);
        for (const char* sub : {"originals", "normalized", "versions"}) fs::remove_all(path_join(root_, sub), ec);
        fs::remove(config_path(), ec);
        fs::remove(path_join(root_, "manifest.json"), ec);
    }
    make_dirs(root_);
    fs::copy_file(path_join(dir, "kb.sqlite"), db_path(), fs::copy_options::overwrite_existing, ec);
    if (ec) { if (err) *err = "cannot copy imported database: " + ec.message(); return false; }
    for (const char* sub : {"originals", "normalized", "versions"}) {
        fs::path src = fs::path(dir) / sub;
        if (!fs::is_directory(src, ec)) continue;
        make_dirs(path_join(root_, sub));
        auto end = fs::recursive_directory_iterator();
        for (auto it = fs::recursive_directory_iterator(src, ec); it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (!it->is_regular_file(ec)) continue;
            fs::path rel = fs::relative(it->path(), src, ec);
            fs::path target = fs::path(root_) / sub / rel;
            fs::create_directories(target.parent_path(), ec);
            fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
            if (ec) { if (err) *err = "cannot restore file " + rel.string(); return false; }
        }
    }
    if (file_exists(path_join(dir, "config.json"))) fs::copy_file(path_join(dir, "config.json"), config_path(), fs::copy_options::overwrite_existing, ec);
    if (!open(err)) return false;
    std::string detail;
    if (!integrity_check(&detail)) {
        if (err) *err = "imported database failed integrity check: " + detail;
        return false;
    }
    return true;
}

} // namespace dd
