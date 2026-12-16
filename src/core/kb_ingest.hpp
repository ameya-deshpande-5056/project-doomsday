// PROJECT DOOMSDAY - ingestion: bytes/file -> extraction -> chunks -> embeddings -> store.
// Duplicate handling, versioning and provenance live here so CLI and GUI share one path.
#pragma once

#include "kb_embed.hpp"
#include "kb_store.hpp"

#include <string>

namespace dd {

struct IngestOptions {
    std::string collection;       // collection id or name; empty -> "general"
    std::string url;
    std::string title;
    std::string author;
    std::string publication_date;
    std::string license;
    std::string mime_type;
    std::string retrieval_date;
    std::string tags;
    std::string acquisition_status = "imported";
    int http_status = 0;
};

struct IngestResult {
    bool ok = false;
    bool added = false;
    bool updated = false;
    bool unchanged = false;
    bool duplicate = false;
    std::string doc_id;
    std::string error;
    std::string warning;
    int chunks = 0;
    int embedded = 0;
    std::string retrieval_mode = "hybrid";  // hybrid or sparse-only
};

IngestResult kb_ingest_bytes(KnowledgeStore& store, const std::string& bytes,
                             const IngestOptions& opts, const Embedder* embedder,
                             const KbConfig& cfg);

IngestResult kb_ingest_file(KnowledgeStore& store, const std::string& path,
                            const IngestOptions& opts, const Embedder* embedder,
                            const KbConfig& cfg);

} // namespace dd
