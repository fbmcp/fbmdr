// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "encode/template.h"

#include "core/numbers.h"
#include "encode/encode.h"

#include <chrono>
#include <cstring>

namespace fbmdr {

namespace {
std::string trim(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
    return s.substr(b, e - b);
}
} // namespace

Template Template::compile(const std::string &text, const fbmdr_field *fields, uint32_t nfields, TplEscape default_esc) {
    Template t;
    t.source_ = text;
    size_t i  = 0;
    Part   lit;
    while (i < text.size()) {
        size_t open = text.find("{{", i);
        if (open == std::string::npos) {
            lit.lit += text.substr(i);
            break;
        }
        lit.lit += text.substr(i, open - i);
        size_t close = text.find("}}", open + 2);
        if (close == std::string::npos) fail(FBMDR_ERR_CONFIG, "template: unterminated '{{' in: " + text);
        std::string inner = trim(text.substr(open + 2, close - open - 2));
        i                 = close + 2;

        Part        p;
        std::string name = inner, filter;
        size_t      bar  = inner.find('|');
        if (bar != std::string::npos) name = trim(inner.substr(0, bar)), filter = trim(inner.substr(bar + 1));
        p.esc = default_esc;
        if (filter == "json") p.esc = TplEscape::Json;
        else if (filter == "url") p.esc = TplEscape::Url;
        else if (filter == "raw") p.esc = TplEscape::Raw;
        else if (!filter.empty()) fail(FBMDR_ERR_CONFIG, "template: unknown filter '" + filter + "' (use json, url or raw)");

        if (name == "rows") p.kind = Part::Rows, t.uses_rows_ = true;
        else if (name == "row_count") p.kind = Part::RowCount;
        else if (name == "batch_index") p.kind = Part::BatchIndex;
        else if (name == "request_index") p.kind = Part::RequestIndex;
        else if (name == "now") p.kind = Part::Now;
        else {
            p.kind = Part::Field;
            for (uint32_t f = 0; f < nfields; ++f)
                if (name == fields[f].name) p.field = (int)f;
            if (p.field < 0) fail(FBMDR_ERR_CONFIG, "template: unknown placeholder '{{" + name + "}}'");
            t.uses_fields_ = true;
        }
        if (!lit.lit.empty()) {
            t.parts_.push_back(lit);
            lit.lit.clear();
        }
        t.parts_.push_back(std::move(p));
    }
    if (!lit.lit.empty()) t.parts_.push_back(lit);
    return t;
}

void Template::render(Buf &out, const TplContext &ctx) const {
    char num[40];
    for (const Part &p : parts_) {
        switch (p.kind) {
        case Part::Lit: out.append(p.lit); break;
        case Part::Rows: out.append(ctx.rows, ctx.rows_len); break;
        case Part::RowCount: out.append(num, write_int64(num, (int64_t)ctx.row_count)); break;
        case Part::BatchIndex: out.append(num, write_int64(num, (int64_t)ctx.batch_index)); break;
        case Part::RequestIndex: out.append(num, write_int64(num, (int64_t)ctx.request_index)); break;
        case Part::Now: {
            int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
            size_t n = write_iso8601(num, us);
            if (p.esc == TplEscape::Json) out.push('"');
            out.append(num, n);
            if (p.esc == TplEscape::Json) out.push('"');
            break;
        }
        case Part::Field: {
            if (!ctx.batch) break;
            const fbmdr_column &c = ctx.batch->columns[p.field];
            if (p.esc == TplEscape::Json) {
                append_json_value(out, c, ctx.row);
            } else if (p.esc == TplEscape::Url) {
                Buf tmp;
                append_text_value(tmp, c, ctx.row);
                append_url_encoded(out, tmp.data(), tmp.size());
            } else {
                append_text_value(out, c, ctx.row);
            }
            break;
        }
        }
    }
}

std::string Template::render_string(const TplContext &ctx) const {
    Buf b;
    render(b, ctx);
    return std::string(b.data() ? b.data() : "", b.size());
}

} // namespace fbmdr
