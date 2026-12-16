// PROJECT DOOMSDAY - document extraction and normalization for the knowledge base.
// Original files are stored unchanged. Extraction is deterministic and reproducible.
#pragma once

#include <string>
#include <vector>

namespace dd {

struct KbBlock {
    // heading, paragraph, list, code, table, footnote
    std::string kind = "paragraph";
    std::string text;
    int page = 0;              // 1-based page number for PDFs; 0 when not applicable
    int line_start = 0;        // 1-based line range in the original/normalized source
    int line_end = 0;
    int level = 0;             // heading level (1..6) when known
};

struct KbExtracted {
    bool ok = false;
    std::string error;
    std::string title;
    std::string author;
    std::string publication_date;  // only if present in the document; never invented
    std::string license;
    std::string method;            // html, markdown, text, json, csv, code, pdf-basic-zlib, epub-zip
    std::string mime;
    std::vector<KbBlock> blocks;
    std::string text;              // normalized text with headings and page markers

    void rebuild_text();
};

// Decode HTML entities (&amp; &#x...; &#...; and common named entities).
std::string decode_html_entities(const std::string& in);

// Identify a MIME type from file name, declared type and content bytes. Does not guess
// beyond a small set of well-known signatures.
std::string kb_detect_mime(const std::string& filename, const std::string& declared,
                           const std::string& bytes);

// Extract structured blocks from HTML bytes. Also fills title/author/date metadata
// when meta tags or <title> exist.
KbExtracted kb_extract_html(const std::string& html, const std::string& hint_title = "");
KbExtracted kb_extract_markdown(const std::string& md, const std::string& hint_title = "");
KbExtracted kb_extract_text(const std::string& text, const std::string& hint_title = "");
KbExtracted kb_extract_csv(const std::string& csv, const std::string& hint_title = "");
KbExtracted kb_extract_pdf(const std::string& bytes, const std::string& hint_title = "");
KbExtracted kb_extract_epub(const std::string& bytes, const std::string& hint_title = "");
KbExtracted kb_extract_json(const std::string& bytes, const std::string& hint_title = "");
KbExtracted kb_extract_code(const std::string& bytes, const std::string& hint_title = "");

// Unified entry point. format_hint may be a MIME type, extension or method name.
KbExtracted kb_extract_document(const std::string& bytes, const std::string& format_hint,
                                const std::string& hint_title = "");

// Extract link targets and canonical link from an HTML page.
std::vector<std::string> kb_extract_links(const std::string& html, const std::string& base_url);
std::string kb_extract_canonical(const std::string& html, const std::string& base_url);

} // namespace dd
