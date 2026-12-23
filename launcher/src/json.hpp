#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ll {

struct Json {
    using Object = std::vector<std::pair<std::string, Json>>; // insertion-ordered
    using Array = std::vector<Json>;
    using Storage = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;

    Storage data{nullptr};

    Json() = default;
    Json(std::nullptr_t) : data(nullptr) {}
    Json(bool b) : data(b) {}
    Json(int i) : data(static_cast<double>(i)) {}
    Json(int64_t i) : data(static_cast<double>(i)) {}
    Json(uint64_t u) : data(static_cast<double>(u)) {}
    Json(double d) : data(d) {}
    Json(std::string s) : data(std::move(s)) {}
    Json(const char* s) : data(std::string(s ? s : "")) {}
    Json(Array a) : data(std::move(a)) {}
    Json(Object o) : data(std::move(o)) {}

    static Json object() { return Json(Object{}); }
    static Json array() { return Json(Array{}); }

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool is_bool() const { return std::holds_alternative<bool>(data); }
    bool is_number() const { return std::holds_alternative<double>(data); }
    bool is_string() const { return std::holds_alternative<std::string>(data); }
    bool is_array() const { return std::holds_alternative<Array>(data); }
    bool is_object() const { return std::holds_alternative<Object>(data); }

    const Json* find(std::string_view key) const {
        if (!is_object()) return nullptr;
        for (const auto& [k, v] : std::get<Object>(data)) {
            if (k == key) return &v;
        }
        return nullptr;
    }

    Json& set(std::string key, Json val) {
        if (!is_object()) data = Object{};
        auto& obj = std::get<Object>(data);
        for (auto& [k, v] : obj) {
            if (k == key) {
                v = std::move(val);
                return v;
            }
        }
        obj.emplace_back(std::move(key), std::move(val));
        return obj.back().second;
    }

    void push_back(Json val) {
        if (!is_array()) data = Array{};
        std::get<Array>(data).push_back(std::move(val));
    }

    std::string get_string(std::string_view key, std::string def = {}) const {
        const Json* p = find(key);
        return (p && p->is_string()) ? std::get<std::string>(p->data) : std::move(def);
    }

    bool get_bool(std::string_view key, bool def = false) const {
        const Json* p = find(key);
        return (p && p->is_bool()) ? std::get<bool>(p->data) : def;
    }

    int get_int(std::string_view key, int def = 0) const {
        const Json* p = find(key);
        return (p && p->is_number()) ? static_cast<int>(std::llround(std::get<double>(p->data))) : def;
    }

    int64_t get_i64(std::string_view key, int64_t def = 0) const {
        const Json* p = find(key);
        return (p && p->is_number()) ? static_cast<int64_t>(std::llround(std::get<double>(p->data))) : def;
    }

    double get_double(std::string_view key, double def = 0.0) const {
        const Json* p = find(key);
        return (p && p->is_number()) ? std::get<double>(p->data) : def;
    }

    static void append_escaped(std::string& out, std::string_view s) {
        out.push_back('"');
        for (unsigned char c : s) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
                    sprintf_s(buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
        }
        out.push_back('"');
    }

    void dump_to(std::string& out, int indent, int depth) const {
        if (is_null()) {
            out += "null";
        } else if (is_bool()) {
            out += std::get<bool>(data) ? "true" : "false";
        } else if (is_number()) {
            const double d = std::get<double>(data);
            if (!std::isfinite(d)) {
                out += "null";
            } else if (std::fabs(d) < 9.0e15 && std::floor(d) == d) {
                char buf[32]{};
                sprintf_s(buf, "%lld", static_cast<long long>(d));
                out += buf;
            } else {
                char buf[64]{};
                sprintf_s(buf, "%.10g", d);
                out += buf;
            }
        } else if (is_string()) {
            append_escaped(out, std::get<std::string>(data));
        } else if (is_array()) {
            const auto& arr = std::get<Array>(data);
            if (arr.empty()) {
                out += "[]";
                return;
            }
            out.push_back('[');
            for (size_t i = 0; i < arr.size(); ++i) {
                if (indent > 0) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((depth + 1) * indent), ' ');
                }
                arr[i].dump_to(out, indent, depth + 1);
                if (i + 1 < arr.size()) out.push_back(',');
            }
            if (indent > 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>(depth * indent), ' ');
            }
            out.push_back(']');
        } else if (is_object()) {
            const auto& obj = std::get<Object>(data);
            if (obj.empty()) {
                out += "{}";
                return;
            }
            out.push_back('{');
            for (size_t i = 0; i < obj.size(); ++i) {
                if (indent > 0) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((depth + 1) * indent), ' ');
                }
                append_escaped(out, obj[i].first);
                out += (indent > 0) ? ": " : ":";
                obj[i].second.dump_to(out, indent, depth + 1);
                if (i + 1 < obj.size()) out.push_back(',');
            }
            if (indent > 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>(depth * indent), ' ');
            }
            out.push_back('}');
        }
    }

    std::string dump(int indent = 2) const {
        std::string out;
        out.reserve(1024);
        dump_to(out, indent, 0);
        if (indent > 0) out.push_back('\n');
        return out;
    }

    static bool parse(std::string_view input, Json& out, std::string* err = nullptr) {
        Parser p{input, 0, err};
        p.skip_ws();
        if (!p.parse_value(out, 0)) return false;
        p.skip_ws();
        if (p.pos != p.s.size()) {
            p.fail("trailing characters after JSON value");
            return false;
        }
        return true;
    }

private:
    struct Parser {
        std::string_view s;
        size_t pos;
        std::string* err;

        bool fail(std::string msg) {
            if (err) {
                char buf[64]{};
                sprintf_s(buf, " at offset %zu", pos);
                *err = std::move(msg) + buf;
            }
            return false;
        }

        void skip_ws() {
            while (pos < s.size()) {
                const char c = s[pos];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos;
                else break;
            }
        }

        bool match(std::string_view lit) {
            if (s.substr(pos, lit.size()) == lit) {
                pos += lit.size();
                return true;
            }
            return false;
        }

        bool parse_hex4(uint32_t& code) {
            if (pos + 4 > s.size()) return fail("truncated unicode escape");
            code = 0;
            for (int i = 0; i < 4; ++i) {
                const char c = s[pos++];
                code <<= 4;
                if (c >= '0' && c <= '9') code |= static_cast<uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f') code |= static_cast<uint32_t>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') code |= static_cast<uint32_t>(c - 'A' + 10);
                else return fail("invalid hex digit in unicode escape");
            }
            return true;
        }

        static void append_utf8(std::string& dst, uint32_t cp) {
            if (cp <= 0x7F) {
                dst.push_back(static_cast<char>(cp));
            } else if (cp <= 0x7FF) {
                dst.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp <= 0xFFFF) {
                dst.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                dst.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp <= 0x10FFFF) {
                dst.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                dst.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                dst.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }

        bool parse_string(std::string& dst) {
            if (pos >= s.size() || s[pos] != '"') return fail("expected '\"'");
            ++pos;
            dst.clear();
            while (pos < s.size()) {
                const unsigned char c = static_cast<unsigned char>(s[pos++]);
                if (c == '"') return true;
                if (c < 0x20) return fail("unescaped control character in string");
                if (c == '\\') {
                    if (pos >= s.size()) return fail("truncated escape");
                    const char esc = s[pos++];
                    switch (esc) {
                    case '"': dst.push_back('"'); break;
                    case '\\': dst.push_back('\\'); break;
                    case '/': dst.push_back('/'); break;
                    case 'b': dst.push_back('\b'); break;
                    case 'f': dst.push_back('\f'); break;
                    case 'n': dst.push_back('\n'); break;
                    case 'r': dst.push_back('\r'); break;
                    case 't': dst.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos + 2 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u') {
                                return fail("missing low surrogate");
                            }
                            pos += 2;
                            uint32_t low = 0;
                            if (!parse_hex4(low)) return false;
                            if (low < 0xDC00 || low > 0xDFFF) return fail("invalid low surrogate");
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                        append_utf8(dst, cp);
                        break;
                    }
                    default:
                        return fail("invalid escape character");
                    }
                } else {
                    dst.push_back(static_cast<char>(c));
                }
            }
            return fail("unterminated string");
        }

        bool parse_number(double& val) {
            const size_t start = pos;
            if (pos < s.size() && s[pos] == '-') ++pos;
            if (pos >= s.size()) return fail("expected digit");
            if (s[pos] == '0') {
                ++pos;
            } else if (s[pos] >= '1' && s[pos] <= '9') {
                while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
            } else {
                return fail("invalid number");
            }
            if (pos < s.size() && s[pos] == '.') {
                ++pos;
                if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return fail("expected fraction digit");
                while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
            }
            if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
                ++pos;
                if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
                if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return fail("expected exponent digit");
                while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
            }
            std::string tmp(s.substr(start, pos - start));
            char* endp = nullptr;
            val = std::strtod(tmp.c_str(), &endp);
            if (endp != tmp.c_str() + tmp.size() || !std::isfinite(val)) return fail("number out of range");
            return true;
        }

        bool parse_value(Json& out, int depth) {
            if (depth > 64) return fail("nesting too deep");
            skip_ws();
            if (pos >= s.size()) return fail("unexpected end of JSON");
            const char c = s[pos];
            if (c == 'n') {
                if (!match("null")) return fail("invalid literal");
                out = nullptr;
                return true;
            }
            if (c == 't') {
                if (!match("true")) return fail("invalid literal");
                out = true;
                return true;
            }
            if (c == 'f') {
                if (!match("false")) return fail("invalid literal");
                out = false;
                return true;
            }
            if (c == '"') {
                std::string str;
                if (!parse_string(str)) return false;
                out = std::move(str);
                return true;
            }
            if (c == '[') {
                ++pos;
                Array arr;
                skip_ws();
                if (pos < s.size() && s[pos] == ']') {
                    ++pos;
                    out = std::move(arr);
                    return true;
                }
                for (;;) {
                    Json elem;
                    if (!parse_value(elem, depth + 1)) return false;
                    arr.push_back(std::move(elem));
                    skip_ws();
                    if (pos >= s.size()) return fail("unterminated array");
                    if (s[pos] == ']') {
                        ++pos;
                        out = std::move(arr);
                        return true;
                    }
                    if (s[pos] != ',') return fail("expected ',' or ']'");
                    ++pos;
                }
            }
            if (c == '{') {
                ++pos;
                Object obj;
                skip_ws();
                if (pos < s.size() && s[pos] == '}') {
                    ++pos;
                    out = std::move(obj);
                    return true;
                }
                for (;;) {
                    skip_ws();
                    std::string key;
                    if (!parse_string(key)) return false;
                    skip_ws();
                    if (pos >= s.size() || s[pos] != ':') return fail("expected ':'");
                    ++pos;
                    Json val;
                    if (!parse_value(val, depth + 1)) return false;
                    obj.emplace_back(std::move(key), std::move(val));
                    skip_ws();
                    if (pos >= s.size()) return fail("unterminated object");
                    if (s[pos] == '}') {
                        ++pos;
                        out = std::move(obj);
                        return true;
                    }
                    if (s[pos] != ',') return fail("expected ',' or '}'");
                    ++pos;
                }
            }
            if (c == '-' || (c >= '0' && c <= '9')) {
                double num = 0.0;
                if (!parse_number(num)) return false;
                out = num;
                return true;
            }
            return fail("unexpected token");
        }
    };
};

} // namespace ll
