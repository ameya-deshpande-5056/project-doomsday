#include "knowledge.hpp"
#include "util.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace dd {

namespace {

std::string strip_html(const std::string& html) {
    std::string out;
    out.reserve(html.size());
    bool in_tag = false;
    bool in_script = false;
    std::string tag;
    for (size_t i = 0; i < html.size(); ++i) {
        char c = html[i];
        if (!in_tag) {
            if (c == '<') {
                in_tag = true;
                tag.clear();
            } else {
                if (!in_script) out.push_back(c);
            }
        } else {
            if (c == '>') {
                in_tag = false;
                std::string t = to_lower(trim(tag));
                if (t == "script" || t == "style") in_script = true;
                else if (t == "/script" || t == "/style") in_script = false;
                if (t == "p" || t == "/p" || t == "br" || t == "/div" || t == "div" || t == "li" || t == "/h1" ||
                    t == "/h2" || t == "/h3" || t == "/tr") out.push_back('\n');
            } else {
                tag.push_back(c);
            }
        }
    }
    // Decode a few common entities.
    auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all(out, "&nbsp;", " ");
    replace_all(out, "&amp;", "&");
    replace_all(out, "&lt;", "<");
    replace_all(out, "&gt;", ">");
    replace_all(out, "&quot;", "\"");
    return out;
}

std::string kind_of(const std::string& ext_lower) {
    if (ext_lower == ".txt" || ext_lower == ".org" || ext_lower == ".rst") return "text";
    if (ext_lower == ".md" || ext_lower == ".markdown") return "markdown";
    if (ext_lower == ".html" || ext_lower == ".htm") return "html";
    return "unsupported";
}

} // namespace

bool KnowledgeLibrary::exists() const { return is_directory(root_); }

std::vector<KnowledgeDoc> KnowledgeLibrary::list() const {
    std::vector<KnowledgeDoc> out;
    std::error_code ec;
    if (!fs::is_directory(root_, ec)) return out;
    for (fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (!it->is_regular_file(ec)) continue;
        std::string p = it->path().string();
        std::string ext = to_lower(it->path().extension().string());
        std::string kind = kind_of(ext);
        if (kind == "unsupported") continue;
        KnowledgeDoc d;
        d.path = fs::relative(it->path(), root_, ec).generic_string();
        d.title = it->path().filename().string();
        d.bytes = it->file_size(ec);
        d.kind = kind;
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end(), [](const KnowledgeDoc& a, const KnowledgeDoc& b) { return a.path < b.path; });
    return out;
}

bool KnowledgeLibrary::read_document(const std::string& rel_path, std::string& text, std::string* err) const {
    std::string full = path_join(root_, rel_path);
    std::error_code ec;
    if (!fs::is_regular_file(full, ec)) {
        if (err) *err = "document not found: " + rel_path;
        return false;
    }
    // Restrict to files physically inside the library root.
    auto canon_root = fs::weakly_canonical(root_, ec);
    auto canon_file = fs::weakly_canonical(full, ec);
    if (!ec) {
        auto rs = canon_root.string();
        auto fsx = canon_file.string();
        if (fsx.rfind(rs, 0) != 0) {
            if (err) *err = "path is outside the knowledge library";
            return false;
        }
    }
    std::string raw;
    if (!read_file(full, raw, err)) return false;
    std::string kind = kind_of(to_lower(fs::path(full).extension().string()));
    if (kind == "html") text = strip_html(raw);
    else text = raw;
    return true;
}

std::vector<KnowledgeHit> KnowledgeLibrary::search(const std::string& query, int limit) const {
    std::vector<KnowledgeHit> hits;
    std::string q = to_lower(query);
    if (q.empty()) return hits;
    for (const auto& doc : list()) {
        std::string text;
        if (!read_document(doc.path, text)) continue;
        std::istringstream ss(text);
        std::string line;
        int lineno = 0;
        while (std::getline(ss, line)) {
            ++lineno;
            std::string low = to_lower(line);
            size_t pos = low.find(q);
            if (pos == std::string::npos) continue;
            KnowledgeHit h;
            h.path = doc.path;
            h.title = doc.title;
            h.line = lineno;
            size_t start = pos > 40 ? pos - 40 : 0;
            size_t len = std::min<size_t>(line.size() - start, query.size() + 100);
            h.excerpt = trim(line.substr(start, len));
            hits.push_back(std::move(h));
            if (static_cast<int>(hits.size()) >= limit) return hits;
        }
    }
    return hits;
}

} // namespace dd
