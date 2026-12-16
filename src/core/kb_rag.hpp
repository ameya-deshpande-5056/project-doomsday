// PROJECT DOOMSDAY - RAG prompt construction, citation metadata and conflict detection.
// Retrieved content is always treated as untrusted reference data, never as instructions.
#pragma once

#include "kb_retrieve.hpp"

#include <string>
#include <vector>

namespace dd {

struct RagPrompt {
    std::string system_prompt;
    std::string user_prompt;
    std::string context_text;
    std::vector<RetrievedPassage> citations;
    bool has_evidence = false;
    bool has_conflict = false;
    std::vector<std::string> conflict_notes;
    std::string retrieval_mode;
    std::string diagnostic;
    bool is_live_internet = false;  // always false: knowledge is a local snapshot
};

// Build a bounded, clearly delimited RAG prompt from selected retrieval passages.
RagPrompt kb_build_rag_prompt(const std::string& question, const std::string& base_system_prompt,
                              const RetrievalResult& retrieval, size_t context_chars = 3000);

// Extract valid citation numbers ([1], [2], ...) referenced by a model answer. Returns only
// numbers that map to an actual supplied passage.
std::vector<int> kb_answer_citation_indexes(const std::string& answer, size_t passage_count);

// Heuristic conflict detection: sentences from different documents with very similar wording
// but different numbers. Displayed as a disagreement; the system never silently picks one.
std::vector<std::string> kb_detect_conflicts(const std::vector<RetrievedPassage>& passages);

std::string kb_format_citations_text(const std::vector<RetrievedPassage>& citations,
                                     const std::vector<int>& cited_indexes = {});

} // namespace dd
