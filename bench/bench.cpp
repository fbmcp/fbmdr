// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// fbmdr-bench: throughput of each reporter on synthetic in-memory data.
//
//   fbmdr-bench [rows] [threads] [tmp_dir]
//
// Generates NDJSON and JSON-array inputs in memory, then reports them with
// every built-in file/database reporter and prints MB/s and rows/s.
#include "fbmdr.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static std::string make_ndjson(uint64_t rows, bool array) {
    std::string out;
    out.reserve(rows * 200);
    if (array) out += "{\"data\":{\"items\":[\n";
    char line[512];
    for (uint64_t i = 1; i <= rows; ++i) {
        int n = std::snprintf(line, sizeof(line),
                              "%s{\"id\":%llu,\"user\":{\"name\":\"user_%llu\",\"email\":\"u%llu@example.com\"},"
                              "\"ts\":\"2026-%02d-%02dT%02d:%02d:%02dZ\",\"amount\":%llu.%02llu,\"active\":%s,"
                              "\"tags\":[\"alpha\",\"beta\"],\"note\":\"row %llu says \\\"hi\\\", ok\"}%s",
                              (array && i > 1) ? ",\n" : "", (unsigned long long)i, (unsigned long long)(i % 100000),
                              (unsigned long long)(i % 100000), (int)(i % 12 + 1), (int)(i % 28 + 1), (int)(i % 24),
                              (int)(i % 60), (int)(i * 7 % 60), (unsigned long long)(i % 10000), (unsigned long long)(i % 100),
                              (i & 1) ? "true" : "false", (unsigned long long)i, array ? "" : "\n");
        out.append(line, (size_t)n);
    }
    if (array) out += "\n]}}\n";
    return out;
}

static const char *kFields =
    "\"fields\":["
    "{\"name\":\"id\",\"type\":\"int64\"},{\"name\":\"user\",\"path\":\"$.user.name\"},"
    "{\"name\":\"email\",\"path\":\"$.user.email\"},{\"name\":\"ts\",\"type\":\"timestamp\"},"
    "{\"name\":\"amount\",\"type\":\"float64\"},{\"name\":\"active\",\"type\":\"bool\"},"
    "{\"name\":\"tags\",\"type\":\"json\"},{\"name\":\"note\"}]";

static void run(const char *label, const std::string &data, const std::string &records, const std::string &reporter,
                unsigned threads) {
    std::string cfg = "{\"runtime\":{\"threads\":" + std::to_string(threads) + "},\"input\":{\"records\":\"" + records +
                      "\"," + kFields + "},\"reporters\":[" + reporter + "]}";
    fbmdr_ctx *ctx = nullptr;
    if (fbmdr_ctx_create_from_config(cfg.data(), cfg.size(), &ctx) != FBMDR_OK) {
        std::fprintf(stderr, "config error: %s\n", fbmdr_last_error(nullptr));
        std::exit(1);
    }
    fbmdr_stats st;
    auto        t0 = std::chrono::steady_clock::now();
    if (fbmdr_report_buffer(ctx, data.data(), data.size(), &st) != FBMDR_OK) {
        std::fprintf(stderr, "%s: %s\n", label, fbmdr_last_error(ctx));
        std::exit(1);
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-28s %8.0f MB/s %12.0f rows/s %9.1f MB out  %7.1f MB peak\n", label, (double)data.size() / 1e6 / secs,
                (double)st.rows_out / secs, (double)st.reporters[0].stats.bytes_written / 1e6, (double)st.peak_memory / 1e6);
    fbmdr_ctx_free(ctx);
}

int main(int argc, char **argv) {
    uint64_t    rows    = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 2000000;
    unsigned    threads = argc > 2 ? (unsigned)std::atoi(argv[2]) : 0;
    std::string dir     = argc > 3 ? argv[3] : "/tmp";
    std::printf("fbmdr %s (%s), %llu rows, threads=%s\n", fbmdr_version(), fbmdr_features(), (unsigned long long)rows,
                threads ? std::to_string(threads).c_str() : "all");
    std::string nd = make_ndjson(rows, false), js = make_ndjson(rows, true);
    std::printf("input: ndjson %.1f MB, json %.1f MB\n\n", nd.size() / 1e6, js.size() / 1e6);

    run("ndjson -> null (parse only)", nd, "", "{\"type\":\"null\"}", threads);
    run("json   -> null (parse only)", js, "$.data.items[*]", "{\"type\":\"null\"}", threads);
    run("ndjson -> csv", nd, "", "{\"type\":\"csv\",\"path\":\"" + dir + "/bench.csv\"}", threads);
    run("ndjson -> json", nd, "", "{\"type\":\"json\",\"path\":\"" + dir + "/bench.ndjson\"}", threads);
    run("ndjson -> xlsx", nd, "", "{\"type\":\"xlsx\",\"path\":\"" + dir + "/bench.xlsx\"}", threads);
    run("ndjson -> sqlite", nd, "",
        "{\"type\":\"sqlite\",\"path\":\"" + dir + "/bench.db\",\"mode\":\"replace\",\"pragmas\":{\"synchronous\":\"OFF\",\"journal_mode\":\"OFF\"}}",
        threads);
    return 0;
}
