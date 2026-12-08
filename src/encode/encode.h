// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Fast row encoders shared by the built-in reporters and the host API.
#pragma once

#include "core/memory.h"

#include <string>
#include <vector>

namespace fbmdr {

// Selection of rows: either the range [begin, end) or an explicit index list.
struct RowSel {
    uint64_t        begin = 0;
    uint64_t        end   = 0;
    const uint32_t *idx   = nullptr; // when set, rows are idx[begin..end)
    uint64_t        row(uint64_t i) const { return idx ? idx[i] : i; }
};

// ---- value level -------------------------------------------------------

void append_json_string(Buf &out, const char *s, size_t n);
// Append one column value as a JSON literal (null when missing).
void append_json_value(Buf &out, const fbmdr_column &c, uint64_t row);
// Append the value as plain text (no quoting): numbers, ISO timestamps,
// "true"/"false", raw strings. Null appends nothing.
void append_text_value(Buf &out, const fbmdr_column &c, uint64_t row);
void append_url_encoded(Buf &out, const char *s, size_t n);
// XML text content: escapes <>&" and drops bytes not allowed in XML 1.0.
void append_xml_text(Buf &out, const char *s, size_t n);

// ---- JSON --------------------------------------------------------------

struct JsonEncoder {
    std::vector<std::string> keys; // pre-escaped `"name":`

    explicit JsonEncoder(const fbmdr_batch *b = nullptr);
    void init(const fbmdr_column *cols, uint32_t n);
    // One object per row, rows separated by `sep` (no leading/trailing sep).
    void encode_rows(const fbmdr_batch *b, const RowSel &sel, const char *sep, Buf &out) const;
    void encode_row(const fbmdr_batch *b, uint64_t row, Buf &out) const;
};

// ---- CSV ---------------------------------------------------------------

struct CsvOptions {
    char        delimiter = ',';
    char        quote     = '"';
    std::string null_text;           // text for nulls
    std::string newline = "\n";
    bool        quote_all = false;
    bool        bool_as_int = false; // 1/0 instead of true/false
};

// Writes one text field. A field that starts with = + - @ tab or CR always gets a ' in front, so a spreadsheet shows
// it as text instead of running it as a formula (CSV injection). There is no way to turn this off.
void csv_append_field(Buf &out, const char *s, size_t n, const CsvOptions &o);
void csv_encode_header(const fbmdr_column *cols, uint32_t n, const CsvOptions &o, Buf &out);
void csv_encode_header(const fbmdr_field *fields, uint32_t n, const CsvOptions &o, Buf &out);
void csv_encode_rows(const fbmdr_batch *b, const RowSel &sel, const CsvOptions &o, Buf &out);

} // namespace fbmdr
