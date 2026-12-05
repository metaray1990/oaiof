#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace oaiof {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() : value_(std::monostate{}) {}
    Json(std::nullptr_t) : value_(std::monostate{}) {}
    Json(bool b) : value_(b) {}
    Json(int i) : value_(static_cast<double>(i)) {}
    Json(int64_t i) : value_(static_cast<double>(i)) {}
    Json(size_t i) : value_(static_cast<double>(i)) {}
    Json(double d) : value_(d) {}
    Json(const char* s) : value_(std::string(s ? s : "")) {}
    Json(std::string s) : value_(std::move(s)) {}
    Json(Array arr) : value_(std::move(arr)) {}
    Json(Object obj) : value_(std::move(obj)) {}

    static Json object() { return Json(Object{}); }
    static Json array() { return Json(Array{}); }

    Type type() const;
    bool is_null() const { return type() == Type::Null; }
    bool is_bool() const { return type() == Type::Bool; }
    bool is_number() const { return type() == Type::Number; }
    bool is_string() const { return type() == Type::String; }
    bool is_array() const { return type() == Type::Array; }
    bool is_object() const { return type() == Type::Object; }

    bool as_bool(bool fallback = false) const;
    int64_t as_int(int64_t fallback = 0) const;
    double as_double(double fallback = 0.0) const;
    const std::string& as_string() const;
    std::string as_string_or(const std::string& fallback) const;
    const Array& as_array() const;
    Array& as_array_mut();
    const Object& as_object() const;
    Object& as_object_mut();

    bool contains(const std::string& key) const;
    const Json* find(const std::string& key) const;
    Json* find_mut(const std::string& key);
    Json& operator[](const std::string& key);
    void push_back(Json item);

    std::string get_string(const std::string& key, const std::string& fallback = "") const;
    int64_t get_int(const std::string& key, int64_t fallback = 0) const;
    double get_double(const std::string& key, double fallback = 0.0) const;
    bool get_bool(const std::string& key, bool fallback = false) const;

    std::string dump() const;

    static std::optional<Json> parse(const std::string& text, std::string* error = nullptr);

private:
    std::variant<std::monostate, bool, double, std::string, Array, Object> value_;
};

} // namespace oaiof
