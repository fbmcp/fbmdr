// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "json/dom.h"

#include "core/numbers.h"

#include <cstring>

namespace fbmdr {

const Value *Value::get(const std::string &key) const {
    if (kind_ != Object) return nullptr;
    for (const auto &m : obj_)
        if (m.first == key) return &m.second;
    return nullptr;
}

const Value *Value::find_path(const char *dotted) const {
    const Value *cur = this;
    const char  *p   = dotted;
    while (cur && *p) {
        const char *dot = std::strchr(p, '.');
        std::string key = dot ? std::string(p, (size_t)(dot - p)) : std::string(p);
        // Exact key first (allows keys that contain dots).
        if (const Value *exact = cur->get(dot ? std::string(p) : key); exact && dot) return exact;
        cur = cur->get(key);
        if (!dot) break;
        p = dot + 1;
    }
    return cur;
}

void Value::set(const std::string &key, Value v) {
    if (kind_ != Object) *this = make_object();
    for (auto &m : obj_)
        if (m.first == key) {
            m.second = std::move(v);
            return;
        }
    obj_.emplace_back(key, std::move(v));
}

std::string Value::get_string(const std::string &key, const std::string &def) const {
    const Value *v = get(key);
    return v && v->is_string() ? v->s_ : def;
}
int64_t Value::get_int(const std::string &key, int64_t def) const {
    const Value *v = get(key);
    return v && v->is_number() ? v->as_int() : def;
}
double Value::get_double(const std::string &key, double def) const {
    const Value *v = get(key);
    return v && v->is_number() ? v->d_ : def;
}
bool Value::get_bool(const std::string &key, bool def) const {
    const Value *v = get(key);
    return v && v->is_bool() ? v->b_ : def;
}

void json_quote(std::string &out, const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    out.push_back('"');
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(hex[c >> 4]);
                out.push_back(hex[c & 15]);
            } else {
                out.push_back((char)c);
            }
        }
    }
    out.push_back('"');
}

std::string Value::dump() const {
    std::string s;
    dump_to(s);
    return s;
}

void Value::dump_to(std::string &out) const {
    switch (kind_) {
    case Null: out += "null"; break;
    case Bool: out += b_ ? "true" : "false"; break;
    case Number: {
        char buf[40];
        size_t n = is_int_ ? write_int64(buf, i_) : write_double(buf, d_);
        out.append(buf, n);
        break;
    }
    case String: json_quote(out, s_.data(), s_.size()); break;
    case Array:
        out.push_back('[');
        for (size_t i = 0; i < arr_.size(); ++i) {
            if (i) out.push_back(',');
            arr_[i].dump_to(out);
        }
        out.push_back(']');
        break;
    case Object:
        out.push_back('{');
        for (size_t i = 0; i < obj_.size(); ++i) {
            if (i) out.push_back(',');
            json_quote(out, obj_[i].first.data(), obj_[i].first.size());
            out.push_back(':');
            obj_[i].second.dump_to(out);
        }
        out.push_back('}');
        break;
    }
}

// ------------------------------------------------------------------ parser

namespace {

class Parser {
public:
    Parser(const char *d, size_t n, const char *what) : p_(d), b_(d), e_(d + n), what_(what) {}

    Value parse_document() {
        Value v = parse_value(0);
        ws();
        if (p_ != e_) error("unexpected trailing characters");
        return v;
    }

private:
    [[noreturn]] void error(const char *msg) {
        size_t line = 1, col = 1;
        for (const char *q = b_; q < p_ && q < e_; ++q) {
            if (*q == '\n') ++line, col = 1;
            else ++col;
        }
        fail(FBMDR_ERR_CONFIG, std::string(what_) + ": JSON error at line " + std::to_string(line) + ", column " +
                                   std::to_string(col) + ": " + msg);
    }
    void ws() {
        for (;;) {
            while (p_ < e_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) ++p_;
            // Allow // and /* */ comments in config files.
            if (p_ + 1 < e_ && p_[0] == '/' && p_[1] == '/') {
                while (p_ < e_ && *p_ != '\n') ++p_;
                continue;
            }
            if (p_ + 1 < e_ && p_[0] == '/' && p_[1] == '*') {
                p_ += 2;
                while (p_ + 1 < e_ && !(p_[0] == '*' && p_[1] == '/')) ++p_;
                if (p_ + 1 >= e_) error("unterminated comment");
                p_ += 2;
                continue;
            }
            break;
        }
    }
    bool lit(const char *s) {
        size_t n = std::strlen(s);
        if ((size_t)(e_ - p_) >= n && std::memcmp(p_, s, n) == 0) {
            p_ += n;
            return true;
        }
        return false;
    }

    Value parse_value(int depth) {
        if (depth > 256) error("nesting too deep");
        ws();
        if (p_ >= e_) error("unexpected end of input");
        char c = *p_;
        if (c == '{') return parse_object(depth);
        if (c == '[') return parse_array(depth);
        if (c == '"') return Value::make_string(parse_string());
        if (lit("true")) return Value::make_bool(true);
        if (lit("false")) return Value::make_bool(false);
        if (lit("null")) return Value();
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        error("unexpected character");
    }

    Value parse_number() {
        size_t n = scan_number(p_, e_);
        double d;
        if (!parse_double(p_, n, &d)) error("invalid number");
        int64_t i      = 0;
        bool    is_int = std::memchr(p_, '.', n) == nullptr && std::memchr(p_, 'e', n) == nullptr &&
                      std::memchr(p_, 'E', n) == nullptr && parse_int64(p_, n, &i);
        p_ += n;
        return Value::make_number(d, is_int, i);
    }

    static void put_utf8(std::string &s, uint32_t cp) {
        if (cp < 0x80) s.push_back((char)cp);
        else if (cp < 0x800) s.push_back((char)(0xC0 | (cp >> 6))), s.push_back((char)(0x80 | (cp & 0x3F)));
        else if (cp < 0x10000)
            s.push_back((char)(0xE0 | (cp >> 12))), s.push_back((char)(0x80 | ((cp >> 6) & 0x3F))),
                s.push_back((char)(0x80 | (cp & 0x3F)));
        else
            s.push_back((char)(0xF0 | (cp >> 18))), s.push_back((char)(0x80 | ((cp >> 12) & 0x3F))),
                s.push_back((char)(0x80 | ((cp >> 6) & 0x3F))), s.push_back((char)(0x80 | (cp & 0x3F)));
    }
    uint32_t hex4() {
        if (e_ - p_ < 4) error("bad \\u escape");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p_++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else error("bad \\u escape");
        }
        return v;
    }

    std::string parse_string() {
        ++p_; // opening quote
        std::string s;
        for (;;) {
            if (p_ >= e_) error("unterminated string");
            char c = *p_++;
            if (c == '"') break;
            if (c != '\\') {
                s.push_back(c);
                continue;
            }
            if (p_ >= e_) error("unterminated string");
            char x = *p_++;
            switch (x) {
            case '"': s.push_back('"'); break;
            case '\\': s.push_back('\\'); break;
            case '/': s.push_back('/'); break;
            case 'b': s.push_back('\b'); break;
            case 'f': s.push_back('\f'); break;
            case 'n': s.push_back('\n'); break;
            case 'r': s.push_back('\r'); break;
            case 't': s.push_back('\t'); break;
            case 'u': {
                uint32_t cp = hex4();
                if (cp >= 0xD800 && cp <= 0xDBFF && e_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                    p_ += 2;
                    uint32_t lo = hex4();
                    cp          = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                put_utf8(s, cp);
                break;
            }
            default: error("bad escape");
            }
        }
        return s;
    }

    Value parse_array(int depth) {
        ++p_;
        Value v = Value::make_array();
        ws();
        if (p_ < e_ && *p_ == ']') {
            ++p_;
            return v;
        }
        for (;;) {
            v.items().push_back(parse_value(depth + 1));
            ws();
            if (p_ < e_ && *p_ == ',') {
                ++p_;
                ws();
                if (p_ < e_ && *p_ == ']') { // trailing comma tolerated in configs
                    ++p_;
                    return v;
                }
                continue;
            }
            if (p_ < e_ && *p_ == ']') {
                ++p_;
                return v;
            }
            error("expected ',' or ']'");
        }
    }

    Value parse_object(int depth) {
        ++p_;
        Value v = Value::make_object();
        ws();
        if (p_ < e_ && *p_ == '}') {
            ++p_;
            return v;
        }
        for (;;) {
            ws();
            if (p_ >= e_ || *p_ != '"') error("expected object key");
            std::string key = parse_string();
            ws();
            if (p_ >= e_ || *p_ != ':') error("expected ':'");
            ++p_;
            v.members().emplace_back(std::move(key), parse_value(depth + 1));
            ws();
            if (p_ < e_ && *p_ == ',') {
                ++p_;
                ws();
                if (p_ < e_ && *p_ == '}') {
                    ++p_;
                    return v;
                }
                continue;
            }
            if (p_ < e_ && *p_ == '}') {
                ++p_;
                return v;
            }
            error("expected ',' or '}'");
        }
    }

    const char *p_;
    const char *b_;
    const char *e_;
    const char *what_;
};

} // namespace

Value parse_json(const char *data, size_t len, const char *what) {
    Parser p(data, len, what);
    return p.parse_document();
}

} // namespace fbmdr
