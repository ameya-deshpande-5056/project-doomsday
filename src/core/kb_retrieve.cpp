#include "kb_retrieve.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

namespace dd {

namespace {

double lexical_score(const std::string& query, const std::string& text) {
    auto q = kb_embed_query_tokens(to_lower(query));
    if (q.empty()) return 0.0;
    auto t = kb_embed_query_tokens(to_lower(text));
    if (t.empty()) return 0.0;
    std::set<std::string> qs(q.begin(), q.end());
    std::set<std::string> ts(t.begin(), t.end());
    int hit = 0;
    for (const auto& w : qs) if (ts.count(w)) ++hit;
    double coverage = static_cast<double>(hit) / static_cast<double>(qs.size());
    // Bigram phrase bonus.
    int bigrams = 0, bigram_hits = 0;
    for (size_t i = 0; i + 1 < q.size(); ++i) {
        ++bigrams;
        for (size_t j = 0; j + 1 < t.size(); ++j) {
            if (q[i] == t[j] && q[i + 1] == t[j + 1]) { ++bigram_hits; break; }
        }
    }
    double phrase = bigrams > 0 ? static_cast<double>(bigram_hits) / bigrams : 0.0;
    return 0.7 * coverage + 0.3 * phrase;
}

} // namespace

bool kb_resolve_collections(KnowledgeStore& store, const std::vector<std::string>& names,
                            std::vector<std::string>& ids, std::string* err) {
    ids.clear();
    for (const auto& n : names) {
        if (n.empty() || n == "all" || n == "*") continue;
        KbCollection c;
        if (!store.find_collection(n, c, err)) return false;
        ids.push_back(c.id);
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return true;
}

RetrievalResult kb_retrieve(KnowledgeStore& store, const std::string& query, const KbConfig& cfg,
                            const RetrieveOptions& opts, Embedder* forced_embedder) {
    using clock = std::chrono::steady_clock;
    auto t0 = clock::now();
    RetrievalResult res;
    res.query = query;
    std::string err;
    if (!store.init(&err)) { res.error = err; return res; }
    if (trim(query).empty()) { res.error = "retrieval query is empty"; return res; }

    std::vector<std::string> collection_ids;
    if (!kb_resolve_collections(store, opts.collections, collection_ids, &err)) {
        res.error = err;
        return res;
    }
    int top_k = opts.top_k >= 0 ? opts.top_k : cfg.top_k;
    int candidate_k = opts.candidate_k >= 0 ? opts.candidate_k : cfg.candidate_k;
    int rerank_depth = opts.rerank_depth >= 0 ? opts.rerank_depth : cfg.rerank_depth;
    int context_chars = opts.context_chars >= 0 ? opts.context_chars : cfg.context_chars;
    int max_per_doc = opts.max_per_doc >= 0 ? opts.max_per_doc : cfg.max_per_doc;
    double dense_weight = opts.dense_weight >= 0.0 ? opts.dense_weight : cfg.dense_weight;
    double min_score = opts.min_score >= 0.0 ? opts.min_score : cfg.min_score;
    dense_weight = std::max(0.0, std::min(1.0, dense_weight));
    if (top_k <= 0) top_k = 6;
    if (candidate_k < top_k) candidate_k = top_k * 3;
    if (max_per_doc <= 0) max_per_doc = 2;
    res.reranking_enabled = opts.rerank && cfg.rerank;

    // Sparse candidates.
    std::map<int, double> sparse;
    auto shits = store.sparse_search(query, collection_ids, candidate_k * 2, &err);
    for (const auto& h : shits) sparse[h.chunk_id] = h.score;
    res.sparse_candidates = static_cast<int>(sparse.size());

    // Dense candidates.
    std::map<int, double> dense;
    std::string embed_err;
    std::unique_ptr<Embedder> owned_embedder;
    const Embedder* embedder = forced_embedder;
    std::string dense_diag;
    if (!embedder) {
        owned_embedder = make_embedder(cfg.embedder, &embed_err);
        embedder = owned_embedder.get();
    }
    bool dense_ran = false;
    if (!embedder) {
        dense_diag = embed_err.empty() ? "no local embedding model is available" : embed_err;
    } else {
        auto rows = store.load_embeddings(embedder->profile().name, collection_ids, &err);
        if (rows.empty()) {
            dense_diag = "no stored embeddings for embedder '" + embedder->profile().name + "'";
        } else {
            std::vector<std::vector<float>> qvecs;
            if (!embedder->embed({query}, qvecs, &embed_err) || qvecs.empty()) {
                dense_diag = "query embedding failed: " + embed_err;
            } else {
                std::vector<std::pair<int, double>> scored;
                for (const auto& r : rows) {
                    auto vec = kb_blob_to_vector(r.blob);
                    if (vec.size() != qvecs[0].size()) continue;
                    scored.push_back({r.chunk_id, kb_cosine(qvecs[0], vec)});
                }
                std::sort(scored.begin(), scored.end(), [](auto& a, auto& b) { return a.second > b.second; });
                if (static_cast<int>(scored.size()) > candidate_k) scored.resize(static_cast<size_t>(candidate_k));
                for (const auto& s : scored) dense[s.first] = s.second;
                dense_ran = true;
            }
        }
    }
    res.dense_candidates = static_cast<int>(dense.size());
    res.embedding_available = embedder != nullptr;

    if (dense_ran && !sparse.empty()) res.mode = "hybrid";
    else if (dense_ran) res.mode = "dense-only";
    else res.mode = "sparse-only";
    if (!dense_ran) {
        res.diagnostic = "dense retrieval unavailable (" + dense_diag + "); keyword-only retrieval is used";
    } else if (sparse.empty()) {
        res.diagnostic = "no keyword matches; dense vector retrieval is used";
    }

    // Merge candidates.
    std::set<int> ids;
    for (const auto& [id, s] : sparse) { (void)s; ids.insert(id); }
    for (const auto& [id, s] : dense) { (void)s; ids.insert(id); }
    if (ids.empty()) {
        res.ok = true;
        res.seconds = std::chrono::duration<double>(clock::now() - t0).count();
        return res;
    }
    double max_sparse = 0.0, max_dense = 0.0;
    for (const auto& [id, s] : sparse) { (void)id; max_sparse = std::max(max_sparse, s); }
    for (const auto& [id, s] : dense) { (void)id; max_dense = std::max(max_dense, s); }

    std::vector<int> id_list(ids.begin(), ids.end());
    auto chunks = store.fetch_chunks(id_list, &err);
    std::map<int, KbChunkRecord> by_id;
    for (auto& c : chunks) by_id[c.id] = c;

    std::vector<RetrievedPassage> cands;
    for (const auto& [id, rec] : by_id) {
        RetrievedPassage p;
        p.chunk_id = rec.id;
        p.doc_id = rec.doc_id;
        p.collection_id = rec.collection_id;
        p.title = rec.doc_title;
        p.url = rec.doc_url;
        p.author = rec.doc_author;
        p.publication_date = rec.doc_publication_date;
        p.retrieval_date = rec.doc_retrieval_date;
        p.kind = rec.doc_kind;
        p.license = rec.doc_license;
        p.heading = rec.heading;
        p.location = rec.location;
        p.text = rec.text;
        p.page = rec.page;
        p.line_start = rec.line_start;
        p.line_end = rec.line_end;
        auto si = sparse.find(id);
        auto di = dense.find(id);
        if (si != sparse.end()) p.sparse_score = si->second;
        if (di != dense.end()) p.dense_score = di->second;
        double sn = max_sparse > 0.0 && si != sparse.end() ? si->second / max_sparse : 0.0;
        double dn = di != dense.end() ? std::max(0.0, di->second) : 0.0;
        if (res.mode == "hybrid") p.combined_score = dense_weight * dn + (1.0 - dense_weight) * sn;
        else if (res.mode == "dense-only") p.combined_score = dn;
        else p.combined_score = sn;
        if (p.combined_score < min_score) continue;
        p.why = "combined relevance score " + format_double(p.combined_score, 4);
        cands.push_back(std::move(p));
    }
    std::sort(cands.begin(), cands.end(), [](const RetrievedPassage& a, const RetrievedPassage& b) {
        if (a.combined_score != b.combined_score) return a.combined_score > b.combined_score;
        return a.chunk_id < b.chunk_id;
    });
    if (static_cast<int>(cands.size()) > candidate_k) cands.resize(static_cast<size_t>(candidate_k));

    // Optional reranking (local lexical reranker; no model is required). Relevance scores
    // are ranking signals only, not factual confidence scores.
    if (res.reranking_enabled) {
        int depth = std::min<int>(rerank_depth, static_cast<int>(cands.size()));
        for (int i = 0; i < depth; ++i) {
            std::string txt = cands[static_cast<size_t>(i)].heading + " " + cands[static_cast<size_t>(i)].text;
            cands[static_cast<size_t>(i)].rerank_score = lexical_score(query, txt);
            cands[static_cast<size_t>(i)].reranked = true;
            cands[static_cast<size_t>(i)].combined_score =
                0.5 * cands[static_cast<size_t>(i)].combined_score + 0.5 * cands[static_cast<size_t>(i)].rerank_score;
            cands[static_cast<size_t>(i)].why += ", reranked to " + format_double(cands[static_cast<size_t>(i)].combined_score, 4);
        }
        std::stable_sort(cands.begin(), cands.begin() + depth, [](const RetrievedPassage& a, const RetrievedPassage& b) {
            return a.combined_score > b.combined_score;
        });
    }

    // Selection with source diversity and a bounded context budget.
    std::map<std::string, int> per_doc;
    int used_chars = 0;
    for (auto& p : cands) {
        int count = per_doc[p.doc_id];
        if (static_cast<int>(res.passages.size()) >= top_k) {
            p.why += "; not selected: top-k limit reached";
            continue;
        }
        if (count >= max_per_doc) {
            p.why += "; not selected: per-document diversity limit";
            continue;
        }
        size_t add = p.text.size() + p.title.size() + 120;
        if (!res.passages.empty() && used_chars + static_cast<int>(add) > context_chars) {
            p.why += "; not selected: context character budget";
            continue;
        }
        p.selected = true;
        p.why = "selected; " + p.why;
        per_doc[p.doc_id]++;
        used_chars += static_cast<int>(add);
        res.passages.push_back(p);
    }
    res.candidates = std::move(cands);
    res.context_chars_used = used_chars;
    res.ok = true;
    res.seconds = std::chrono::duration<double>(clock::now() - t0).count();
    return res;
}

} // namespace dd
