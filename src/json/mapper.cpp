// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "json/mapper.h"

#include "core/numbers.h"
#include "core/simd.h"
#include "json/splitter.h"

#include <cmath>
#include <cstring>

namespace fbmdr {

namespace {

inline int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool hex4(const char *s, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        int h = hexval(s[i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

inline size_t put_utf8(char *d, uint32_t cp) {
    if (cp < 0x80) return d[0] = (char)cp, 1;
    if (cp < 0x800) return d[0] = (char)(0xC0 | (cp >> 6)), d[1] = (char)(0x80 | (cp & 0x3F)), 2;
    if (cp < 0x10000)
        return d[0] = (char)(0xE0 | (cp >> 12)), d[1] = (char)(0x80 | ((cp >> 6) & 0x3F)),
               d[2] = (char)(0x80 | (cp & 0x3F)), 3;
    return d[0] = (char)(0xF0 | (cp >> 18)), d[1] = (char)(0x80 | ((cp >> 12) & 0x3F)),
           d[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), d[3] = (char)(0x80 | (cp & 0x3F)), 4;
}

// Scan a string starting after the opening quote. Returns pointer to the
// closing quote, or nullptr if unterminated. *escaped tells if a backslash
// was seen.
FBMDR_INLINE const char *scan_string(const char *p, const char *end, bool *escaped) {
    for (;;) {
        p = simd::find_quote_or_escape(p, end);
        if (p >= end) return nullptr;
        if (*p == '"') return p;
        *escaped = true;
        p += 2;
        if (p > end) return nullptr;
    }
}

} // namespace

size_t json_unescape(const char *s, size_t n, char *dst) {
    const char *end = s + n;
    char       *d   = dst;
    while (s < end) {
        const char *bs = (const char *)std::memchr(s, '\\', (size_t)(end - s));
        if (!bs) {
            std::memcpy(d, s, (size_t)(end - s));
            d += end - s;
            break;
        }
        std::memcpy(d, s, (size_t)(bs - s));
        d += bs - s;
        s = bs + 1;
        if (s >= end) return SIZE_MAX;
        switch (*s++) {
        case '"': *d++ = '"'; break;
        case '\\': *d++ = '\\'; break;
        case '/': *d++ = '/'; break;
        case 'b': *d++ = '\b'; break;
        case 'f': *d++ = '\f'; break;
        case 'n': *d++ = '\n'; break;
        case 'r': *d++ = '\r'; break;
        case 't': *d++ = '\t'; break;
        case 'u': {
            uint32_t cp;
            if (end - s < 4 || !hex4(s, &cp)) return SIZE_MAX;
            s += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                uint32_t lo;
                if (end - s >= 6 && s[0] == '\\' && s[1] == 'u' && hex4(s + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    s += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else {
                    cp = 0xFFFD; // lone surrogate
                }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            // \uXXXX is 6 input bytes and at most 3 output bytes; a surrogate
            // pair is 12 input bytes and 4 output bytes, so output never grows.
            d += put_utf8(d, cp);
            break;
        }
        default: return SIZE_MAX;
        }
    }
    return (size_t)(d - dst);
}

RecordMapper::RecordMapper(const Schema &schema, RowErrorPolicy policy) : schema_(schema), policy_(policy) {
    nodes_.emplace_back(); // root
    for (size_t fi = 0; fi < schema.fields.size(); ++fi) {
        int node = 0;
        for (const PathStep &st : schema.fields[fi].path) {
            int next = -1;
            if (st.kind == PathStep::Key) {
                for (auto &k : nodes_[node].keys)
                    if (k.first == st.key) next = k.second;
                if (next < 0) {
                    next = (int)nodes_.size();
                    nodes_[node].keys.emplace_back(st.key, next);
                    nodes_.emplace_back();
                }
            } else {
                for (auto &k : nodes_[node].indexes)
                    if (k.first == st.index) next = k.second;
                if (next < 0) {
                    next = (int)nodes_.size();
                    nodes_[node].indexes.emplace_back(st.index, next);
                    nodes_.emplace_back();
                }
            }
            node = next;
        }
        nodes_[node].fields.push_back((int)fi);
        fbmdr_type t = schema.fields[fi].type;
        if (t == FBMDR_TYPE_JSON || t == FBMDR_TYPE_STRING) nodes_[node].wants_raw = true;
    }
    seen_.resize(schema.fields.size());
}

int RecordMapper::child_key(int node, const char *k, size_t n) const {
    for (const auto &c : nodes_[node].keys)
        if (c.first.size() == n && std::memcmp(c.first.data(), k, n) == 0) return c.second;
    return -1;
}

int RecordMapper::child_index(int node, uint64_t i) const {
    for (const auto &c : nodes_[node].indexes)
        if (c.first == i) return c.second;
    return -1;
}

void RecordMapper::type_error(int field, const char *what) {
    const FieldSpec &f = schema_.fields[field];
    if (policy_ == RowErrorPolicy::Null) {
        seen_[field] = 2; // explicit null, no default
        return;
    }
    if (!row_error_) {
        row_error_ = true;
        if (err_) *err_ = "field '" + f.name + "' (" + type_name(f.type) + "): " + what;
    }
}

fbmdr_str RecordMapper::decode_string(const char *s, size_t n, bool escaped) {
    if (!escaped) return fbmdr_str{s, n};
    char  *dst = (char *)b_->arena.alloc(n ? n : 1, 1);
    size_t len = json_unescape(s, n, dst);
    if (len == SIZE_MAX) {
        parse_err_ = true;
        return fbmdr_str{s, n};
    }
    return fbmdr_str{dst, len};
}

namespace {
int64_t epoch_to_us(double v, TsFormat f) {
    switch (f) {
    case TsFormat::EpochS: return (int64_t)std::llround(v * 1e6);
    case TsFormat::EpochMs: return (int64_t)std::llround(v * 1e3);
    case TsFormat::EpochUs: return (int64_t)std::llround(v);
    case TsFormat::EpochNs: return (int64_t)std::llround(v / 1e3);
    default: {
        // Guess the unit from the magnitude.
        double a = std::fabs(v);
        if (a < 1e11) return (int64_t)std::llround(v * 1e6);  // seconds
        if (a < 1e14) return (int64_t)std::llround(v * 1e3);  // milliseconds
        if (a < 1e17) return (int64_t)std::llround(v);        // microseconds
        return (int64_t)std::llround(v / 1e3);                 // nanoseconds
    }
    }
}
} // namespace

// kind: 's' string body, 'n' number, 't' true, 'f' false
void RecordMapper::assign_scalar(int field, char kind, const char *s, size_t n, bool escaped) {
    const FieldSpec &f   = schema_.fields[field];
    const uint64_t   row = row_;
    switch (f.type) {
    case FBMDR_TYPE_STRING:
        if (kind == 's') b_->col<fbmdr_str>(field)[row] = decode_string(s, n, escaped);
        else b_->col<fbmdr_str>(field)[row] = fbmdr_str{s, n}; // number / literal text as-is
        break;
    case FBMDR_TYPE_JSON:
        // Strings keep their quotes in raw JSON.
        if (kind == 's') b_->col<fbmdr_str>(field)[row] = fbmdr_str{s - 1, n + 2};
        else b_->col<fbmdr_str>(field)[row] = fbmdr_str{s, n};
        break;
    case FBMDR_TYPE_INT64:
    case FBMDR_TYPE_INT32: {
        int64_t v;
        if (kind == 't' || kind == 'f') v = kind == 't';
        else if (kind == 's' && escaped) return type_error(field, "not an integer");
        else if (!parse_int64(s, n, &v)) return type_error(field, "not an integer");
        if (f.type == FBMDR_TYPE_INT32) {
            if (v < INT32_MIN || v > INT32_MAX) return type_error(field, "out of int32 range");
            b_->col<int32_t>(field)[row] = (int32_t)v;
        } else {
            b_->col<int64_t>(field)[row] = v;
        }
        break;
    }
    case FBMDR_TYPE_FLOAT64:
    case FBMDR_TYPE_FLOAT32: {
        double v;
        if (kind == 't' || kind == 'f') v = kind == 't';
        else if (kind == 's' && escaped) return type_error(field, "not a number");
        else if (!parse_double(s, n, &v)) return type_error(field, "not a number");
        if (f.type == FBMDR_TYPE_FLOAT32) b_->col<float>(field)[row] = (float)v;
        else b_->col<double>(field)[row] = v;
        break;
    }
    case FBMDR_TYPE_BOOL: {
        bool v;
        if (kind == 't' || kind == 'f') v = kind == 't';
        else if (kind == 'n') {
            double d;
            if (!parse_double(s, n, &d)) return type_error(field, "not a boolean");
            v = d != 0;
        } else if (escaped || !parse_bool_text(s, n, &v)) return type_error(field, "not a boolean");
        b_->col<uint8_t>(field)[row] = v ? 1 : 0;
        break;
    }
    case FBMDR_TYPE_TIMESTAMP: {
        int64_t us;
        if (kind == 's') {
            if (escaped) return type_error(field, "not a timestamp");
            if (f.ts_format == TsFormat::Auto || f.ts_format == TsFormat::Iso8601) {
                if (!parse_iso8601(s, n, &us)) {
                    double d;
                    if (f.ts_format == TsFormat::Auto && parse_double(s, n, &d)) us = epoch_to_us(d, f.ts_format);
                    else return type_error(field, "not an ISO 8601 timestamp");
                }
            } else {
                double d;
                if (!parse_double(s, n, &d)) return type_error(field, "not an epoch timestamp");
                us = epoch_to_us(d, f.ts_format);
            }
        } else if (kind == 'n') {
            double d;
            int64_t iv;
            if (f.ts_format == TsFormat::EpochUs && parse_int64(s, n, &iv)) us = iv; // exact for big values
            else if (!parse_double(s, n, &d)) return type_error(field, "not a timestamp");
            else us = epoch_to_us(d, f.ts_format);
        } else {
            return type_error(field, "not a timestamp");
        }
        b_->col<int64_t>(field)[row] = us;
        break;
    }
    }
    seen_[field] = 1;
}

void RecordMapper::assign_raw(int field, const char *s, size_t n) {
    const FieldSpec &f = schema_.fields[field];
    if (f.type == FBMDR_TYPE_JSON || f.type == FBMDR_TYPE_STRING) {
        b_->col<fbmdr_str>(field)[row_] = fbmdr_str{s, n};
        seen_[field]                    = 1;
    } else {
        type_error(field, "got an object or array");
    }
}

const char *RecordMapper::parse_value(const char *p, const char *end, int node, int depth) {
    if (p >= end) return nullptr;
    const Node &nd = nodes_[node];
    char        c  = *p;
    if (c == '"') {
        bool        esc = false;
        const char *q   = scan_string(p + 1, end, &esc);
        if (!q) return nullptr;
        for (int f : nd.fields) assign_scalar(f, 's', p + 1, (size_t)(q - p - 1), esc);
        return q + 1;
    }
    if (c == '{' || c == '[') {
        const bool descend = c == '{' ? !nd.keys.empty() : !nd.indexes.empty();
        if (!descend || depth > 512) {
            ScanStatus  st;
            const char *q = skip_value(p, end, &st);
            if (st != ScanStatus::Ok) return nullptr;
            for (int f : nd.fields) assign_raw(f, p, (size_t)(q - p));
            return q;
        }
        const char *start = p;
        ++p;
        if (c == '{') {
            p = simd::skip_ws(p, end);
            if (p < end && *p == '}') {
                ++p;
            } else {
                for (;;) {
                    p = simd::skip_ws(p, end);
                    if (p >= end || *p != '"') return nullptr;
                    bool        esc = false;
                    const char *kq  = scan_string(p + 1, end, &esc);
                    if (!kq) return nullptr;
                    int child;
                    if (!esc) {
                        child = child_key(node, p + 1, (size_t)(kq - p - 1));
                    } else {
                        char   tmp[256];
                        size_t kn = (size_t)(kq - p - 1);
                        size_t dl = kn <= sizeof(tmp) ? json_unescape(p + 1, kn, tmp) : SIZE_MAX;
                        child     = dl == SIZE_MAX ? -1 : child_key(node, tmp, dl);
                    }
                    p = simd::skip_ws(kq + 1, end);
                    if (p >= end || *p != ':') return nullptr;
                    p = simd::skip_ws(p + 1, end);
                    if (child >= 0) {
                        p = parse_value(p, end, child, depth + 1);
                    } else {
                        ScanStatus st;
                        p = skip_value(p, end, &st);
                        if (st != ScanStatus::Ok) return nullptr;
                    }
                    if (!p) return nullptr;
                    p = simd::skip_ws(p, end);
                    if (p >= end) return nullptr;
                    if (*p == ',') {
                        ++p;
                        continue;
                    }
                    if (*p == '}') {
                        ++p;
                        break;
                    }
                    return nullptr;
                }
            }
        } else {
            p = simd::skip_ws(p, end);
            if (p < end && *p == ']') {
                ++p;
            } else {
                for (uint64_t i = 0;; ++i) {
                    p         = simd::skip_ws(p, end);
                    int child = child_index(node, i);
                    if (child >= 0) {
                        p = parse_value(p, end, child, depth + 1);
                    } else {
                        ScanStatus st;
                        p = skip_value(p, end, &st);
                        if (st != ScanStatus::Ok) return nullptr;
                    }
                    if (!p) return nullptr;
                    p = simd::skip_ws(p, end);
                    if (p >= end) return nullptr;
                    if (*p == ',') {
                        ++p;
                        continue;
                    }
                    if (*p == ']') {
                        ++p;
                        break;
                    }
                    return nullptr;
                }
            }
        }
        for (int f : nd.fields) assign_raw(f, start, (size_t)(p - start));
        return p;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t n = scan_number(p, end);
        for (int f : nd.fields) assign_scalar(f, 'n', p, n, false);
        return p + n;
    }
    if (c == 't') {
        if (end - p < 4 || std::memcmp(p, "true", 4) != 0) return nullptr;
        for (int f : nd.fields) assign_scalar(f, 't', p, 4, false);
        return p + 4;
    }
    if (c == 'f') {
        if (end - p < 5 || std::memcmp(p, "false", 5) != 0) return nullptr;
        for (int f : nd.fields) assign_scalar(f, 'f', p, 5, false);
        return p + 5;
    }
    if (c == 'n') {
        if (end - p < 4 || std::memcmp(p, "null", 4) != 0) return nullptr;
        // JSON null: the field stays "not seen" so its default applies.
        return p + 4;
    }
    return nullptr;
}

RecordMapper::Result RecordMapper::map(const char *p, const char *end, Batch &b, std::string *err) {
    b_         = &b;
    row_       = b.rows;
    err_       = err;
    row_error_ = false;
    parse_err_ = false;
    std::memset(seen_.data(), 0, seen_.size());

    p             = simd::skip_ws(p, end);
    const char *q = parse_value(p, end, 0, 0);
    if (!q || parse_err_) {
        if (err) *err = "malformed JSON record";
        return ParseError;
    }
    q = simd::skip_ws(q, end);
    if (q != end) {
        if (err) *err = "unexpected data after JSON record";
        return ParseError;
    }
    if (row_error_) return RowError;

    // Commit: defaults, required checks and validity bits.
    const size_t nf = schema_.fields.size();
    for (size_t i = 0; i < nf; ++i) {
        if (seen_[i] == 1) {
            b.set_valid(i, row_, true);
            continue;
        }
        const FieldSpec &f = schema_.fields[i];
        if (seen_[i] == 0 && f.def.set) {
            switch (f.type) {
            case FBMDR_TYPE_BOOL: b.col<uint8_t>(i)[row_] = (uint8_t)f.def.i; break;
            case FBMDR_TYPE_INT32: b.col<int32_t>(i)[row_] = (int32_t)f.def.i; break;
            case FBMDR_TYPE_INT64:
            case FBMDR_TYPE_TIMESTAMP: b.col<int64_t>(i)[row_] = f.def.i; break;
            case FBMDR_TYPE_FLOAT32: b.col<float>(i)[row_] = (float)f.def.d; break;
            case FBMDR_TYPE_FLOAT64: b.col<double>(i)[row_] = f.def.d; break;
            case FBMDR_TYPE_STRING:
            case FBMDR_TYPE_JSON: b.col<fbmdr_str>(i)[row_] = fbmdr_str{f.def.s.data(), f.def.s.size()}; break;
            }
            b.set_valid(i, row_, true);
            continue;
        }
        if (seen_[i] == 0 && f.required && policy_ != RowErrorPolicy::Null) {
            if (err) *err = "missing required field '" + f.name + "'";
            return RowError;
        }
        // Null: zero the slot so consumers that ignore validity see 0/empty.
        std::memset(b.values[i] + type_size(f.type) * row_, 0, type_size(f.type));
        b.set_valid(i, row_, false);
    }
    ++b.rows;
    return Ok;
}

} // namespace fbmdr
