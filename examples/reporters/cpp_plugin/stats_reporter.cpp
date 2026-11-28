// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Example out-of-repository reporter plugin written in C++.
//
// Computes count / nulls / min / max / sum / mean per numeric column and
// writes a JSON summary when the report ends.
//
// Config:
//   { "type": "column_stats", "plugin": "/path/to/libstats_reporter.dylib",
//     "path": "stats.json" }            // omit path to print to stdout
#include <fbmdr.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

struct ColStats {
    std::string name;
    bool        numeric = false;
    uint64_t    count = 0, nulls = 0;
    double      min = std::numeric_limits<double>::infinity();
    double      max = -std::numeric_limits<double>::infinity();
    double      sum = 0;
};

bool is_numeric(fbmdr_type t) {
    return t == FBMDR_TYPE_INT32 || t == FBMDR_TYPE_INT64 || t == FBMDR_TYPE_FLOAT32 || t == FBMDR_TYPE_FLOAT64 ||
           t == FBMDR_TYPE_BOOL;
}

} // namespace

class ColumnStatsReporter : public fbmdr::Reporter {
public:
    void open(const fbmdr::Init &init) override {
        path_ = init.options().string("path", "");
        for (uint32_t i = 0; i < init.num_fields(); ++i) {
            ColStats c;
            c.name    = init.field(i).name;
            c.numeric = is_numeric(init.field(i).type);
            cols_.push_back(c);
        }
    }

    void write(const fbmdr::BatchView &b) override {
        for (uint32_t ci = 0; ci < b.num_columns(); ++ci) {
            ColStats         &s = cols_[ci];
            fbmdr::ColumnView c = b.column(ci);
            for (uint64_t r = 0; r < b.rows(); ++r) {
                if (c.is_null(r)) {
                    ++s.nulls;
                    continue;
                }
                ++s.count;
                if (!s.numeric) continue;
                double v = c.as_double(r);
                if (std::isnan(v)) continue;
                s.sum += v;
                if (v < s.min) s.min = v;
                if (v > s.max) s.max = v;
            }
        }
        rows_ += b.rows();
    }

    void close(fbmdr_reporter_stats &st) override {
        std::string out = "{\"rows\":" + std::to_string(rows_) + ",\"columns\":[";
        for (size_t i = 0; i < cols_.size(); ++i) {
            const ColStats &s = cols_[i];
            char            buf[512];
            if (s.numeric && s.count) {
                std::snprintf(buf, sizeof(buf), "{\"name\":\"%s\",\"count\":%llu,\"nulls\":%llu,\"min\":%.17g,\"max\":%.17g,\"sum\":%.17g,\"mean\":%.17g}",
                              s.name.c_str(), (unsigned long long)s.count, (unsigned long long)s.nulls, s.min, s.max, s.sum,
                              s.sum / (double)s.count);
            } else {
                std::snprintf(buf, sizeof(buf), "{\"name\":\"%s\",\"count\":%llu,\"nulls\":%llu}", s.name.c_str(),
                              (unsigned long long)s.count, (unsigned long long)s.nulls);
            }
            out += (i ? "," : "") + std::string(buf);
        }
        out += "]}\n";
        FILE *f = path_.empty() ? stdout : std::fopen(path_.c_str(), "w");
        if (!f) throw fbmdr::ReporterError("cannot write " + path_, FBMDR_ERR_IO);
        std::fputs(out.c_str(), f);
        if (f != stdout) std::fclose(f);
        st.rows_written  = rows_;
        st.bytes_written = out.size();
    }

private:
    std::string           path_;
    std::vector<ColStats> cols_;
    uint64_t              rows_ = 0;
};

FBMDR_EXPORT_REPORTERS(fbmdr::vtable_for<ColumnStatsReporter>("column_stats"))
