// PROJECT DOOMSDAY - minimal JSON parser/serializer (no external dependencies).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace dd {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool v) : type_(Type::Bool), b_(v) {}
    Json(int v) : type_(Type::Number), num_(v) {}
    Json(int64_t v) : type_(Type::Number), num_(static_cast<double>(v)) {}
    Json(uint32_t v) : type_(Type::Number), num_(v) {}
    Json(uint64_t v) : type_(Type::Number), num_(static_cast<double>(v)) {}
    Json(double v) : type_(Type::Number), num_(v) {}
    Json(const char* v) : type_(Type::String), str_(v ? v : "") {}
    Json(const std::string& v) : type_(Type::String), str_(v) {}
    Json(std::string&& v) : type_(Type::String), str_(std::move(v)) {}

    static Json array() {
        Json j;
        j.type_ = Type::Array;
        return j;
    }
    static Json object() {
        Json j;
        j.type_ = Type::Object;
        return j;
    }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool def = false) const { return type_ == Type::Bool ? b_ : def; }
    double as_double(double def = 0.0) const { return type_ == Type::Number ? num_ : def; }
    int64_t as_int(int64_t def = 0) const {
        return type_ == Type::Number ? static_cast<int64_t>(num_) : def;
    }
    int as_int32(int def = 0) const { return static_cast<int>(as_int(def)); }
    uint64_t as_u64(uint64_t def = 0) const {
        return type_ == Type::Number && num_ >= 0 ? static_cast<uint64_t>(num_) : def;
    }
    const std::string& as_string() const {
        static const std::string empty;
        return type_ == Type::String ? str_ : empty;
    }
    std::string as_string(const std::string& def) const { return type_ == Type::String ? str_ : def; }

    // Object access.
    bool contains(const std::string& key) const {
        return type_ == Type::Object && obj_.find(key) != obj_.end();
    }
    Json& operator[](const std::string& key) {
        if (type_ == Type::Null) type_ = Type::Object;
        return obj_[key];
    }
    const Json& at(const std::string& key) const {
        static const Json null_json;
        if (type_ != Type::Object) return null_json;
        auto it = obj_.find(key);
        return it == obj_.end() ? null_json : it->second;
    }
    const Object& object_items() const { return obj_; }

    // Array access.
    void push_back(Json v) {
        if (type_ == Type::Null) type_ = Type::Array;
        arr_.push_back(std::move(v));
    }
    const Array& array_items() const { return arr_; }
    size_t size() const { return type_ == Type::Array ? arr_.size() : (type_ == Type::Object ? obj_.size() : 0); }

    std::string dump(int indent = -1) const;
    static Json parse(const std::string& text, std::string* error = nullptr);
    static bool parse(const std::string& text, Json& out, std::string* error = nullptr);

private:
    void dump_to(std::string& out, int indent, int depth) const;

    Type type_ = Type::Null;
    bool b_ = false;
    double num_ = 0.0;
    std::string str_;
    Array arr_;
    Object obj_;
};

} // namespace dd
