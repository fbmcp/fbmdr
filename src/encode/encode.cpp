// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "encode/encode.h"

#include "core/numbers.h"
#include "core/simd.h"

#include <cmath>
#include <cstring>

namespace fbmdr {

namespace {
const char kHex[] = "0123456789abcdef";
}

void append_json_string(Buf &out, const char *s, size_t n) {
    const char *end = s + n;
    // Worst case every byte becomes \u00XX (6 bytes).
    char *d = out.ensure(n * 6 + 2);
    char *o = d;
    *o++    = '"';
    while (s < end) {
        const char *q = simd::find_json_escape(s, end);
        std::memcpy(o, s, (size_t)(q - s));
        o += q - s;
        if (q == end) break;
        unsigned char c = (unsigned char)*q;
        *o++            = '\\';
        switch (c) {
        case '"': *o++ = '"'; break;
        case '\\': *o++ = '\\'; break;
        case '\n': *o++ = 'n'; break;
        case '\r': *o++ = 'r'; break;
        case '\t': *o++ = 't'; break;
        case '\b': *o++ = 'b'; break;
        case '\f': *o++ = 'f'; break;
        default: *o++ = 'u', *o++ = '0', *o++ = '0', *o++ = kHex[c >> 4], *o++ = kHex[c & 15];
        }
        s = q + 1;
    }
    *o++ = '"';
    out.advance((size_t)(o - d));
}

void append_json_value(Buf &out, const fbmdr_column &c, uint64_t row) {
    if (fbmdr_column_is_null(&c, row)) {
        out.append("null", 4);
        return;
    }
    char *d = out.ensure(40);
    switch (c.type) {
    case FBMDR_TYPE_BOOL:
        if (fbmdr_column_bool(&c, row)) out.append("true", 4);
        else out.append("false", 5);
        return;
    case FBMDR_TYPE_INT32: out.advance(write_int64(d, fbmdr_column_int32(&c, row))); return;
    case FBMDR_TYPE_INT64: out.advance(write_int64(d, fbmdr_column_int64(&c, row))); return;
    case FBMDR_TYPE_FLOAT32: {
        float v = fbmdr_column_float32(&c, row);
        if (!std::isfinite(v)) out.append("null", 4);
        else out.advance(write_float(d, v));
        return;
    }
    case FBMDR_TYPE_FLOAT64: {
        double v = fbmdr_column_float64(&c, row);
        if (!std::isfinite(v)) out.append("null", 4);
        else out.advance(write_double(d, v));
        return;
    }
    case FBMDR_TYPE_TIMESTAMP:
        d[0] = '"';
        {
            size_t n = write_iso8601(d + 1, fbmdr_column_int64(&c, row));
            d[n + 1] = '"';
            out.advance(n + 2);
        }
        return;
    case FBMDR_TYPE_STRING: {
        fbmdr_str s = fbmdr_column_str(&c, row);
        append_json_string(out, s.ptr, (size_t)s.len);
        return;
    }
    case FBMDR_TYPE_JSON: {
        fbmdr_str s = fbmdr_column_str(&c, row);
        out.append(s.ptr, (size_t)s.len);
        return;
    }
    }
}

void append_text_value(Buf &out, const fbmdr_column &c, uint64_t row) {
    if (fbmdr_column_is_null(&c, row)) return;
    char *d = out.ensure(40);
    switch (c.type) {
    case FBMDR_TYPE_BOOL:
        if (fbmdr_column_bool(&c, row)) out.append("true", 4);
        else out.append("false", 5);
        return;
    case FBMDR_TYPE_INT32: out.advance(write_int64(d, fbmdr_column_int32(&c, row))); return;
    case FBMDR_TYPE_INT64: out.advance(write_int64(d, fbmdr_column_int64(&c, row))); return;
    case FBMDR_TYPE_FLOAT32: out.advance(write_float(d, fbmdr_column_float32(&c, row))); return;
    case FBMDR_TYPE_FLOAT64: out.advance(write_double(d, fbmdr_column_float64(&c, row))); return;
    case FBMDR_TYPE_TIMESTAMP: out.advance(write_iso8601(d, fbmdr_column_int64(&c, row))); return;
    case FBMDR_TYPE_STRING:
    case FBMDR_TYPE_JSON: {
        fbmdr_str s = fbmdr_column_str(&c, row);
        out.append(s.ptr, (size_t)s.len);
        return;
    }
    }
}

void append_url_encoded(Buf &out, const char *s, size_t n) {
    char *d = out.ensure(n * 3);
    char *o = d;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            *o++ = (char)c;
        } else {
            *o++ = '%', *o++ = "0123456789ABCDEF"[c >> 4], *o++ = "0123456789ABCDEF"[c & 15];
        }
    }
    out.advance((size_t)(o - d));
}

void append_xml_text(Buf &out, const char *s, size_t n) {
    const char *end = s + n;
    while (s < end) {
        const char *q = simd::find_xml_special(s, end);
        out.append(s, (size_t)(q - s));
        if (q == end) break;
        switch (*q) {
        case '<': out.append("&lt;", 4); break;
        case '>': out.append("&gt;", 4); break;
        case '&': out.append("&amp;", 5); break;
        case '"': out.append("&quot;", 6); break;
        case '\t':
        case '\n':
        case '\r': out.push(*q); break;
        default: break; // other control chars are invalid in XML 1.0: drop
        }
        s = q + 1;
    }
}

// ------------------------------------------------------------------ JSON

JsonEncoder::JsonEncoder(const fbmdr_batch *b) {
    if (b) init(b->columns, b->num_columns);
}

void JsonEncoder::init(const fbmdr_column *cols, uint32_t n) {
    keys.clear();
    for (uint32_t i = 0; i < n; ++i) {
        Buf k;
        append_json_string(k, cols[i].name, std::strlen(cols[i].name));
        keys.emplace_back(k.data(), k.size());
        keys.back().push_back(':');
    }
}

void JsonEncoder::encode_row(const fbmdr_batch *b, uint64_t row, Buf &out) const {
    out.push('{');
    for (uint32_t c = 0; c < b->num_columns; ++c) {
        if (c) out.push(',');
        out.append(keys[c].data(), keys[c].size());
        append_json_value(out, b->columns[c], row);
    }
    out.push('}');
}

void JsonEncoder::encode_rows(const fbmdr_batch *b, const RowSel &sel, const char *sep, Buf &out) const {
    size_t seplen = std::strlen(sep);
    for (uint64_t i = sel.begin; i < sel.end; ++i) {
        if (i != sel.begin) out.append(sep, seplen);
        encode_row(b, sel.row(i), out);
    }
}

// ------------------------------------------------------------------ CSV

void csv_append_field(Buf &out, const char *s, size_t n, const CsvOptions &o) {
    const char *end     = s + n;
    bool        formula = n > 0 &&
                   (s[0] == '=' || s[0] == '+' || s[0] == '-' || s[0] == '@' || s[0] == '\t' || s[0] == '\r');
    bool        quote   = o.quote_all || (n > 0 && (s[0] == ' ' || s[n - 1] == ' '));
    if (!quote && simd::find_csv_special(s, end, o.delimiter, o.quote) != end) quote = true;
    if (!quote) {
        if (formula) out.push('\'');
        out.append(s, n);
        return;
    }
    out.push(o.quote);
    if (formula) out.push('\'');
    while (s < end) {
        const char *q = (const char *)std::memchr(s, o.quote, (size_t)(end - s));
        if (!q) {
            out.append(s, (size_t)(end - s));
            break;
        }
        out.append(s, (size_t)(q - s + 1));
        out.push(o.quote); // double the quote
        s = q + 1;
    }
    out.push(o.quote);
}

void csv_encode_header(const fbmdr_column *cols, uint32_t n, const CsvOptions &o, Buf &out) {
    for (uint32_t i = 0; i < n; ++i) {
        if (i) out.push(o.delimiter);
        csv_append_field(out, cols[i].name, std::strlen(cols[i].name), o);
    }
    out.append(o.newline);
}

void csv_encode_header(const fbmdr_field *fields, uint32_t n, const CsvOptions &o, Buf &out) {
    for (uint32_t i = 0; i < n; ++i) {
        if (i) out.push(o.delimiter);
        csv_append_field(out, fields[i].name, std::strlen(fields[i].name), o);
    }
    out.append(o.newline);
}

void csv_encode_rows(const fbmdr_batch *b, const RowSel &sel, const CsvOptions &o, Buf &out) {
    const uint32_t nc = b->num_columns;
    for (uint64_t i = sel.begin; i < sel.end; ++i) {
        uint64_t row = sel.row(i);
        for (uint32_t c = 0; c < nc; ++c) {
            if (c) out.push(o.delimiter);
            const fbmdr_column &col = b->columns[c];
            if (fbmdr_column_is_null(&col, row)) {
                out.append(o.null_text);
                continue;
            }
            switch (col.type) {
            case FBMDR_TYPE_STRING:
            case FBMDR_TYPE_JSON: {
                fbmdr_str s = fbmdr_column_str(&col, row);
                csv_append_field(out, s.ptr, (size_t)s.len, o);
                break;
            }
            case FBMDR_TYPE_BOOL:
                if (o.bool_as_int) out.push(fbmdr_column_bool(&col, row) ? '1' : '0');
                else append_text_value(out, col, row);
                break;
            default:
                if (o.quote_all) {
                    out.push(o.quote);
                    append_text_value(out, col, row);
                    out.push(o.quote);
                } else {
                    append_text_value(out, col, row);
                }
            }
        }
        out.append(o.newline);
    }
}

} // namespace fbmdr
