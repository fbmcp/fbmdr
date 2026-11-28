// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "config.h"

#include "core/log.h"

#include <cstdlib>

namespace fbmdr {

std::string substitute_env_string(const std::string &s) {
    if (s.find("${env:") == std::string::npos) return s;
    std::string out;
    size_t      i = 0;
    while (i < s.size()) {
        size_t p = s.find("${env:", i);
        if (p == std::string::npos) {
            out += s.substr(i);
            break;
        }
        out += s.substr(i, p - i);
        size_t close = s.find('}', p);
        if (close == std::string::npos) {
            out += s.substr(p);
            break;
        }
        std::string spec = s.substr(p + 6, close - p - 6);
        std::string name = spec, def;
        bool        has_def = false;
        size_t      dpos    = spec.find(":-");
        if (dpos != std::string::npos) name = spec.substr(0, dpos), def = spec.substr(dpos + 2), has_def = true;
        const char *v = std::getenv(name.c_str());
        if (v && *v) out += v;
        else if (has_def) out += def;
        else FBMDR_LOG_WARN("environment variable '%s' is not set", name.c_str());
        i = close + 1;
    }
    return out;
}

void substitute_env(Value &v) {
    if (v.is_string()) {
        v.as_string() = substitute_env_string(v.as_string());
    } else if (v.is_array()) {
        for (Value &x : v.items()) substitute_env(x);
    } else if (v.is_object()) {
        for (auto &m : v.members()) substitute_env(m.second);
    }
}

namespace {

uint64_t positive(const Value &obj, const char *key, uint64_t def) {
    const Value *v = obj.get(key);
    if (!v) return def;
    if (!v->is_number() || v->as_double() < 0) fail(FBMDR_ERR_CONFIG, std::string("runtime.") + key + " must be a non-negative number");
    return (uint64_t)v->as_double();
}

} // namespace

Config parse_config(const char *json, size_t len) {
    Value root = parse_json(json, len, "config");
    if (!root.is_object()) fail(FBMDR_ERR_CONFIG, "config must be a JSON object");
    substitute_env(root);

    Config cfg;
    // ---- runtime
    if (const Value *rt = root.get("runtime")) {
        if (!rt->is_object()) fail(FBMDR_ERR_CONFIG, "runtime must be an object");
        cfg.runtime.threads        = (unsigned)positive(*rt, "threads", 0);
        cfg.runtime.batch_rows     = positive(*rt, "batch_rows", cfg.runtime.batch_rows);
        cfg.runtime.chunk_bytes    = positive(*rt, "chunk_kb", cfg.runtime.chunk_bytes / 1024) * 1024;
        cfg.runtime.memory_budget  = positive(*rt, "memory_budget_mb", cfg.runtime.memory_budget >> 20) << 20;
        cfg.runtime.preserve_order = rt->get_bool("preserve_order", true);
        cfg.runtime.max_error_logs = positive(*rt, "max_error_logs", cfg.runtime.max_error_logs);
        std::string pol            = rt->get_string("on_row_error", "skip");
        if (pol == "skip") cfg.runtime.on_row_error = RowErrorPolicy::Skip;
        else if (pol == "null") cfg.runtime.on_row_error = RowErrorPolicy::Null;
        else if (pol == "fail") cfg.runtime.on_row_error = RowErrorPolicy::Fail;
        else fail(FBMDR_ERR_CONFIG, "runtime.on_row_error must be skip, null or fail");
        if (const Value *pd = rt->get("plugin_dirs")) {
            if (!pd->is_array()) fail(FBMDR_ERR_CONFIG, "runtime.plugin_dirs must be an array of strings");
            for (const Value &d : pd->items())
                if (d.is_string()) cfg.runtime.plugin_dirs.push_back(d.as_string());
        }
        if (cfg.runtime.batch_rows == 0) cfg.runtime.batch_rows = 65536;
        if (cfg.runtime.batch_rows > (1u << 24)) cfg.runtime.batch_rows = 1u << 24;
        if (cfg.runtime.chunk_bytes < 4096) cfg.runtime.chunk_bytes = 4096;
        if (cfg.runtime.memory_budget < (8u << 20)) cfg.runtime.memory_budget = 8u << 20;
    }

    // ---- input
    const Value *in = root.get("input");
    if (!in || !in->is_object()) fail(FBMDR_ERR_CONFIG, "config needs an \"input\" object");
    std::string fmt = in->get_string("format", "auto");
    if (fmt == "auto") cfg.input.format = InputFormat::Auto;
    else if (fmt == "json") cfg.input.format = InputFormat::Json;
    else if (fmt == "ndjson" || fmt == "jsonl" || fmt == "jsonlines") cfg.input.format = InputFormat::Ndjson;
    else fail(FBMDR_ERR_CONFIG, "input.format must be auto, json or ndjson");
    cfg.input.records_text = in->get_string("records", "");
    cfg.input.records      = RecordsPath::parse(cfg.input.records_text);
    const Value *fields    = in->get("fields");
    if (!fields) fail(FBMDR_ERR_CONFIG, "input.fields is required");
    cfg.input.schema = parse_schema(*fields);

    // ---- reporters
    const Value *reps = root.get("reporters");
    if (!reps || !reps->is_array() || reps->items().empty())
        fail(FBMDR_ERR_CONFIG, "config needs a non-empty \"reporters\" array");
    for (const Value &r : reps->items()) {
        if (!r.is_object()) fail(FBMDR_ERR_CONFIG, "each reporter must be an object");
        ReporterSpec spec;
        spec.type = r.get_string("type");
        if (spec.type.empty()) fail(FBMDR_ERR_CONFIG, "reporter without a \"type\"");
        spec.label        = r.get_string("name", spec.type);
        spec.plugin       = r.get_string("plugin");
        spec.options      = r;
        spec.options_json = r.dump();
        cfg.reporters.push_back(std::move(spec));
    }
    return cfg;
}

} // namespace fbmdr
