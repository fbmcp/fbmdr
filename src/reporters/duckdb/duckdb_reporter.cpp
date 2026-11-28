// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// DuckDB reporter (optional, -DFBMDR_DUCKDB=ON).
//
// Uses the appender with whole data chunks: fixed width columns (including
// timestamps, which DuckDB also stores as microseconds) are memcpy'd straight
// from the batch; strings are handed over without escaping.
//
// Options:
//   path    database file (required), ":memory:" for tests
//   table   table name, default "report"
//   mode    "append" (default), "replace" or "truncate"
//   create  create the table if missing, default true
#include "reporters/builtin.h"

#include <duckdb.h>

#include <cstring>

namespace fbmdr {

namespace {

std::string quote_ident(const std::string &s) {
    std::string out = "\"";
    for (char c : s) out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + "\"";
}

duckdb_type duck_type(fbmdr_type t) {
    switch (t) {
    case FBMDR_TYPE_BOOL: return DUCKDB_TYPE_BOOLEAN;
    case FBMDR_TYPE_INT32: return DUCKDB_TYPE_INTEGER;
    case FBMDR_TYPE_INT64: return DUCKDB_TYPE_BIGINT;
    case FBMDR_TYPE_FLOAT32: return DUCKDB_TYPE_FLOAT;
    case FBMDR_TYPE_FLOAT64: return DUCKDB_TYPE_DOUBLE;
    case FBMDR_TYPE_TIMESTAMP: return DUCKDB_TYPE_TIMESTAMP;
    default: return DUCKDB_TYPE_VARCHAR;
    }
}

const char *sql_type(fbmdr_type t) {
    switch (t) {
    case FBMDR_TYPE_BOOL: return "BOOLEAN";
    case FBMDR_TYPE_INT32: return "INTEGER";
    case FBMDR_TYPE_INT64: return "BIGINT";
    case FBMDR_TYPE_FLOAT32: return "FLOAT";
    case FBMDR_TYPE_FLOAT64: return "DOUBLE";
    case FBMDR_TYPE_TIMESTAMP: return "TIMESTAMP";
    default: return "VARCHAR";
    }
}

} // namespace

class DuckdbReporter : public Reporter {
public:
    ~DuckdbReporter() override { shutdown(); }

    void open(const Init &init) override {
        const Options &o    = init.options();
        std::string    path = o.required_string("path");
        table_              = o.string("table", "report");
        for (uint32_t i = 0; i < init.num_fields(); ++i) fields_.push_back(init.field(i));
        char *err = nullptr;
        if (duckdb_open_ext(path.c_str(), &db_, nullptr, &err) != DuckDBSuccess) {
            std::string e = err ? err : "unknown error";
            duckdb_free(err);
            throw ReporterError("cannot open DuckDB database '" + path + "': " + e, FBMDR_ERR_IO);
        }
        if (duckdb_connect(db_, &con_) != DuckDBSuccess) throw ReporterError("DuckDB connect failed", FBMDR_ERR_IO);
        std::string mode = o.string("mode", "append");
        if (mode == "replace") exec("DROP TABLE IF EXISTS " + quote_ident(table_));
        else if (mode != "append" && mode != "truncate") throw ReporterError("mode must be append, replace or truncate", FBMDR_ERR_CONFIG);
        if (o.boolean("create", true)) {
            std::string sql = "CREATE TABLE IF NOT EXISTS " + quote_ident(table_) + " (";
            for (size_t i = 0; i < fields_.size(); ++i) sql += (i ? ", " : "") + quote_ident(fields_[i].name) + " " + sql_type(fields_[i].type);
            exec(sql + ")");
        }
        if (mode == "truncate") exec("DELETE FROM " + quote_ident(table_));
        if (duckdb_appender_create(con_, nullptr, table_.c_str(), &app_) != DuckDBSuccess)
            throw ReporterError("DuckDB appender: " + std::string(duckdb_appender_error(app_)), FBMDR_ERR_IO);
        for (const auto &f : fields_) types_.push_back(duckdb_create_logical_type(duck_type(f.type)));
    }

    void write(const BatchView &b) override {
        const uint64_t vsize = duckdb_vector_size();
        const uint64_t n     = b.rows();
        for (uint64_t base = 0; base < n; base += vsize) {
            uint64_t          cnt   = std::min(vsize, n - base);
            duckdb_data_chunk chunk = duckdb_create_data_chunk(types_.data(), types_.size());
            for (uint32_t c = 0; c < b.num_columns(); ++c) fill(duckdb_data_chunk_get_vector(chunk, c), b.raw()->columns[c], base, cnt);
            duckdb_data_chunk_set_size(chunk, cnt);
            duckdb_state st = duckdb_append_data_chunk(app_, chunk);
            duckdb_destroy_data_chunk(&chunk);
            if (st != DuckDBSuccess) throw ReporterError("DuckDB append: " + std::string(duckdb_appender_error(app_)), FBMDR_ERR_IO);
        }
        rows_ += n;
    }

    void flush() override {
        if (app_ && duckdb_appender_flush(app_) != DuckDBSuccess)
            throw ReporterError("DuckDB flush: " + std::string(duckdb_appender_error(app_)), FBMDR_ERR_IO);
    }

    void close(fbmdr_reporter_stats &st) override {
        st.rows_written = rows_;
        shutdown();
    }

private:
    void exec(const std::string &sql) {
        duckdb_result res;
        if (duckdb_query(con_, sql.c_str(), &res) != DuckDBSuccess) {
            std::string e = duckdb_result_error(&res) ? duckdb_result_error(&res) : "unknown error";
            duckdb_destroy_result(&res);
            throw ReporterError("DuckDB: " + e + " (in: " + sql + ")", FBMDR_ERR_IO);
        }
        duckdb_destroy_result(&res);
    }

    void fill(duckdb_vector v, const fbmdr_column &col, uint64_t base, uint64_t cnt) {
        if (col.validity) {
            duckdb_vector_ensure_validity_writable(v);
            uint64_t *valid = duckdb_vector_get_validity(v);
            for (uint64_t i = 0; i < cnt; ++i)
                if (fbmdr_column_is_null(&col, base + i)) duckdb_validity_set_row_invalid(valid, i);
        }
        void *dst = duckdb_vector_get_data(v);
        switch (col.type) {
        case FBMDR_TYPE_BOOL: std::memcpy(dst, (const uint8_t *)col.values + base, cnt); break;
        case FBMDR_TYPE_INT32:
        case FBMDR_TYPE_FLOAT32: std::memcpy(dst, (const char *)col.values + base * 4, cnt * 4); break;
        case FBMDR_TYPE_INT64:
        case FBMDR_TYPE_FLOAT64:
        case FBMDR_TYPE_TIMESTAMP: std::memcpy(dst, (const char *)col.values + base * 8, cnt * 8); break;
        case FBMDR_TYPE_STRING:
        case FBMDR_TYPE_JSON:
            for (uint64_t i = 0; i < cnt; ++i) {
                fbmdr_str s = fbmdr_column_str(&col, base + i);
                duckdb_vector_assign_string_element_len(v, i, s.ptr ? s.ptr : "", (idx_t)s.len);
            }
            break;
        }
    }

    void shutdown() {
        if (app_) {
            duckdb_appender_close(app_);
            duckdb_appender_destroy(&app_);
            app_ = nullptr;
        }
        for (auto &t : types_) duckdb_destroy_logical_type(&t);
        types_.clear();
        if (con_) duckdb_disconnect(&con_), con_ = nullptr;
        if (db_) duckdb_close(&db_), db_ = nullptr;
    }

    duckdb_database                  db_  = nullptr;
    duckdb_connection                con_ = nullptr;
    duckdb_appender                  app_ = nullptr;
    std::string                      table_;
    std::vector<fbmdr_field>         fields_;
    std::vector<duckdb_logical_type> types_;
    uint64_t                         rows_ = 0;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(duckdb, fbmdr::DuckdbReporter, 0)
