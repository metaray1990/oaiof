#include "mcp/json_lite.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace oaiof {

Json::Type Json::type() const {
    if (std::holds_alternative<std::monostate>(value_)) return Type::Null;
    if (std::holds_alternative<bool>(value_)) return Type::Bool;
    if (std::holds_alternative<double>(value_)) return Type::Number;
    if (std::holds_alternative<std::string>(value_)) return Type::String;
    if (std::holds_alternative<Array>(value_)) return Type::Array;
    return Type::Object;
}

bool Json::as_bool(bool fallback) const {
    if (auto* p = std::get_if<bool>(&value_)) return *p;
    return fallback;
}

int64_t Json::as_int(int64_t fallback) const {
    if (auto* p = std::get_if<double>(&value_)) return static_cast<int64_t>(std::llround(*p));
    return fallback;
}

double Json::as_double(double fallback) const {
    if (auto* p = std::get_if<double>(&value_)) return *p;
    return fallback;
}

const std::string& Json::as_string() const {
    static const std::string kEmpty;
    if (auto* p = std::get_if<std::string>(&value_)) return *p;
    return kEmpty;
}

std::string Json::as_string_or(const std::string& fallback) const {
    if (auto* p = std::get_if<std::string>(&value_)) return *p;
    return fallback;
}

const Json::Array& Json::as_array() const {
    static const Array kEmpty;
    if (auto* p = std::get_if<Array>(&value_)) return *p;
    return kEmpty;
}

Json::Array& Json::as_array_mut() {
    if (!is_array()) value_ = Array{};
    return std::get<Array>(value_);
}

const Json::Object& Json::as_object() const {
    static const Object kEmpty;
    if (auto* p = std::get_if<Object>(&value_)) return *p;
    return kEmpty;
}

Json::Object& Json::as_object_mut() {
    if (!is_object()) value_ = Object{};
    return std::get<Object>(value_);
}

const Json* Json::find(const std::string& key) const {
    auto* obj = std::get_if<Object>(&value_);
    if (!obj) return nullptr;
    for (const auto& kv : *obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

Json* Json::find_mut(const std::string& key) {
    auto* obj = std::get_if<Object>(&value_);
    if (!obj) return nullptr;
    for (auto& kv : *obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

bool Json::contains(const std::string& key) const {
    return find(key) != nullptr;
}

Json& Json::operator[](const std::string& key) {
    if (!is_object()) value_ = Object{};
    auto& obj = std::get<Object>(value_);
    for (auto& kv : obj) {
        if (kv.first == key) return kv.second;
    }
    obj.emplace_back(key, Json{});
    return obj.back().second;
}

void Json::push_back(Json item) {
    as_array_mut().push_back(std::move(item));
}

std::string Json::get_string(const std::string& key, const std::string& fallback) const {
    const Json* v = find(key);
    return (v && v->is_string()) ? v->as_string() : fallback;
}

int64_t Json::get_int(const std::string& key, int64_t fallback) const {
    const Json* v = find(key);
    return (v && v->is_number()) ? v->as_int(fallback) : fallback;
}

double Json::get_double(const std::string& key, double fallback) const {
    const Json* v = find(key);
    return (v && v->is_number()) ? v->as_double(fallback) : fallback;
}

bool Json::get_bool(const std::string& key, bool fallback) const {
    const Json* v = find(key);
    return (v && v->is_bool()) ? v->as_bool(fallback) : fallback;
}

namespace {

void append_escaped_json_string(std::ostringstream& oss, const std::string& s) {
    oss << '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': oss << "\\\""; break;
        case '\\': oss << "\\\\"; break;
        case '\b': oss << "\\b"; break;
        case '\f': oss << "\\f"; break;
        case '\n': oss << "\\n"; break;
        case '\r': oss << "\\r"; break;
        case '\t': oss << "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8]{};
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                oss << buf;
            } else {
                oss << static_cast<char>(c);
            }
            break;
        }
    }
    oss << '"';
}

void dump_impl(std::ostringstream& oss, const Json& j) {
    switch (j.type()) {
    case Json::Type::Null:
        oss << "null";
        break;
    case Json::Type::Bool:
        oss << (j.as_bool() ? "true" : "false");
        break;
    case Json::Type::Number: {
        double d = j.as_double();
        if (!std::isfinite(d)) {
            oss << "null";
        } else if (std::abs(d - std::round(d)) < 1e-9 && std::abs(d) < 9e15) {
            oss << static_cast<int64_t>(std::llround(d));
        } else {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "%.10g", d);
            oss << buf;
        }
        break;
    }
    case Json::Type::String:
        append_escaped_json_string(oss, j.as_string());
        break;
    case Json::Type::Array: {
        oss << '[';
        const auto& arr = j.as_array();
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) oss << ',';
            dump_impl(oss, arr[i]);
        }
        oss << ']';
        break;
    }
    case Json::Type::Object: {
        oss << '{';
        const auto& obj = j.as_object();
        for (size_t i = 0; i < obj.size(); ++i) {
            if (i > 0) oss << ',';
            append_escaped_json_string(oss, obj[i].first);
            oss << ':';
            dump_impl(oss, obj[i].second);
        }
        oss << '}';
        break;
    }
    }
}

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : src_(src) {}

    std::optional<Json> parse(std::string* err) {
        skip_ws();
        auto val = parse_value(err);
        if (!val) return std::nullopt;
        skip_ws();
        if (pos_ != src_.size()) {
            set_err(err, "Unexpected trailing characters");
            return std::nullopt;
        }
        return val;
    }

private:
    void skip_ws() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }

    void set_err(std::string* err, const std::string& msg) const {
        if (err) *err = msg + " at offset " + std::to_string(pos_);
    }

    std::optional<Json> parse_value(std::string* err) {
        skip_ws();
        if (pos_ >= src_.size()) {
            set_err(err, "Unexpected end of JSON");
            return std::nullopt;
        }
        char c = src_[pos_];
        if (c == 'n') return parse_literal("null", Json(nullptr), err);
        if (c == 't') return parse_literal("true", Json(true), err);
        if (c == 'f') return parse_literal("false", Json(false), err);
        if (c == '"') {
            auto s = parse_string(err);
            return s ? std::optional<Json>(Json(std::move(*s))) : std::nullopt;
        }
        if (c == '[') return parse_array(err);
        if (c == '{') return parse_object(err);
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parse_number(err);
        set_err(err, std::string("Unexpected character '") + c + "'");
        return std::nullopt;
    }

    std::optional<Json> parse_literal(const char* lit, Json val, std::string* err) {
        size_t n = std::char_traits<char>::length(lit);
        if (src_.compare(pos_, n, lit) != 0) {
            set_err(err, std::string("Expected ") + lit);
            return std::nullopt;
        }
        pos_ += n;
        return val;
    }

    std::optional<Json> parse_number(std::string* err) {
        const char* start = src_.c_str() + pos_;
        char* end = nullptr;
        double d = std::strtod(start, &end);
        if (end == start) {
            set_err(err, "Invalid number");
            return std::nullopt;
        }
        pos_ += static_cast<size_t>(end - start);
        return Json(d);
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    std::optional<std::string> parse_string(std::string* err) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            set_err(err, "Expected '\"'");
            return std::nullopt;
        }
        ++pos_;
        std::string out;
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    set_err(err, "Unterminated escape sequence");
                    return std::nullopt;
                }
                char e = src_[pos_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) {
                        set_err(err, "Invalid \\uXXXX escape");
                        return std::nullopt;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu &&
                        pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t lo = 0;
                        if (!parse_hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) {
                            set_err(err, "Invalid UTF-16 surrogate pair");
                            return std::nullopt;
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    set_err(err, "Invalid escape character");
                    return std::nullopt;
                }
            } else {
                out.push_back(c);
            }
        }
        set_err(err, "Unterminated string");
        return std::nullopt;
    }

    std::optional<Json> parse_array(std::string* err) {
        ++pos_; // skip '['
        Json::Array arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return Json(std::move(arr));
        }
        while (pos_ < src_.size()) {
            auto item = parse_value(err);
            if (!item) return std::nullopt;
            arr.push_back(std::move(*item));
            skip_ws();
            if (pos_ >= src_.size()) break;
            if (src_[pos_] == ']') {
                ++pos_;
                return Json(std::move(arr));
            }
            if (src_[pos_] != ',') {
                set_err(err, "Expected ',' or ']' in array");
                return std::nullopt;
            }
            ++pos_;
        }
        set_err(err, "Unterminated array");
        return std::nullopt;
    }

    std::optional<Json> parse_object(std::string* err) {
        ++pos_; // skip '{'
        Json::Object obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return Json(std::move(obj));
        }
        while (pos_ < src_.size()) {
            skip_ws();
            auto key = parse_string(err);
            if (!key) return std::nullopt;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                set_err(err, "Expected ':' in object");
                return std::nullopt;
            }
            ++pos_;
            auto val = parse_value(err);
            if (!val) return std::nullopt;
            // Overwrite if duplicate key
            bool replaced = false;
            for (auto& kv : obj) {
                if (kv.first == *key) {
                    kv.second = std::move(*val);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) obj.emplace_back(std::move(*key), std::move(*val));
            skip_ws();
            if (pos_ >= src_.size()) break;
            if (src_[pos_] == '}') {
                ++pos_;
                return Json(std::move(obj));
            }
            if (src_[pos_] != ',') {
                set_err(err, "Expected ',' or '}' in object");
                return std::nullopt;
            }
            ++pos_;
        }
        set_err(err, "Unterminated object");
        return std::nullopt;
    }

    const std::string& src_;
    size_t pos_ = 0;
};

} // namespace

std::string Json::dump() const {
    std::ostringstream oss;
    dump_impl(oss, *this);
    return oss.str();
}

std::optional<Json> Json::parse(const std::string& text, std::string* error) {
    JsonParser p(text);
    return p.parse(error);
}

} // namespace oaiof
