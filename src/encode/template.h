// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Tiny placeholder templates for URLs, headers and request bodies.
//
//   {{field}}            value of a schema field for the current row
//   {{field|json}}       ... as a JSON literal ("abc", 12, null)
//   {{field|url}}        ... percent-encoded
//   {{field|raw}}        ... as plain text
//   {{rows}}             the encoded rows of the request (body format)
//   {{row_count}}        number of rows in the request
//   {{batch_index}}      index of the batch
//   {{request_index}}    running request counter
//   {{now}}              current UTC time, ISO 8601
//
// ${env:NAME} is resolved when the config is loaded, not here.
#pragma once

#include "core/memory.h"

#include <string>
#include <vector>

namespace fbmdr {

enum class TplEscape { Raw, Json, Url };

struct TplContext {
    const fbmdr_batch *batch         = nullptr;
    uint64_t           row           = 0;
    const char        *rows          = nullptr;
    size_t             rows_len      = 0;
    uint64_t           row_count     = 0;
    uint64_t           batch_index   = 0;
    uint64_t           request_index = 0;
};

class Template {
public:
    // Throws Error(FBMDR_ERR_CONFIG) on unknown placeholders.
    static Template compile(const std::string &text, const fbmdr_field *fields, uint32_t nfields, TplEscape default_esc);

    void render(Buf &out, const TplContext &ctx) const;
    std::string render_string(const TplContext &ctx) const;

    bool uses_row_fields() const { return uses_fields_; }
    bool uses_rows() const { return uses_rows_; }
    bool is_constant() const { return parts_.size() <= 1 && (parts_.empty() || parts_[0].kind == Part::Lit); }
    const std::string &source() const { return source_; }

private:
    struct Part {
        enum Kind { Lit, Field, Rows, RowCount, BatchIndex, RequestIndex, Now } kind = Lit;
        std::string lit;
        int         field = -1;
        TplEscape   esc   = TplEscape::Raw;
    };
    std::vector<Part> parts_;
    bool              uses_fields_ = false;
    bool              uses_rows_   = false;
    std::string       source_;
};

} // namespace fbmdr
