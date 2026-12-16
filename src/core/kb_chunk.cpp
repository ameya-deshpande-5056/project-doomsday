#include "kb_chunk.hpp"
#include "sha256.hpp"
#include "util.hpp"

#include <algorithm>
#include <sstream>

namespace dd {

namespace {

std::string make_location(int page, const std::string& heading, int line_start, int line_end) {
    std::string s;
    if (page > 0) s += "page " + std::to_string(page);
    if (!heading.empty()) {
        if (!s.empty()) s += "; ";
        s += "section: " + heading;
    }
    if (line_start > 0) {
        if (!s.empty()) s += "; ";
        s += "lines " + std::to_string(line_start) + "-" + std::to_string(std::max(line_start, line_end));
    }
    if (s.empty()) s = "document";
    return s;
}

void push_chunk(std::vector<KbChunk>& out, const std::string& text, const std::string& heading,
                int page, int line_start, int line_end, size_t char_start, size_t char_end) {
    std::string t = trim(text);
    if (t.empty()) return;
    KbChunk c;
    c.ordinal = static_cast<int>(out.size());
    c.text = t;
    c.heading = heading;
    c.page = page;
    c.line_start = line_start;
    c.line_end = line_end;
    c.char_start = char_start;
    c.char_end = char_end;
    c.location = make_location(page, heading, line_start, line_end);
    c.hash = Sha256::hex(t);
    out.push_back(std::move(c));
}

// Split a long block at natural boundaries (blank line, sentence, whitespace) with overlap.
void split_text_block(std::vector<KbChunk>& out, const std::string& text, const std::string& heading,
                      int page, int base_line, size_t max_chars, size_t overlap, size_t min_chars,
                      const std::string& kind, const ChunkOptions& opts) {
    if (text.empty()) return;
    // For code blocks use line-aware splitting so line ranges are exact.
    if (kind == "code" || opts.strategy == "code") {
        std::vector<std::string> lines;
        std::istringstream ss(text);
        std::string line;
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
        if (lines.empty()) return;
        size_t start = 0;
        size_t char_pos = 0;
        while (start < lines.size()) {
            size_t end = start;
            size_t used = 0;
            while (end < lines.size()) {
                size_t len = lines[end].size() + 1;
                if (end > start && used + len > max_chars) break;
                used += len;
                ++end;
            }
            std::string chunk_text;
            for (size_t i = start; i < end; ++i) {
                if (i > start) chunk_text.push_back('\n');
                chunk_text += lines[i];
            }
            push_chunk(out, chunk_text, heading, page, base_line + static_cast<int>(start),
                       base_line + static_cast<int>(end) - 1, char_pos, char_pos + chunk_text.size());
            char_pos += chunk_text.size() + 1;
            if (end >= lines.size()) break;
            size_t next = end;
            // line overlap
            size_t back = 0;
            while (next > start + 1 && back < overlap) {
                --next;
                back += lines[next].size() + 1;
            }
            if (next <= start) next = end;
            start = next;
        }
        return;
    }
    if (text.size() <= max_chars) {
        push_chunk(out, text, heading, page, base_line, base_line + static_cast<int>(std::count(text.begin(), text.end(), '\n')),
                   0, text.size());
        return;
    }
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = std::min(text.size(), pos + max_chars);
        if (end < text.size()) {
            // Prefer paragraph break, then newline, then sentence, then whitespace.
            size_t cut = text.rfind("\n\n", end);
            size_t floor = pos + max_chars / 2;
            if (cut == std::string::npos || cut < floor) cut = text.rfind('\n', end);
            if (cut == std::string::npos || cut < floor) cut = text.rfind(". ", end);
            if (cut != std::string::npos && cut >= floor) end = cut + 1;
            else {
                size_t sp = text.rfind(' ', end);
                if (sp != std::string::npos && sp >= floor) end = sp + 1;
            }
        }
        std::string part = text.substr(pos, end - pos);
        int l0 = base_line + static_cast<int>(std::count(text.begin(), text.begin() + static_cast<long>(pos), '\n'));
        int l1 = l0 + static_cast<int>(std::count(part.begin(), part.end(), '\n'));
        if (part.size() >= min_chars || pos == 0) push_chunk(out, part, heading, page, l0, l1, pos, end);
        if (end >= text.size()) break;
        size_t next = end > overlap ? end - overlap : end;
        if (next <= pos) next = end;
        pos = next;
    }
}

} // namespace

std::vector<KbChunk> kb_chunk_document(const KbExtracted& doc, const ChunkOptions& opts_in) {
    ChunkOptions opts = opts_in;
    if (opts.max_chars < 100) opts.max_chars = 100;
    if (opts.overlap_chars >= opts.max_chars) opts.overlap_chars = opts.max_chars / 4;
    if (opts.min_chars > opts.max_chars) opts.min_chars = opts.max_chars / 2;
    std::vector<KbChunk> out;
    if (opts.strategy == "fixed") {
        // Flattening fixed-size chunks with overlap.
        std::string flat;
        for (const auto& b : doc.blocks) {
            if (!flat.empty()) flat += "\n";
            flat += b.text;
        }
        int line = 1;
        size_t pos = 0;
        while (pos < flat.size()) {
            size_t end = std::min(flat.size(), pos + opts.max_chars);
            std::string part = flat.substr(pos, end - pos);
            int l0 = line;
            int l1 = l0 + static_cast<int>(std::count(part.begin(), part.end(), '\n'));
            push_chunk(out, part, "", 0, l0, l1, pos, end);
            line = l1;
            if (end >= flat.size()) break;
            size_t next = end > opts.overlap_chars ? end - opts.overlap_chars : end;
            if (next <= pos) next = end;
            pos = next;
        }
        for (size_t i = 0; i < out.size(); ++i) out[i].ordinal = static_cast<int>(i);
        return out;
    }
    if (opts.strategy == "recursive") {
        std::string flat;
        for (const auto& b : doc.blocks) {
            if (!flat.empty()) flat += "\n\n";
            flat += b.text;
        }
        split_text_block(out, flat, "", 0, 1, opts.max_chars, opts.overlap_chars, opts.min_chars,
                         "paragraph", opts);
        for (size_t i = 0; i < out.size(); ++i) out[i].ordinal = static_cast<int>(i);
        return out;
    }

    std::string heading;
    // Heading-aware default: track the current heading; each block is kept structural.
    int running_line = 1;
    std::string para;
    int para_line = running_line;
    int para_page = 0;
    auto flush_para = [&]() {
        if (!trim(para).empty()) {
            std::string kind = "paragraph";
            std::string h = heading;
            // For heading strategy, keep each heading section separately (already the case
            // because headings change the heading tracker and flush the current paragraph).
            split_text_block(out, para, h, para_page, para_line, opts.max_chars, opts.overlap_chars,
                             opts.min_chars, kind, opts);
        }
        para.clear();
        para_line = running_line;
        para_page = 0;
    };

    for (const auto& b : doc.blocks) {
        if (b.kind == "heading") {
            flush_para();
            heading = b.text;
            int ln = b.line_start > 0 ? b.line_start : running_line;
            if (b.page > 0) {
                // page markers are not lines; keep line approximate
            }
            KbChunk hc;
            hc.ordinal = static_cast<int>(out.size());
            hc.text = b.text;
            hc.heading = heading;
            hc.page = b.page;
            hc.line_start = ln;
            hc.line_end = b.line_end > 0 ? b.line_end : ln;
            hc.location = make_location(hc.page, heading, hc.line_start, hc.line_end);
            hc.hash = Sha256::hex(hc.text);
            out.push_back(std::move(hc));
            running_line = std::max(running_line, hc.line_end) + 1;
            continue;
        }
        int base = b.line_start > 0 ? b.line_start : running_line;
        if (b.kind == "code" || b.kind == "table" || opts.strategy == "code" || opts.strategy == "table") {
            flush_para();
            std::string kind = (b.kind == "code" || opts.strategy == "code") ? "code" : "table";
            split_text_block(out, b.text, heading, b.page, base, opts.max_chars, opts.overlap_chars,
                             opts.min_chars, kind, opts);
            running_line = base + static_cast<int>(std::count(b.text.begin(), b.text.end(), '\n')) + 1;
            continue;
        }
        // Paragraphs and lists: small consecutive blocks can be merged up to max_chars
        // unless the heading changed.
        if (!para.empty() && para.size() + b.text.size() + 2 > opts.max_chars) flush_para();
        if (para.empty()) {
            para_line = base;
            para_page = b.page;
        }
        if (!para.empty()) para += "\n\n";
        para += b.text;
        running_line = base + static_cast<int>(std::count(b.text.begin(), b.text.end(), '\n')) + 1;
    }
    flush_para();
    for (size_t i = 0; i < out.size(); ++i) out[i].ordinal = static_cast<int>(i);
    return out;
}

} // namespace dd
