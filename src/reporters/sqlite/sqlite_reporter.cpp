// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// SQLite reporter (vendored SQLite amalgamation).
//
// Rows are inserted with cached multi-row prepared statements inside one
// transaction per batch, and strings are bound without copying.
//
// Options:
//   path                database file (required); ":memory:" works for tests
//   table               table name, default "report"
//   mode                "append" (default), "replace" (drop + create) or "truncate"
//   create              create the table if missing, default true
//   timestamp           "text" (ISO 8601, default) or "integer" (microseconds)
//   rows_per_statement  rows per INSERT, default: as many as fit (max 500)
//   pragmas             object of PRAGMA name -> value, applied on open.
//                       Defaults: journal_mode=WAL, synchronous=NORMAL,
//                       temp_store=MEMORY, cache_size=-65536 (64 MiB)
#include "reporters/builtin.h"

#include "core/numbers.h"
#include "json/dom.h"

#include <sqlite3.h>

namespace fbmdr {

namespace {

std::string quote_ident(const std::string &s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out += c;
    }
    return out + "\"";
}

const char *sql_type(fbmdr_type t, bool ts_integer) {
    switch (t) {
    case FBMDR_TYPE_BOOL:
    case FBMDR_TYPE_INT32:
    case FBMDR_TYPE_INT64: return "INTEGER";
    case FBMDR_TYPE_FLOAT32:
    case FBMDR_TYPE_FLOAT64: return "REAL";
    case FBMDR_TYPE_TIMESTAMP: return ts_integer ? "INTEGER" : "TEXT";
    case FBMDR_TYPE_STRING:
    case FBMDR_TYPE_JSON: return "TEXT";
    }
    return "TEXT";
}

} // namespace

class SqliteReporter : public Reporter {
public:
    ~SqliteReporter() override {
        for (auto &s : stmts_)
            if (s.second) sqlite3_finalize(s.second);
        if (db_) sqlite3_close_v2(db_);
    }

    void open(const Init &init) override {
        const Options &o = init.options();
        std::string    path = o.required_string("path");
        table_              = o.string("table", "report");
        std::string ts      = o.string("timestamp", "text");
        if (ts != "text" && ts != "integer") throw ReporterError("timestamp must be text or integer", FBMDR_ERR_CONFIG);
        ts_integer_ = ts == "integer";
        for (uint32_t i = 0; i < init.num_fields(); ++i) fields_.push_back(init.field(i));

        int rc = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr);
        if (rc != SQLITE_OK) throw ReporterError("cannot open SQLite database '" + path + "': " + errmsg(), FBMDR_ERR_IO);

        // Pragmas: defaults first, then user overrides.
        std::vector<std::pair<std::string, std::string>> pragmas = {
            {"journal_mode", "WAL"}, {"synchronous", "NORMAL"}, {"temp_store", "MEMORY"}, {"cache_size", "-65536"}};
        const Value *opts = (const Value *)init.raw()->options;
        if (const Value *pv = opts ? opts->get("pragmas") : nullptr) {
            if (!pv->is_object()) throw ReporterError("pragmas must be an object", FBMDR_ERR_CONFIG);
            for (const auto &m : pv->members()) {
                std::string v = m.second.is_string() ? m.second.as_string() : m.second.dump();
                bool        found = false;
                for (auto &p : pragmas)
                    if (p.first == m.first) p.second = v, found = true;
                if (!found) pragmas.emplace_back(m.first, v);
            }
        }
        for (const auto &p : pragmas) exec("PRAGMA " + p.first + " = " + p.second);

        std::string mode = o.string("mode", "append");
        if (mode == "replace") exec("DROP TABLE IF EXISTS " + quote_ident(table_));
        else if (mode != "append" && mode != "truncate") throw ReporterError("mode must be append, replace or truncate", FBMDR_ERR_CONFIG);
        if (o.boolean("create", true)) {
            std::string sql = "CREATE TABLE IF NOT EXISTS " + quote_ident(table_) + " (";
            for (size_t i = 0; i < fields_.size(); ++i) {
                if (i) sql += ", ";
                sql += quote_ident(fields_[i].name) + " " + sql_type(fields_[i].type, ts_integer_);
            }
            exec(sql + ")");
        }
        if (mode == "truncate") exec("DELETE FROM " + quote_ident(table_));

        // SQLite allows up to 32766 bound parameters per statement.
        int64_t per = o.integer("rows_per_statement", 0);
        int64_t max = 32766 / (int64_t)std::max<size_t>(fields_.size(), 1);
        if (per <= 0) per = std::min<int64_t>(max, 500);
        rows_per_stmt_ = (int)std::max<int64_t>(1, std::min(per, max));
    }

    void write(const BatchView &b) override {
        const uint64_t n = b.rows();
        exec("BEGIN");
        try {
            uint64_t r = 0;
            while (r < n) {
                int k = (int)std::min<uint64_t>((uint64_t)rows_per_stmt_, n - r);
                sqlite3_stmt *st = stmt_for(k);
                int           p  = 1;
                for (int i = 0; i < k; ++i, ++r)
                    for (uint32_t c = 0; c < b.num_columns(); ++c) bind(st, p++, b.raw()->columns[c], r);
                if (sqlite3_step(st) != SQLITE_DONE) throw ReporterError("SQLite insert failed: " + errmsg(), FBMDR_ERR_IO);
                sqlite3_reset(st);
                sqlite3_clear_bindings(st);
            }
            exec("COMMIT");
        } catch (...) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
        rows_ += n;
    }

    void close(fbmdr_reporter_stats &st) override {
        st.rows_written = rows_;
        for (auto &s : stmts_)
            if (s.second) sqlite3_finalize(s.second);
        stmts_.clear();
        if (db_) {
            sqlite3_exec(db_, "PRAGMA wal_checkpoint(TRUNCATE)", nullptr, nullptr, nullptr);
            if (sqlite3_close_v2(db_) != SQLITE_OK) throw ReporterError("closing SQLite database failed", FBMDR_ERR_IO);
            db_ = nullptr;
        }
    }

private:
    std::string errmsg() const { return db_ ? sqlite3_errmsg(db_) : "unknown error"; }

    void exec(const std::string &sql) {
        char *err = nullptr;
        if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
            std::string e = err ? err : "unknown error";
            sqlite3_free(err);
            throw ReporterError("SQLite: " + e + " (in: " + sql + ")", FBMDR_ERR_IO);
        }
    }

    sqlite3_stmt *stmt_for(int rows) {
        for (auto &s : stmts_)
            if (s.first == rows) return s.second;
        std::string sql = "INSERT INTO " + quote_ident(table_) + " (";
        for (size_t i = 0; i < fields_.size(); ++i) sql += (i ? ", " : "") + quote_ident(fields_[i].name);
        sql += ") VALUES ";
        std::string tuple = "(";
        for (size_t i = 0; i < fields_.size(); ++i) tuple += i ? ",?" : "?";
        tuple += ")";
        for (int r = 0; r < rows; ++r) sql += (r ? "," : "") + tuple;
        sqlite3_stmt *st = nullptr;
        if (sqlite3_prepare_v3(db_, sql.c_str(), (int)sql.size(), SQLITE_PREPARE_PERSISTENT, &st, nullptr) != SQLITE_OK)
            throw ReporterError("SQLite prepare failed: " + errmsg(), FBMDR_ERR_IO);
        // Keep at most two statements: the full size and one tail size.
        if (stmts_.size() >= 2) {
            sqlite3_finalize(stmts_.back().second);
            stmts_.pop_back();
        }
        stmts_.emplace_back(rows, st);
        return st;
    }

    void bind(sqlite3_stmt *st, int p, const fbmdr_column &c, uint64_t r) {
        if (fbmdr_column_is_null(&c, r)) {
            sqlite3_bind_null(st, p);
            return;
        }
        switch (c.type) {
        case FBMDR_TYPE_BOOL: sqlite3_bind_int(st, p, fbmdr_column_bool(&c, r)); break;
        case FBMDR_TYPE_INT32: sqlite3_bind_int(st, p, fbmdr_column_int32(&c, r)); break;
        case FBMDR_TYPE_INT64: sqlite3_bind_int64(st, p, fbmdr_column_int64(&c, r)); break;
        case FBMDR_TYPE_FLOAT32: sqlite3_bind_double(st, p, fbmdr_column_float32(&c, r)); break;
        case FBMDR_TYPE_FLOAT64: sqlite3_bind_double(st, p, fbmdr_column_float64(&c, r)); break;
        case FBMDR_TYPE_TIMESTAMP:
            if (ts_integer_) {
                sqlite3_bind_int64(st, p, fbmdr_column_int64(&c, r));
            } else {
                char   buf[40];
                size_t n = write_iso8601(buf, fbmdr_column_int64(&c, r));
                sqlite3_bind_text(st, p, buf, (int)n, SQLITE_TRANSIENT);
            }
            break;
        case FBMDR_TYPE_STRING:
        case FBMDR_TYPE_JSON: {
            fbmdr_str s = fbmdr_column_str(&c, r);
            // Zero copy: the batch outlives the statement execution.
            sqlite3_bind_text64(st, p, s.ptr ? s.ptr : "", (sqlite3_uint64)s.len, SQLITE_STATIC, SQLITE_UTF8);
            break;
        }
        }
    }

    sqlite3                                   *db_ = nullptr;
    std::string                                table_;
    std::vector<fbmdr_field>                   fields_;
    std::vector<std::pair<int, sqlite3_stmt *>> stmts_;
    bool                                       ts_integer_    = false;
    int                                        rows_per_stmt_ = 1;
    uint64_t                                   rows_          = 0;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(sqlite, fbmdr::SqliteReporter, 0)
