#include "kb_extract.hpp"
#include "json.hpp"
#include "util.hpp"

#if __has_include(<zlib.h>)
#include <zlib.h>
#define DD_HAVE_ZLIB 1
#else
#define DD_HAVE_ZLIB 0
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <map>
#include <sstream>

namespace dd {

namespace {

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string strip_tags_collapse(const std::string& in) {
    std::string out;
    bool in_tag = false;
    for (char c : in) {
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; out.push_back(' '); continue; }
        if (!in_tag) out.push_back(c);
    }
    out = decode_html_entities(out);
    // collapse whitespace
    std::string res;
    bool sp = false;
    for (char c : out) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            sp = true;
        } else {
            if (sp && !res.empty()) res.push_back(' ');
            sp = false;
            res.push_back(c);
        }
    }
    return trim(res);
}

std::string attr_value(const std::string& tag, const std::string& name) {
    std::string low = to_lower(tag);
    std::string key = to_lower(name) + "=";
    size_t pos = 0;
    while ((pos = low.find(key, pos)) != std::string::npos) {
        // Require whitespace or start before the attribute name.
        if (pos > 0 && !std::isspace(static_cast<unsigned char>(low[pos - 1])) &&
            low[pos - 1] != '<') {
            pos += key.size();
            continue;
        }
        size_t i = pos + key.size();
        while (i < tag.size() && std::isspace(static_cast<unsigned char>(tag[i]))) ++i;
        if (i >= tag.size()) return "";
        if (tag[i] == '"' || tag[i] == '\'') {
            char q = tag[i++];
            size_t end = tag.find(q, i);
            if (end == std::string::npos) return tag.substr(i);
            return decode_html_entities(tag.substr(i, end - i));
        }
        size_t end = i;
        while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != '>') ++end;
        return decode_html_entities(tag.substr(i, end - i));
    }
    return "";
}

// HTML real-world extraction: skip scripts/styles, preserve headings, paragraphs, lists,
// preformatted code and table rows as separate blocks.
KbExtracted html_blocks(const std::string& html, const std::string& hint_title) {
    KbExtracted ex;
    ex.ok = true;
    ex.method = "html";
    ex.mime = "text/html";
    ex.title = hint_title;

    std::string cur;
    std::string cur_kind = "paragraph";
    int cur_level = 0;
    bool in_tag = false;
    bool skip = false;
    std::string tagbuf;
    std::string skip_tag;
    std::vector<KbBlock> blocks;
    int heading_level = 0;
    bool in_cell = false;
    std::string cell_text;

    auto flush = [&]() {
        std::string t = decode_html_entities(cur);
        // Normalize internal whitespace but keep line breaks for code blocks.
        if (cur_kind != "code") {
            std::string norm;
            bool sp = false;
            for (char c : t) {
                if (std::isspace(static_cast<unsigned char>(c))) { sp = true; }
                else {
                    if (sp && !norm.empty()) norm.push_back(' ');
                    sp = false;
                    norm.push_back(c);
                }
            }
            t = trim(norm);
        } else {
            t = trim(t);
        }
        if (!t.empty()) {
            KbBlock b;
            b.kind = cur_kind;
            b.text = t;
            b.level = cur_level;
            blocks.push_back(std::move(b));
        }
        cur.clear();
        cur_kind = "paragraph";
        cur_level = 0;
    };

    size_t i = 0;
    while (i < html.size()) {
        char c = html[i];
        if (!in_tag) {
            if (c == '<') {
                in_tag = true;
                tagbuf.clear();
            } else if (!skip) {
                cur.push_back(c);
            }
            ++i;
            continue;
        }
        if (c != '>') {
            tagbuf.push_back(c);
            ++i;
            continue;
        }
        in_tag = false;
        std::string raw = trim(tagbuf);
        tagbuf.clear();
        if (raw.empty()) { ++i; continue; }
        if (raw[0] == '!' || raw[0] == '?') { ++i; continue; }
        bool closing = raw[0] == '/';
        std::string body = closing ? raw.substr(1) : raw;
        std::string name;
        for (char ch : body) {
            if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == ':') name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            else break;
        }
        std::string full_tag = (closing ? "</" : "<") + raw + ">";

        if (name == "script" || name == "style" || name == "noscript") {
            if (!closing) { skip = true; skip_tag = name; }
            else if (name == skip_tag) { skip = false; }
            ++i;
            continue;
        }
        if (skip) { ++i; continue; }

        if (name == "title" && !closing) {
            // capture title text until </title>
            size_t end = to_lower(html).find("</title>", i + 1);
            if (end != std::string::npos) {
                std::string t = decode_html_entities(html.substr(i + 1, end - (i + 1)));
                if (!trim(t).empty()) ex.title = trim(t);
                i = end + 8;
                continue;
            }
        }
        if (name == "meta") {
            std::string key = to_lower(attr_value(raw, "name"));
            if (key == "author" && ex.author.empty()) ex.author = attr_value(raw, "content");
            if ((key == "citation_publication_date" || key == "article:published_time" ||
                 key == "date" || key == "dcterms.date") && ex.publication_date.empty()) {
                ex.publication_date = attr_value(raw, "content");
            }
            if (key == "license" && ex.license.empty()) ex.license = attr_value(raw, "content");
            ++i;
            continue;
        }
        if (name == "h1" || name == "h2" || name == "h3" || name == "h4" || name == "h5" || name == "h6") {
            if (!closing) {
                flush();
                heading_level = name[1] - '0';
                cur_kind = "heading";
                cur_level = heading_level;
            } else {
                flush();
                heading_level = 0;
            }
            ++i;
            continue;
        }
        if (name == "pre" || name == "code") {
            if (!closing) { flush(); cur_kind = "code"; cur_level = 0; }
            else flush();
            ++i;
            continue;
        }
        if (name == "li") {
            if (closing) { flush(); }
            else { flush(); cur_kind = "list"; }
            ++i;
            continue;
        }
        if (name == "tr") {
            if (closing) { cell_text.clear(); }
            else { flush(); }
            ++i;
            continue;
        }
        if (name == "td" || name == "th") {
            if (!closing) {
                flush();
                in_cell = true;
                cell_text.clear();
                cur_kind = "table";
            } else if (in_cell) {
                std::string t = decode_html_entities(cur);
                cur.clear();
                std::string norm = trim(replace_all(t, "\n", " "));
                if (!norm.empty()) {
                    if (!cell_text.empty()) cell_text += " | ";
                    cell_text += norm;
                }
                in_cell = false;
            }
            ++i;
            continue;
        }
        if (name == "p" || name == "div" || name == "section" || name == "article" ||
            name == "blockquote" || name == "br" || name == "ul" || name == "ol" ||
            name == "table" || name == "thead" || name == "tbody" || name == "body") {
            if (closing || name == "br") {
                if (name == "br") { cur.push_back('\n'); }
                else flush();
            } else if (name == "blockquote") {
                flush();
            }
            if ((name == "table" || name == "tr") && closing && !cell_text.empty()) {
                KbBlock b;
                b.kind = "table";
                b.text = cell_text;
                blocks.push_back(std::move(b));
                cell_text.clear();
            }
            ++i;
            continue;
        }
        if (name == "p" && closing) flush();
        ++i;
    }
    flush();
    if (!cell_text.empty()) {
        KbBlock b;
        b.kind = "table";
        b.text = cell_text;
        blocks.push_back(std::move(b));
    }
    ex.blocks = std::move(blocks);
    if (ex.title.empty()) ex.title = hint_title;
    return ex;
}

std::string parse_meta_simple(const std::string& md, const std::string& key) {
    // YAML-style front matter at the top.
    if (md.rfind("---", 0) != 0) return "";
    size_t end = md.find("\n---", 3);
    if (end == std::string::npos) return "";
    std::istringstream ss(md.substr(3, end - 3));
    std::string line;
    while (std::getline(ss, line)) {
        std::string t = trim(line);
        size_t colon = t.find(':');
        if (colon == std::string::npos) continue;
        if (to_lower(trim(t.substr(0, colon))) == key) {
            std::string v = trim(t.substr(colon + 1));
            if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) v = v.substr(1, v.size() - 2);
            return v;
        }
    }
    return "";
}

bool inflate_zip_data(const std::string& in, std::string& out) {
#if !DD_HAVE_ZLIB
    (void)in; (void)out; return false;
#else
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    zs.avail_in = static_cast<uInt>(in.size());
    out.clear();
    char buf[32768];
    int rc = Z_OK;
    while (rc == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) { inflateEnd(&zs); return false; }
        out.append(buf, sizeof(buf) - zs.avail_out);
        if (out.size() > (128u << 20)) { inflateEnd(&zs); return false; }
    }
    inflateEnd(&zs);
    return rc == Z_STREAM_END;
#endif
}

bool inflate_zlib_data(const std::string& in, std::string& out) {
#if !DD_HAVE_ZLIB
    (void)in; (void)out; return false;
#else
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return false;
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    zs.avail_in = static_cast<uInt>(in.size());
    out.clear();
    char buf[32768];
    int rc = Z_OK;
    while (rc == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) { inflateEnd(&zs); return false; }
        out.append(buf, sizeof(buf) - zs.avail_out);
        if (out.size() > (256u << 20)) { inflateEnd(&zs); return false; }
    }
    inflateEnd(&zs);
    return rc == Z_STREAM_END;
#endif
}

struct ZipEntry {
    std::string name;
    uint16_t method = 0;
    uint64_t local_offset = 0;
    uint64_t comp_size = 0;
    uint64_t uncomp_size = 0;
};

std::vector<ZipEntry> read_zip_entries(const std::string& bytes) {
    std::vector<ZipEntry> entries;
    if (bytes.size() < 22) return entries;
    // Find end of central directory record.
    size_t eocd = std::string::npos;
    size_t minpos = bytes.size() > 65557 ? bytes.size() - 65557 : 0;
    for (size_t i = bytes.size() - 22;; --i) {
        if (bytes[i] == 'P' && bytes[i + 1] == 'K' && bytes[i + 2] == 5 && bytes[i + 3] == 6) {
            eocd = i;
            break;
        }
        if (i == minpos) break;
    }
    if (eocd == std::string::npos) return entries;
    auto u16 = [&](size_t p) -> uint16_t {
        if (p + 2 > bytes.size()) return 0;
        return static_cast<uint16_t>(static_cast<unsigned char>(bytes[p]) |
                                     (static_cast<unsigned char>(bytes[p + 1]) << 8));
    };
    auto u32 = [&](size_t p) -> uint32_t {
        if (p + 4 > bytes.size()) return 0;
        return static_cast<uint32_t>(static_cast<unsigned char>(bytes[p])) |
               (static_cast<uint32_t>(static_cast<unsigned char>(bytes[p + 1])) << 8) |
               (static_cast<uint32_t>(static_cast<unsigned char>(bytes[p + 2])) << 16) |
               (static_cast<uint32_t>(static_cast<unsigned char>(bytes[p + 3])) << 24);
    };
    uint16_t count = u16(eocd + 10);
    uint32_t cd_offset = u32(eocd + 16);
    size_t p = cd_offset;
    for (uint16_t i = 0; i < count && p + 46 <= bytes.size(); ++i) {
        if (!(bytes[p] == 'P' && bytes[p + 1] == 'K' && bytes[p + 2] == 1 && bytes[p + 3] == 2)) break;
        ZipEntry e;
        e.method = u16(p + 10);
        e.comp_size = u32(p + 20);
        e.uncomp_size = u32(p + 24);
        uint16_t name_len = u16(p + 28);
        uint16_t extra_len = u16(p + 30);
        uint16_t comment_len = u16(p + 32);
        e.local_offset = u32(p + 42);
        if (p + 46 + name_len <= bytes.size()) e.name = bytes.substr(p + 46, name_len);
        entries.push_back(std::move(e));
        p += 46 + name_len + extra_len + comment_len;
    }
    return entries;
}

bool zip_read_entry(const std::string& bytes, const ZipEntry& e, std::string& out) {
    size_t p = static_cast<size_t>(e.local_offset);
    if (p + 30 > bytes.size()) return false;
    if (!(bytes[p] == 'P' && bytes[p + 1] == 'K' && bytes[p + 2] == 3 && bytes[p + 3] == 4)) return false;
    auto u16 = [&](size_t q) -> uint16_t {
        if (q + 2 > bytes.size()) return 0;
        return static_cast<uint16_t>(static_cast<unsigned char>(bytes[q]) |
                                     (static_cast<unsigned char>(bytes[q + 1]) << 8));
    };
    uint16_t name_len = u16(p + 26);
    uint16_t extra_len = u16(p + 28);
    size_t data = p + 30 + name_len + extra_len;
    if (data + e.comp_size > bytes.size()) return false;
    std::string raw = bytes.substr(data, static_cast<size_t>(e.comp_size));
    if (e.method == 0) { out = std::move(raw); return true; }
    if (e.method == 8) return inflate_zip_data(raw, out);
    return false;
}

std::string find_pdf_text_hex(const std::string& hex) {
    // Decode a PDF hex string. Handles UTF-16BE BOM and simple ASCII bytes.
    std::string bytes;
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    int hi = -1;
    for (char c : hex) {
        int v = val(c);
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else { bytes.push_back(static_cast<char>((hi << 4) | v)); hi = -1; }
    }
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFE &&
        static_cast<unsigned char>(bytes[1]) == 0xFF) {
        std::string out;
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
            unsigned cp = (static_cast<unsigned char>(bytes[i]) << 8) | static_cast<unsigned char>(bytes[i + 1]);
            if (cp >= 32 && cp < 127) out.push_back(static_cast<char>(cp));
            else if (cp == '\n' || cp == '\r' || cp == '\t') out.push_back(' ');
        }
        return out;
    }
    return bytes;
}

std::string unescape_pdf_string(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c != '\\' || i + 1 >= s.size()) { out.push_back(c); continue; }
        char n = s[++i];
        switch (n) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case '(': out.push_back('('); break;
            case ')': out.push_back(')'); break;
            case '\\': out.push_back('\\'); break;
            default:
                if (n >= '0' && n <= '7') {
                    int v = n - '0';
                    int cnt = 1;
                    while (cnt < 3 && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7') {
                        v = v * 8 + (s[++i] - '0');
                        ++cnt;
                    }
                    out.push_back(static_cast<char>(v & 0xFF));
                } else {
                    out.push_back(n);
                }
        }
    }
    return out;
}

// Minimal PDF content stream text extractor. Extracts literal and hex strings used with
// Tj/TJ/'/" operators and separates lines on T*/Td/TD/ET. It does not interpret embedded
// font encodings/ToUnicode maps; complex PDFs may extract partial or garbled text.
std::string pdf_stream_to_text(const std::string& stream) {
    std::string out;
    std::string pending;
    auto flush = [&]() {
        std::string t = trim(pending);
        if (!t.empty()) {
            if (!out.empty() && out.back() != '\n') out.push_back(' ');
            out += t;
        }
        pending.clear();
    };
    size_t i = 0;
    while (i < stream.size()) {
        char c = stream[i];
        if (c == '(') {
            ++i;
            std::string s;
            int depth = 1;
            while (i < stream.size() && depth > 0) {
                if (stream[i] == '\\' && i + 1 < stream.size()) {
                    s.push_back(stream[i]);
                    s.push_back(stream[i + 1]);
                    i += 2;
                    continue;
                }
                if (stream[i] == '(') { ++depth; s.push_back('('); }
                else if (stream[i] == ')') {
                    --depth;
                    if (depth > 0) s.push_back(')');
                } else s.push_back(stream[i]);
                ++i;
            }
            pending += unescape_pdf_string(s);
            continue;
        }
        if (c == '<' && i + 1 < stream.size() && stream[i + 1] != '<') {
            size_t end = stream.find('>', i + 1);
            if (end != std::string::npos) {
                pending += find_pdf_text_hex(stream.substr(i + 1, end - i - 1));
                i = end + 1;
                continue;
            }
        }
        if (std::isalpha(static_cast<unsigned char>(c))) {
            size_t j = i;
            while (j < stream.size() && (std::isalpha(static_cast<unsigned char>(stream[j])) || stream[j] == '*')) ++j;
            std::string op = stream.substr(i, j - i);
            if (op == "Tj" || op == "TJ" || op == "'" || op == "\"") {
                flush();
            } else if (op == "Td" || op == "TD" || op == "T*" || op == "ET") {
                flush();
                if (!out.empty() && out.back() != '\n') out.push_back('\n');
            }
            i = j;
            continue;
        }
        ++i;
    }
    flush();
    return out;
}

std::string url_join_simple(const std::string& base, const std::string& rel) {
    if (rel.find("://") != std::string::npos) return rel;
    // Resolve using simple scheme/host/path parsing (sufficient for crawling links).
    size_t scheme_end = base.find("://");
    if (scheme_end == std::string::npos) return rel;
    size_t host_start = scheme_end + 3;
    size_t path_start = base.find('/', host_start);
    std::string origin = path_start == std::string::npos ? base : base.substr(0, path_start);
    if (!rel.empty() && rel[0] == '/') return origin + rel;
    std::string path = base;
    size_t q = path.find_first_of("?#");
    if (q != std::string::npos) path = path.substr(0, q);
    size_t slash = path.rfind('/');
    std::string dir = slash == std::string::npos || slash < host_start ? origin + "/" : path.substr(0, slash + 1);
    return dir + rel;
}

} // namespace

std::string decode_html_entities(const std::string& in) {
    static const std::map<std::string, std::string> named = {
        {"nbsp", " "}, {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""},
        {"apos", "'"}, {"ndash", "-"}, {"mdash", "-"}, {"copy", "(c)"}, {"hellip", "..."},
        {"rsquo", "'"}, {"lsquo", "'"}, {"ldquo", "\""}, {"rdquo", "\""},
    };
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '&') { out.push_back(in[i]); continue; }
        size_t semi = in.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 12) { out.push_back('&'); continue; }
        std::string entity = in.substr(i + 1, semi - i - 1);
        bool done = false;
        if (!entity.empty() && entity[0] == '#') {
            unsigned long cp = 0;
            try {
                if (entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X'))
                    cp = std::stoul(entity.substr(2), nullptr, 16);
                else
                    cp = std::stoul(entity.substr(1), nullptr, 10);
                done = true;
            } catch (...) { done = false; }
            if (done) {
                if (cp < 0x80) out.push_back(static_cast<char>(cp));
                else if (cp < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else if (cp <= 0xFFFF) {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back('?');
                }
                i = semi;
                continue;
            }
        }
        auto it = named.find(to_lower(entity));
        if (it != named.end()) {
            out += it->second;
            i = semi;
            continue;
        }
        out.push_back('&');
    }
    return out;
}

void KbExtracted::rebuild_text() {
    text.clear();
    int last_page = 0;
    for (const auto& b : blocks) {
        if (b.page > 0 && b.page != last_page) {
            if (!text.empty()) text += "\n\n";
            text += "[page " + std::to_string(b.page) + "]\n";
            last_page = b.page;
        }
        if (!text.empty()) text += "\n\n";
        if (b.kind == "heading") {
            int lvl = std::max(1, std::min(6, b.level > 0 ? b.level : 2));
            text += std::string(static_cast<size_t>(lvl), '#') + " " + b.text;
        } else if (b.kind == "code") {
            text += "```\n" + b.text + "\n```";
        } else if (b.kind == "table") {
            text += b.text;
        } else {
            text += b.text;
        }
    }
    if (!text.empty() && text.back() != '\n') text.push_back('\n');
}

KbExtracted kb_extract_html(const std::string& html, const std::string& hint_title) {
    KbExtracted ex = html_blocks(html, hint_title);
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_markdown(const std::string& md, const std::string& hint_title) {
    KbExtracted ex;
    ex.ok = true;
    ex.method = "markdown";
    ex.mime = "text/markdown";
    ex.title = parse_meta_simple(md, "title");
    ex.author = parse_meta_simple(md, "author");
    ex.publication_date = parse_meta_simple(md, "date");
    ex.license = parse_meta_simple(md, "license");
    if (ex.title.empty()) ex.title = hint_title;

    std::string body = md;
    if (body.rfind("---", 0) == 0) {
        size_t end = body.find("\n---", 3);
        if (end != std::string::npos) body = body.substr(end + 4);
    }
    std::istringstream ss(body);
    std::string line;
    std::string para;
    bool in_code = false;
    std::string code;
    int lineno = 0;
    int para_start = 0;
    auto flush_para = [&]() {
        std::string t = trim(para);
        if (!t.empty()) {
            KbBlock b;
            b.kind = "paragraph";
            b.text = t;
            b.line_start = para_start;
            b.line_end = para_start + static_cast<int>(std::count(t.begin(), t.end(), '\n'));
            ex.blocks.push_back(std::move(b));
        }
        para.clear();
        para_start = 0;
    };
    while (std::getline(ss, line)) {
        ++lineno;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = trim(line);
        if (t.rfind("```", 0) == 0) {
            if (!in_code) {
                flush_para();
                in_code = true;
                code.clear();
            } else {
                KbBlock b;
                b.kind = "code";
                b.text = trim(code);
                b.line_start = std::max(1, lineno - static_cast<int>(std::count(code.begin(), code.end(), '\n')) - 1);
                b.line_end = lineno - 1;
                if (!b.text.empty()) ex.blocks.push_back(std::move(b));
                in_code = false;
            }
            continue;
        }
        if (in_code) {
            if (!code.empty()) code.push_back('\n');
            code += line;
            continue;
        }
        if (!t.empty() && t[0] == '#') {
            size_t lvl = 0;
            while (lvl < t.size() && t[lvl] == '#') ++lvl;
            if (lvl >= 2 && lvl <= 6 && lvl < t.size() && t[lvl] == ' ') {
                flush_para();
                KbBlock b;
                b.kind = "heading";
                b.level = static_cast<int>(lvl);
                b.text = trim(t.substr(lvl + 1));
                b.line_start = b.line_end = lineno;
                ex.title = ex.title.empty() && lvl == 1 ? b.text : ex.title;
                ex.blocks.push_back(std::move(b));
                continue;
            }
        }
        if (!t.empty() && (t[0] == '-' || t[0] == '*' || t[0] == '+')) {
            if (t.size() > 1 && t[1] == ' ') {
                flush_para();
                KbBlock b;
                b.kind = "list";
                b.text = trim(t.substr(2));
                b.line_start = b.line_end = lineno;
                ex.blocks.push_back(std::move(b));
                continue;
            }
        }
        if (t.find('|') != std::string::npos && std::count(t.begin(), t.end(), '|') >= 2) {
            flush_para();
            KbBlock b;
            b.kind = "table";
            b.text = t;
            b.line_start = b.line_end = lineno;
            ex.blocks.push_back(std::move(b));
            continue;
        }
        if (t.empty()) {
            flush_para();
            continue;
        }
        if (para.empty()) para_start = lineno;
        if (!para.empty()) para.push_back('\n');
        para += line;
    }
    if (in_code && !trim(code).empty()) {
        KbBlock b;
        b.kind = "code";
        b.text = trim(code);
        ex.blocks.push_back(std::move(b));
    }
    flush_para();
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_text(const std::string& text, const std::string& hint_title) {
    KbExtracted ex;
    ex.ok = true;
    ex.method = "text";
    ex.mime = "text/plain";
    ex.title = hint_title;
    std::istringstream ss(text);
    std::string line;
    int lineno = 0;
    std::string para;
    int para_start = 0;
    auto flush = [&]() {
        std::string t = trim(para);
        if (!t.empty()) {
            KbBlock b;
            b.kind = "paragraph";
            b.text = t;
            b.line_start = para_start;
            b.line_end = lineno - 1;
            ex.blocks.push_back(std::move(b));
        }
        para.clear();
    };
    while (std::getline(ss, line)) {
        ++lineno;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line).empty()) {
            flush();
            continue;
        }
        if (para.empty()) para_start = lineno;
        if (!para.empty()) para.push_back('\n');
        para += line;
    }
    flush();
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_csv(const std::string& csv, const std::string& hint_title) {
    KbExtracted ex;
    ex.ok = true;
    ex.method = "csv";
    ex.mime = "text/csv";
    ex.title = hint_title;
    std::istringstream ss(csv);
    std::string line;
    int lineno = 0;
    while (std::getline(ss, line)) {
        ++lineno;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line).empty()) continue;
        char delim = ',';
        if (line.find('\t') != std::string::npos) delim = '\t';
        else if (line.find(';') != std::string::npos && line.find(',') == std::string::npos) delim = ';';
        auto parts = split(line, delim);
        for (auto& p : parts) p = trim(p);
        KbBlock b;
        b.kind = "table";
        b.text = join(parts, " | ");
        b.line_start = b.line_end = lineno;
        ex.blocks.push_back(std::move(b));
    }
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_json(const std::string& bytes, const std::string& hint_title) {
    KbExtracted ex;
    ex.ok = true;
    ex.method = "json";
    ex.mime = "application/json";
    ex.title = hint_title;
    // Preserve structured data as pretty text. If valid JSON, pretty-print with 2 spaces.
    std::string err;
    Json j;
    if (Json::parse(bytes, j, &err)) {
        KbBlock b;
        b.kind = "code";
        b.text = j.dump(2);
        b.line_start = 1;
        b.line_end = static_cast<int>(std::count(b.text.begin(), b.text.end(), '\n')) + 1;
        ex.blocks.push_back(std::move(b));
    } else {
        return kb_extract_code(bytes, hint_title);
    }
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_code(const std::string& bytes, const std::string& hint_title) {
    KbExtracted ex;
    ex.ok = true;
    ex.method = "code";
    ex.mime = "text/plain";
    ex.title = hint_title;
    KbBlock b;
    b.kind = "code";
    b.text = bytes;
    while (!b.text.empty() && (b.text.back() == '\n' || b.text.back() == '\r')) b.text.pop_back();
    b.line_start = 1;
    b.line_end = static_cast<int>(std::count(b.text.begin(), b.text.end(), '\n')) + 1;
    if (!b.text.empty()) ex.blocks.push_back(std::move(b));
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_pdf(const std::string& bytes, const std::string& hint_title) {
    KbExtracted ex;
    ex.method = "pdf-basic-zlib";
    ex.mime = "application/pdf";
    ex.title = hint_title;
    if (bytes.rfind("%PDF-", 0) != 0) {
        ex.error = "not a PDF file (missing %PDF- header)";
        return ex;
    }
    struct Obj {
        std::string body;
        std::string dict;
        std::string stream;
        bool has_stream = false;
    };
    std::map<int, Obj> objs;
    size_t pos = 0;
    while (pos < bytes.size()) {
        size_t obj = bytes.find(" obj", pos);
        if (obj == std::string::npos) break;
        // Parse "<object-number> <generation> obj".
        size_t gen_end = obj;
        while (gen_end > 0 && std::isspace(static_cast<unsigned char>(bytes[gen_end - 1]))) --gen_end;
        size_t gen_start = gen_end;
        while (gen_start > 0 && std::isdigit(static_cast<unsigned char>(bytes[gen_start - 1]))) --gen_start;
        size_t num_end = gen_start;
        while (num_end > 0 && std::isspace(static_cast<unsigned char>(bytes[num_end - 1]))) --num_end;
        size_t num_start = num_end;
        while (num_start > 0 && std::isdigit(static_cast<unsigned char>(bytes[num_start - 1]))) --num_start;
        if (num_start == num_end) { pos = obj + 4; continue; }
        int num = std::atoi(bytes.substr(num_start, num_end - num_start).c_str());
        size_t body_start = obj + 4;
        size_t endobj = bytes.find("endobj", body_start);
        if (endobj == std::string::npos) break;
        std::string body = bytes.substr(body_start, endobj - body_start);
        Obj o;
        size_t s = body.find("stream");
        if (s != std::string::npos) {
            o.has_stream = true;
            o.dict = body.substr(0, s);
            size_t data_start = s + 6;
            if (data_start < body.size() && body[data_start] == '\r') ++data_start;
            if (data_start < body.size() && body[data_start] == '\n') ++data_start;
            size_t data_end = body.rfind("endstream");
            if (data_end != std::string::npos && data_end >= data_start) {
                o.stream = body.substr(data_start, data_end - data_start);
            }
        } else {
            o.dict = body;
            o.body = body;
        }
        objs[num] = std::move(o);
        pos = endobj + 6;
    }
    auto decode_stream = [&](const Obj& o) -> std::string {
        if (!o.has_stream) return "";
        if (o.dict.find("/FlateDecode") != std::string::npos) {
            std::string dec;
            if (inflate_zlib_data(o.stream, dec)) return dec;
        }
        return o.stream;
    };
    // Extract title from standard Info /Title entries.
    for (const auto& [num, o] : objs) {
        (void)num;
        size_t t = o.dict.find("/Title");
        if (t != std::string::npos) {
            size_t lp = o.dict.find('(', t);
            if (lp != std::string::npos) {
                size_t rp = o.dict.find(')', lp + 1);
                if (rp != std::string::npos && ex.title == hint_title) {
                    std::string v = trim(unescape_pdf_string(o.dict.substr(lp + 1, rp - lp - 1)));
                    if (!v.empty()) ex.title = v;
                }
            }
        }
    }
    std::vector<int> page_objs;
    for (const auto& [num, o] : objs) {
        if (o.dict.find("/Type") != std::string::npos &&
            o.dict.find("/Page") != std::string::npos &&
            o.dict.find("/Pages") == std::string::npos) {
            page_objs.push_back(num);
        }
    }
    std::sort(page_objs.begin(), page_objs.end());
    int page_no = 0;
    auto add_page_text = [&](int pno, const std::string& text) {
        std::string t = trim(text);
        if (t.empty()) return;
        KbBlock b;
        b.kind = "paragraph";
        b.text = t;
        b.page = pno;
        ex.blocks.push_back(std::move(b));
    };
    for (int pnum : page_objs) {
        ++page_no;
        const Obj& p = objs[pnum];
        std::string all;
        size_t c = p.dict.find("/Contents");
        if (c != std::string::npos) {
            // Contents can be a reference or an array of references.
            size_t scan = c + 9;
            while (scan < p.dict.size()) {
                size_t r = p.dict.find(" R", scan);
                if (r == std::string::npos) break;
                // ignore references beyond this line? stop at /Resources or >> 
                size_t gen_end = r;
                while (gen_end > 0 && std::isspace(static_cast<unsigned char>(p.dict[gen_end - 1]))) --gen_end;
                size_t gen_start = gen_end;
                while (gen_start > 0 && std::isdigit(static_cast<unsigned char>(p.dict[gen_start - 1]))) --gen_start;
                size_t obj_end = gen_start;
                while (obj_end > 0 && std::isspace(static_cast<unsigned char>(p.dict[obj_end - 1]))) --obj_end;
                size_t obj_start = obj_end;
                while (obj_start > 0 && std::isdigit(static_cast<unsigned char>(p.dict[obj_start - 1]))) --obj_start;
                if (obj_start == obj_end) { scan = r + 2; continue; }
                int ref = std::atoi(p.dict.substr(obj_start, obj_end - obj_start).c_str());
                auto it = objs.find(ref);
                if (it != objs.end()) {
                    std::string dec = decode_stream(it->second);
                    std::string txt = pdf_stream_to_text(dec);
                    all += txt + "\n";
                }
                scan = r + 2;
                if (p.dict.find(">>", scan) != std::string::npos &&
                    (p.dict.find("/Resources", scan) != std::string::npos ||
                     (p.dict.find("/Resources", c) != std::string::npos && p.dict.find("/Resources", c) > c && scan > p.dict.find("/Resources", c)))) {
                    break;
                }
            }
        }
        add_page_text(page_no, all);
    }
    if (page_objs.empty()) {
        // Fallback: decode streams that contain text operators.
        int fallback_page = 0;
        for (const auto& [num, o] : objs) {
            (void)num;
            std::string s = pdf_stream_to_text(decode_stream(o));
            if (trim(s).empty()) continue;
            ++fallback_page;
            add_page_text(fallback_page, s);
        }
    }
    if (ex.blocks.empty()) {
        ex.error = "no extractable text found in PDF (scanned/image PDFs need OCR and are not supported)";
        return ex;
    }
    ex.ok = true;
    ex.rebuild_text();
    return ex;
}

KbExtracted kb_extract_epub(const std::string& bytes, const std::string& hint_title) {
    KbExtracted ex;
    ex.method = "epub-zip";
    ex.mime = "application/epub+zip";
    ex.title = hint_title;
    auto entries = read_zip_entries(bytes);
    if (entries.empty()) {
        ex.error = "not a valid EPUB/ZIP container";
        return ex;
    }
    std::map<std::string, ZipEntry> by_name;
    for (const auto& e : entries) by_name[e.name] = e;
    auto read_name = [&](const std::string& name, std::string& out) -> bool {
        auto it = by_name.find(name);
        if (it == by_name.end()) return false;
        return zip_read_entry(bytes, it->second, out);
    };
    std::string container;
    if (!read_name("META-INF/container.xml", container)) {
        ex.error = "EPUB container.xml missing";
        return ex;
    }
    std::string opf_path;
    size_t rf = container.find("<rootfile");
    if (rf != std::string::npos) opf_path = attr_value(container.substr(rf, container.find('>', rf) - rf + 1), "full-path");
    if (opf_path.empty()) {
        for (const auto& e : entries) if (e.name.size() > 4 && e.name.substr(e.name.size() - 4) == ".opf") { opf_path = e.name; break; }
    }
    std::string opf;
    if (opf_path.empty() || !read_name(opf_path, opf)) {
        ex.error = "EPUB package document (.opf) missing";
        return ex;
    }
    // Directory of the OPF file for resolving relative hrefs.
    size_t slash = opf_path.rfind('/');
    std::string base_dir = slash == std::string::npos ? "" : opf_path.substr(0, slash + 1);
    auto meta_text = [&](const std::string& tag) -> std::string {
        std::string low = to_lower(opf);
        std::string open = "<" + tag;
        size_t p = low.find(open);
        if (p == std::string::npos || p + open.size() >= opf.size()) return "";
        char nxt = opf[p + open.size()];
        if (!std::isspace(static_cast<unsigned char>(nxt)) && nxt != '>') return "";
        size_t gt = opf.find('>', p);
        if (gt == std::string::npos) return "";
        size_t close = low.find("</" + tag + ">", gt);
        if (close == std::string::npos) return "";
        return trim(decode_html_entities(opf.substr(gt + 1, close - gt - 1)));
    };
    ex.title = meta_text("dc:title");
    if (ex.title.empty()) ex.title = hint_title;
    ex.author = meta_text("dc:creator");
    ex.publication_date = meta_text("dc:date");
    ex.license = meta_text("dc:rights");
    std::map<std::string, std::string> manifest;
    size_t p = 0;
    while ((p = opf.find("<item", p)) != std::string::npos) {
        size_t gt = opf.find('>', p);
        if (gt == std::string::npos) break;
        std::string tag = opf.substr(p, gt - p + 1);
        std::string id = attr_value(tag, "id");
        std::string href = attr_value(tag, "href");
        if (!id.empty() && !href.empty()) manifest[id] = href;
        p = gt + 1;
    }
    std::vector<std::string> spine;
    p = 0;
    while ((p = opf.find("<itemref", p)) != std::string::npos) {
        size_t gt = opf.find('>', p);
        if (gt == std::string::npos) break;
        std::string idref = attr_value(opf.substr(p, gt - p + 1), "idref");
        auto it = manifest.find(idref);
        if (it != manifest.end()) spine.push_back(it->second);
        p = gt + 1;
    }
    if (spine.empty()) {
        for (const auto& [id, href] : manifest) {
            (void)id;
            if (href.find(".xhtml") != std::string::npos || href.find(".html") != std::string::npos) spine.push_back(href);
        }
    }
    int section = 0;
    for (const auto& href : spine) {
        std::string name = href;
        size_t hash = name.find('#');
        if (hash != std::string::npos) name = name.substr(0, hash);
        std::string full = base_dir + name;
        std::string xhtml;
        if (!read_name(full, xhtml)) continue;
        KbExtracted part = html_blocks(xhtml, "");
        ++section;
        for (auto& b : part.blocks) {
            b.page = section;
            ex.blocks.push_back(std::move(b));
        }
    }
    if (ex.blocks.empty()) {
        ex.error = "no readable XHTML content found in EPUB";
        return ex;
    }
    ex.ok = true;
    ex.rebuild_text();
    return ex;
}

std::string kb_detect_mime(const std::string& filename, const std::string& declared, const std::string& bytes) {
    std::string d = to_lower(declared);
    size_t semi = d.find(';');
    if (semi != std::string::npos) d = trim(d.substr(0, semi));
    if (!d.empty()) {
        if (d == "application/xhtml+xml") return "text/html";
        if (d == "application/xml" || d == "text/xml") return d;
        if (d == "application/epub+zip" || d == "application/pdf" || d == "text/html" ||
            d == "text/markdown" || d == "text/plain" || d == "application/json" || d == "text/csv") return d;
    }
    std::string ext = to_lower(filename);
    size_t dot = ext.rfind('.');
    if (dot != std::string::npos) ext = ext.substr(dot);
    else ext.clear();
    if (ext == ".pdf") return "application/pdf";
    if (ext == ".epub") return "application/epub+zip";
    if (ext == ".html" || ext == ".htm" || ext == ".xhtml") return "text/html";
    if (ext == ".md" || ext == ".markdown") return "text/markdown";
    if (ext == ".json") return "application/json";
    if (ext == ".csv" || ext == ".tsv") return "text/csv";
    if (bytes.rfind("%PDF-", 0) == 0) return "application/pdf";
    std::string head = to_lower(bytes.substr(0, 512));
    if (head.find("<html") != std::string::npos || head.find("<!doctype html") != std::string::npos) return "text/html";
    if (bytes.size() > 4 && static_cast<unsigned char>(bytes[0]) == 'P' && bytes[1] == 'K') return "application/epub+zip";
    return "text/plain";
}

KbExtracted kb_extract_document(const std::string& bytes, const std::string& format_hint,
                                const std::string& hint_title) {
    std::string mime = kb_detect_mime(format_hint, format_hint, bytes);
    std::string h = to_lower(format_hint);
    if (h == "pdf" || mime == "application/pdf") return kb_extract_pdf(bytes, hint_title);
    if (h == "epub" || mime == "application/epub+zip") return kb_extract_epub(bytes, hint_title);
    if (h == "markdown" || mime == "text/markdown") return kb_extract_markdown(bytes, hint_title);
    if (mime == "text/html") return kb_extract_html(bytes, hint_title);
    if (h == "csv" || mime == "text/csv") return kb_extract_csv(bytes, hint_title);
    if (h == "json" || mime == "application/json") return kb_extract_json(bytes, hint_title);
    if (h == "code") return kb_extract_code(bytes, hint_title);
    return kb_extract_text(bytes, hint_title);
}

std::vector<std::string> kb_extract_links(const std::string& html, const std::string& base_url) {
    std::vector<std::string> out;
    std::string low = to_lower(html);
    size_t p = 0;
    while ((p = low.find("<a", p)) != std::string::npos) {
        size_t gt = html.find('>', p);
        if (gt == std::string::npos) break;
        std::string tag = html.substr(p, gt - p + 1);
        std::string href = attr_value(tag, "href");
        if (!href.empty() && href[0] != '#' && to_lower(href).rfind("javascript:", 0) != 0 &&
            to_lower(href).rfind("mailto:", 0) != 0) {
            std::string abs = url_join_simple(base_url, href);
            size_t hash = abs.find('#');
            if (hash != std::string::npos) abs = abs.substr(0, hash);
            if (abs.rfind("http://", 0) == 0 || abs.rfind("https://", 0) == 0) out.push_back(abs);
        }
        p = gt + 1;
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string kb_extract_canonical(const std::string& html, const std::string& base_url) {
    std::string low = to_lower(html);
    size_t p = 0;
    while ((p = low.find("<link", p)) != std::string::npos) {
        size_t gt = html.find('>', p);
        if (gt == std::string::npos) break;
        std::string tag = html.substr(p, gt - p + 1);
        if (to_lower(attr_value(tag, "rel")).find("canonical") != std::string::npos) {
            std::string href = attr_value(tag, "href");
            if (!href.empty()) return url_join_simple(base_url, href);
        }
        p = gt + 1;
    }
    return "";
}

} // namespace dd
