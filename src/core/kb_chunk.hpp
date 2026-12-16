// PROJECT DOOMSDAY - configurable chunking for the knowledge base.
#pragma once

#include "kb_extract.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace dd {

struct ChunkOptions {
    // auto, fixed, recursive, heading, code, table
    std::string strategy = "auto";
    size_t max_chars = 1200;
    size_t overlap_chars = 150;
    size_t min_chars = 80;
};

struct KbChunk {
    int ordinal = 0;
    std::string text;
    std::string heading;
    std::string location;
    int page = 0;
    int line_start = 0;
    int line_end = 0;
    size_t char_start = 0;
    size_t char_end = 0;
    std::string hash;
};

std::vector<KbChunk> kb_chunk_document(const KbExtracted& doc, const ChunkOptions& opts);

} // namespace dd
