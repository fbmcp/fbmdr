// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Maps JSON records into batch rows in one pass.
//
// All field paths are compiled into one key trie. The mapper walks a record
// once: keys that lead to a field are descended, everything else is skipped
// with SIMD scanning. Unescaped strings and raw JSON values are not copied;
// they point straight into the input buffer.
#pragma once

#include "batch.h"
#include "schema.h"

#include <string>
#include <vector>

namespace fbmdr {

enum class RowErrorPolicy { Skip, Null, Fail };

class RecordMapper {
public:
    enum Result { Ok, RowError, ParseError };

    RecordMapper(const Schema &schema, RowErrorPolicy policy);

    // Map the record value in [p, end) into row b.rows of b. On Ok the row
    // is committed (b.rows is incremented). On errors the row is not
    // committed and *err describes the problem.
    Result map(const char *p, const char *end, Batch &b, std::string *err);

private:
    struct Node {
        std::vector<int>                         fields;   // fields ending here
        std::vector<std::pair<std::string, int>> keys;     // child by key
        std::vector<std::pair<uint64_t, int>>    indexes;  // child by array index
        bool                                     wants_raw = false; // a JSON/STRING field may want raw text
    };

    int  child_key(int node, const char *k, size_t n) const;
    int  child_index(int node, uint64_t i) const;
    const char *parse_value(const char *p, const char *end, int node, int depth);
    void        assign_scalar(int field, char kind, const char *s, size_t n, bool escaped);
    void        assign_raw(int field, const char *s, size_t n);
    void        type_error(int field, const char *what);
    fbmdr_str   decode_string(const char *s, size_t n, bool escaped);

    const Schema         &schema_;
    RowErrorPolicy        policy_;
    std::vector<Node>     nodes_;
    // Per-row state.
    Batch                *b_   = nullptr;
    uint64_t              row_ = 0;
    std::vector<uint8_t>  seen_;
    std::string          *err_       = nullptr;
    bool                  row_error_ = false;
    bool                  parse_err_ = false;
};

// Decode a JSON string body (without quotes) into dst. dst must hold n bytes
// (decoding never grows). Returns the decoded length or SIZE_MAX on a bad
// escape.
size_t json_unescape(const char *s, size_t n, char *dst);

} // namespace fbmdr
