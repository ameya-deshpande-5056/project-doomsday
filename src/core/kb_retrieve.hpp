// PROJECT DOOMSDAY - hybrid retrieval (SQLite FTS5 sparse + local dense vectors),
// optional reranking, bounded context selection and retrieval diagnostics.
// Retrieval never uses the network and works with models absent (sparse-only fallback).
#pragma once

#include "kb_store.hpp"

#include <string>
#include <vector>

namespace dd {

struct RetrieveOptions {
    std::vector<std::string> collections;  // names or ids; empty = all collections
    int top_k = -1;
    int candidate_k = -1;
    int rerank_depth = -1;
    int context_chars = -1;
    int max_per_doc = -1;
    double dense_weight = -1.0;
    double min_score = -1.0;
    bool rerank = true;
};

struct RetrievedPassage {
    int chunk_id = 0;
    std::string doc_id;
    std::string collection_id;
    std::string title;
    std::string url;
    std::string author;
    std::string publication_date;
    std::string retrieval_date;
    std::string kind;
    std::string license;
    std::string heading;
    std::string location;
    std::string text;
    int page = 0;
    int line_start = 0;
    int line_end = 0;
    double dense_score = 0.0;
    double sparse_score = 0.0;
    double combined_score = 0.0;
    double rerank_score = 0.0;
    bool reranked = false;
    bool selected = false;
    std::string why;
};

struct RetrievalResult {
    bool ok = false;
    std::string error;
    std::string query;
    std::string mode = "sparse-only";  // hybrid, sparse-only, dense-only
    std::string diagnostic;
    bool embedding_available = false;
    bool reranking_enabled = false;
    std::vector<RetrievedPassage> passages;    // selected passages, in final order
    std::vector<RetrievedPassage> candidates;  // scored candidates (for diagnostics)
    double seconds = 0.0;
    int sparse_candidates = 0;
    int dense_candidates = 0;
    int context_chars_used = 0;
};

// Resolve collection names/ids to ids. Unknown names produce an error.
bool kb_resolve_collections(KnowledgeStore& store, const std::vector<std::string>& names,
                            std::vector<std::string>& ids, std::string* err = nullptr);

RetrievalResult kb_retrieve(KnowledgeStore& store, const std::string& query, const KbConfig& cfg,
                            const RetrieveOptions& opts = {}, Embedder* forced_embedder = nullptr);

} // namespace dd
