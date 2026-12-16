// PROJECT DOOMSDAY - optional offline knowledge library (independent of inference).
// Text extraction is reproducible from the original files, which are never modified.
// Supported now: .txt, .md, .markdown, .html/.htm (tags stripped), .org.
// Planned (not implemented): PDF and EPUB extraction.
#pragma once

#include <cstdint>

#include <string>
#include <vector>

namespace dd {

struct KnowledgeDoc {
    std::string path;       // relative to library root
    std::string title;
    uint64_t bytes = 0;
    std::string kind;       // "text", "markdown", "html", "unsupported"
};

struct KnowledgeHit {
    std::string path;
    std::string title;
    int line = 0;
    std::string excerpt;
};

class KnowledgeLibrary {
public:
    explicit KnowledgeLibrary(std::string root) : root_(std::move(root)) {}
    const std::string& root() const { return root_; }

    bool exists() const;
    std::vector<KnowledgeDoc> list() const;          // scans the library directory
    // Case-insensitive literal search. Returns up to `limit` hits.
    std::vector<KnowledgeHit> search(const std::string& query, int limit = 50) const;
    bool read_document(const std::string& rel_path, std::string& extracted_text, std::string* err = nullptr) const;

private:
    std::string root_;
};

} // namespace dd
