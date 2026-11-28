// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The user defined input schema: which JSON paths become which typed columns.
#pragma once

#include "core/common.h"
#include "json/dom.h"
#include "json/path.h"

#include <string>
#include <vector>

namespace fbmdr {

enum class TsFormat { Auto, Iso8601, EpochS, EpochMs, EpochUs, EpochNs };

// A default value, already converted to the field type.
struct DefaultValue {
    bool        set = false;
    int64_t     i   = 0;  // BOOL, INT32, INT64, TIMESTAMP
    double      d   = 0;  // FLOAT32, FLOAT64
    std::string s;        // STRING, JSON
};

struct FieldSpec {
    std::string           name;
    fbmdr_type            type = FBMDR_TYPE_STRING;
    std::string           path_text;
    std::vector<PathStep> path;
    bool                  required  = false;
    TsFormat              ts_format = TsFormat::Auto;
    DefaultValue          def;
};

struct Schema {
    std::vector<FieldSpec>   fields;
    std::vector<fbmdr_field> c_fields; // points into fields[i].name

    void finalize(); // fills c_fields
};

size_t      type_size(fbmdr_type t);
const char *type_name(fbmdr_type t);
bool        type_from_name(const std::string &s, fbmdr_type *out);

// Parse the "fields" array of the input config. Throws Error on bad config.
Schema parse_schema(const Value &fields);

} // namespace fbmdr
