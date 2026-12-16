#include "conversation.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>

namespace fs = std::filesystem;

namespace dd {

Json ChatMessage::to_json() const {
    Json j = Json::object();
    j["role"] = role;
    j["content"] = content;
    j["timestamp"] = timestamp;
    return j;
}

ChatMessage ChatMessage::from_json(const Json& j) {
    ChatMessage m;
    m.role = j.at("role").as_string();
    m.content = j.at("content").as_string();
    m.timestamp = j.at("timestamp").as_string();
    return m;
}

Json Conversation::to_json() const {
    Json j = Json::object();
    j["format"] = "doomsday.conversation.v1";
    j["id"] = id;
    j["title"] = title;
    j["model"] = model;
    j["created_at"] = created_at;
    j["updated_at"] = updated_at;
    Json arr = Json::array();
    for (const auto& m : messages) arr.push_back(m.to_json());
    j["messages"] = arr;
    return j;
}

bool Conversation::from_json(const Json& j, Conversation& out) {
    if (!j.is_object()) return false;
    out = Conversation();
    out.id = j.at("id").as_string();
    out.title = j.at("title").as_string();
    out.model = j.at("model").as_string();
    out.created_at = j.at("created_at").as_string();
    out.updated_at = j.at("updated_at").as_string();
    const Json& msgs = j.at("messages");
    if (!msgs.is_array()) return false;
    for (const auto& m : msgs.array_items()) {
        if (!m.is_object()) return false;
        out.messages.push_back(ChatMessage::from_json(m));
    }
    return true;
}

std::string Conversation::markdown() const {
    std::string out;
    out += "# " + (title.empty() ? id : title) + "\n\n";
    out += "- Conversation ID: " + id + "\n";
    out += "- Model: " + (model.empty() ? "(unknown)" : model) + "\n";
    out += "- Created: " + created_at + "\n";
    out += "- Updated: " + updated_at + "\n";
    out += "- Format: PROJECT DOOMSDAY conversation export (Markdown)\n\n---\n\n";
    for (const auto& m : messages) {
        std::string who = m.role;
        if (m.role == "user") who = "User";
        else if (m.role == "assistant") who = "Assistant";
        else if (m.role == "system") who = "System";
        out += "## " + who;
        if (!m.timestamp.empty()) out += " (" + m.timestamp + ")";
        out += "\n\n" + m.content + "\n\n---\n\n";
    }
    return out;
}

ConversationStore::ConversationStore(std::string dir) : dir_(std::move(dir)) {}

bool ConversationStore::ensure_dir() const { return make_dirs(dir_); }

std::string ConversationStore::path_for(const std::string& id) const {
    return path_join(dir_, id + ".json");
}

bool ConversationStore::valid_id(const std::string& id) {
    if (id.empty() || id.size() > 100) return false;
    for (unsigned char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return id != "." && id != "..";
}

std::string ConversationStore::new_id() const {
    std::random_device rd;
    uint32_t r = (static_cast<uint32_t>(rd()) ^ static_cast<uint32_t>(rd() << 16)) & 0xFFFF;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04x", r);
    return "conv-" + timestamp_for_id() + "-" + buf;
}

std::string ConversationStore::title_from_text(const std::string& text) {
    std::string t = trim(text);
    // Collapse newlines/spaces to single spaces.
    std::string out;
    bool last_space = false;
    for (unsigned char c : t) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            last_space = true;
            continue;
        }
        if (last_space && !out.empty()) out.push_back(' ');
        last_space = false;
        out.push_back(static_cast<char>(c));
        if (out.size() >= 64) break;
    }
    if (out.empty()) return "Untitled conversation";
    if (t.size() > 64) out += "...";
    return out;
}

bool ConversationStore::exists(const std::string& id) const {
    return valid_id(id) && file_exists(path_for(id));
}

std::vector<Conversation> ConversationStore::list() const {
    std::vector<Conversation> out;
    std::error_code ec;
    if (!fs::is_directory(dir_, ec)) return out;
    for (const auto& ent : fs::directory_iterator(dir_, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        if (!ent.is_regular_file(ec)) continue;
        auto p = ent.path();
        if (p.extension() != ".json") continue;
        std::string text;
        if (!read_file(p.string(), text)) continue;
        Json j;
        if (!Json::parse(text, j)) continue;
        Conversation c;
        if (!Conversation::from_json(j, c)) continue;
        if (c.id.empty()) c.id = p.stem().string();
        out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(), [](const Conversation& a, const Conversation& b) {
        if (a.updated_at != b.updated_at) return a.updated_at > b.updated_at;
        return a.id > b.id;
    });
    return out;
}

bool ConversationStore::load(const std::string& id, Conversation& out, std::string* err) const {
    if (!valid_id(id)) {
        if (err) *err = "invalid conversation id: " + id;
        return false;
    }
    std::string text;
    if (!read_file(path_for(id), text, err)) return false;
    Json j;
    if (!Json::parse(text, j, err)) return false;
    if (!Conversation::from_json(j, out)) {
        if (err) *err = "invalid conversation format in " + id;
        return false;
    }
    if (out.id.empty()) out.id = id;
    return true;
}

bool ConversationStore::save(const Conversation& conv, std::string* err) const {
    if (!valid_id(conv.id)) {
        if (err) *err = "invalid conversation id: " + conv.id;
        return false;
    }
    if (!ensure_dir()) {
        if (err) *err = "cannot create conversation directory: " + dir_;
        return false;
    }
    return write_file_atomic(path_for(conv.id), conv.to_json().dump(2) + "\n", err);
}

bool ConversationStore::remove(const std::string& id, std::string* err) const {
    if (!valid_id(id)) {
        if (err) *err = "invalid conversation id: " + id;
        return false;
    }
    std::error_code ec;
    if (!fs::remove(path_for(id), ec)) {
        if (err) *err = "cannot remove conversation " + id + (ec ? ": " + ec.message() : "");
        return false;
    }
    return true;
}

bool ConversationStore::export_to(const std::string& id, const std::string& format, const std::string& out_path,
                                  std::string* err) const {
    Conversation c;
    if (!load(id, c, err)) return false;
    std::string fmt = to_lower(format);
    std::string data;
    if (fmt == "json") data = c.to_json().dump(2) + "\n";
    else if (fmt == "md" || fmt == "markdown") data = c.markdown();
    else {
        if (err) *err = "unknown export format: " + format + " (use json or md)";
        return false;
    }
    if (out_path.empty() || out_path == "-") {
        std::fwrite(data.data(), 1, data.size(), stdout);
        return true;
    }
    return write_file_atomic(out_path, data, err);
}

bool ConversationStore::import_file(const std::string& path, Conversation& out, std::string* err) const {
    std::string text;
    if (!read_file(path, text, err)) return false;
    Json j;
    if (!Json::parse(text, j, err)) return false;
    if (!Conversation::from_json(j, out)) {
        if (err) *err = "file is not a PROJECT DOOMSDAY conversation JSON";
        return false;
    }
    if (out.id.empty() || !valid_id(out.id) || exists(out.id)) {
        // Never overwrite an existing conversation; assign a new id.
        std::string base = out.id.empty() ? new_id() : out.id;
        out.id = base + "-" + timestamp_for_id();
        while (exists(out.id)) out.id += "x";
    }
    if (out.created_at.empty()) out.created_at = iso_utc_now();
    if (out.updated_at.empty()) out.updated_at = iso_utc_now();
    if (!save(out, err)) return false;
    return true;
}

} // namespace dd
