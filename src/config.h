// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Configuration model and parser.
#pragma once

#include "json/dom.h"
#include "json/mapper.h"
#include "json/splitter.h"
#include "schema.h"

#include <string>
#include <vector>

namespace fbmdr {

struct RuntimeConfig {
    unsigned                 threads        = 0;          // 0 = all cores
    uint64_t                 batch_rows     = 65536;      // max rows per batch
    uint64_t                 chunk_bytes    = 16u << 20;  // input bytes per parse task
    uint64_t                 memory_budget  = 256u << 20; // bytes in flight
    bool                     preserve_order = true;
    RowErrorPolicy           on_row_error   = RowErrorPolicy::Skip;
    uint64_t                 max_error_logs = 10;
    std::vector<std::string> plugin_dirs;
};

enum class InputFormat { Auto, Json, Ndjson };

struct InputConfig {
    InputFormat format = InputFormat::Auto;
    std::string records_text;
    RecordsPath records;
    Schema      schema;
};

struct ReporterSpec {
    std::string type;
    std::string label;   // "name" in config, defaults to type
    std::string plugin;  // optional library to load
    Value       options; // the whole reporter object (after env substitution)
    std::string options_json;
};

struct Config {
    RuntimeConfig             runtime;
    InputConfig               input;
    std::vector<ReporterSpec> reporters;
};

// Throws Error(FBMDR_ERR_CONFIG).
Config parse_config(const char *json, size_t len);

// Replace ${env:NAME} and ${env:NAME:-default} in every string of v.
void substitute_env(Value &v);
std::string substitute_env_string(const std::string &s);

} // namespace fbmdr
