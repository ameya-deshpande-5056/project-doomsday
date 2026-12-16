// PROJECT DOOMSDAY - local conversation storage (documented, exportable JSON).
#pragma once

#include "json.hpp"

#include <string>
#include <vector>

namespace dd {

struct ChatMessage {
    std::string role;       // "system", "user", "assistant"
    std::string content;
    std::string timestamp;  // ISO-8601 UTC

    Json to_json() const;
    static ChatMessage from_json(const Json& j);
};

struct Conversation {
    std::string id;
    std::string title;
    std::string model;
    std::string created_at;
    std::string updated_at;
    std::vector<ChatMessage> messages;

    Json to_json() const;
    static bool from_json(const Json& j, Conversation& out);
    std::string markdown() const;
};

class ConversationStore {
public:
    explicit ConversationStore(std::string dir);
    const std::string& dir() const { return dir_; }

    bool ensure_dir() const;
    std::vector<Conversation> list() const;            // sorted by updated_at descending
    bool exists(const std::string& id) const;
    bool load(const std::string& id, Conversation& out, std::string* err = nullptr) const;
    bool save(const Conversation& conv, std::string* err = nullptr) const;
    bool remove(const std::string& id, std::string* err = nullptr) const;

    // Export/import. Formats: "json" or "md".
    bool export_to(const std::string& id, const std::string& format, const std::string& out_path,
                   std::string* err = nullptr) const;
    bool import_file(const std::string& path, Conversation& out, std::string* err = nullptr) const;

    std::string new_id() const;
    static std::string title_from_text(const std::string& text);
    static bool valid_id(const std::string& id);

private:
    std::string path_for(const std::string& id) const;
    std::string dir_;
};

} // namespace dd
