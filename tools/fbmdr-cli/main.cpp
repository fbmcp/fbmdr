// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// fbmdr-cli: run a report from the command line.
//
//   fbmdr-cli --config report.json --input data.ndjson
//   cat data.ndjson | fbmdr-cli --config report.json --stdin
//   fbmdr-cli --config report.json --list-reporters
#include "fbmdr.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static void usage() {
    std::fprintf(stderr,
                 "usage: fbmdr-cli --config FILE (--input FILE | --stdin) [options]\n"
                 "\n"
                 "options:\n"
                 "  -c, --config FILE      report configuration (JSON)\n"
                 "  -i, --input FILE       input data file (JSON or NDJSON), memory mapped\n"
                 "      --stdin            read input from stdin (streaming)\n"
                 "  -p, --plugin FILE      load a reporter plugin library (repeatable)\n"
                 "      --license FILE     the fbmdr license file (default: FBMDR_LICENSE,\n"
                 "                         FBMDR_LICENSE_FILE, then fbmdr.lic)\n"
                 "      --list-reporters   print the reporter types the config can use\n"
                 "  -v, --verbose          info logging (-vv for debug)\n"
                 "  -q, --quiet            only errors\n"
                 "      --json-stats       print stats as JSON on stdout\n"
                 "      --version          print version and features\n");
}

static void print_stats(const fbmdr_stats &s, bool json) {
    double secs = (double)s.elapsed_ns / 1e9;
    double mbps = secs > 0 ? (double)s.bytes_in / 1e6 / secs : 0;
    double rps  = secs > 0 ? (double)s.rows_out / secs : 0;
    if (json) {
        std::printf("{\"bytes_in\":%llu,\"records_in\":%llu,\"rows_out\":%llu,\"rows_rejected\":%llu,\"batches\":%llu,"
                    "\"elapsed_s\":%.6f,\"mb_per_s\":%.1f,\"rows_per_s\":%.0f,\"peak_memory\":%llu,\"reporters\":[",
                    (unsigned long long)s.bytes_in, (unsigned long long)s.records_in, (unsigned long long)s.rows_out,
                    (unsigned long long)s.rows_rejected, (unsigned long long)s.batches, secs, mbps, rps,
                    (unsigned long long)s.peak_memory);
        for (uint32_t i = 0; i < s.num_reporters; ++i) {
            const fbmdr_reporter_result &r = s.reporters[i];
            std::printf("%s{\"name\":\"%s\",\"rows_written\":%llu,\"bytes_written\":%llu,\"requests\":%llu,\"failures\":%llu}",
                        i ? "," : "", r.type, (unsigned long long)r.stats.rows_written,
                        (unsigned long long)r.stats.bytes_written, (unsigned long long)r.stats.requests,
                        (unsigned long long)r.stats.failures);
        }
        std::printf("]}\n");
        return;
    }
    std::fprintf(stderr, "input      %.1f MB, %llu records\n", (double)s.bytes_in / 1e6, (unsigned long long)s.records_in);
    std::fprintf(stderr, "output     %llu rows in %llu batches (%llu rejected)\n", (unsigned long long)s.rows_out,
                 (unsigned long long)s.batches, (unsigned long long)s.rows_rejected);
    std::fprintf(stderr, "time       %.3f s  (%.1f MB/s, %.0f rows/s)\n", secs, mbps, rps);
    std::fprintf(stderr, "peak mem   %.1f MB (batches + buffers)\n", (double)s.peak_memory / 1e6);
    for (uint32_t i = 0; i < s.num_reporters; ++i) {
        const fbmdr_reporter_result &r = s.reporters[i];
        std::fprintf(stderr, "reporter   %-12s %llu rows, %.1f MB", r.type, (unsigned long long)r.stats.rows_written,
                     (double)r.stats.bytes_written / 1e6);
        if (r.stats.requests) std::fprintf(stderr, ", %llu requests", (unsigned long long)r.stats.requests);
        if (r.stats.failures) std::fprintf(stderr, ", %llu failures", (unsigned long long)r.stats.failures);
        std::fprintf(stderr, "\n");
    }
}

int main(int argc, char **argv) {
    std::string              config, input, license;
    std::vector<std::string> plugins;
    bool                     use_stdin = false, list = false, json_stats = false;
    int                      verbose   = 0;
    bool                     quiet     = false;
    for (int i = 1; i < argc; ++i) {
        std::string a    = argv[i];
        auto        next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "-c" || a == "--config") config = next();
        else if (a == "-i" || a == "--input") input = next();
        else if (a == "--stdin") use_stdin = true;
        else if (a == "-p" || a == "--plugin") plugins.push_back(next());
        else if (a == "--license") license = next();
        else if (a == "--list-reporters") list = true;
        else if (a == "-v" || a == "--verbose") ++verbose;
        else if (a == "-vv") verbose += 2;
        else if (a == "-q" || a == "--quiet") quiet = true;
        else if (a == "--json-stats") json_stats = true;
        else if (a == "--version") {
            std::printf("fbmdr %s (%s)\n", fbmdr_version(), fbmdr_features());
            return 0;
        } else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            usage();
            return 2;
        }
    }
    if (config.empty() || (!list && input.empty() && !use_stdin)) {
        usage();
        return 2;
    }
    fbmdr_set_log_level(quiet ? FBMDR_LOG_ERROR : verbose >= 2 ? FBMDR_LOG_DEBUG : verbose ? FBMDR_LOG_INFO : FBMDR_LOG_WARN);

    fbmdr_ctx *ctx = nullptr;
    if (fbmdr_ctx_create_from_config_file(config.c_str(), &ctx) != FBMDR_OK) {
        std::fprintf(stderr, "error: %s\n", fbmdr_last_error(nullptr));
        return 1;
    }
    if (!license.empty() && fbmdr_ctx_set_license(ctx, license.c_str(), nullptr) != FBMDR_OK) {
        std::fprintf(stderr, "error: %s\n", fbmdr_last_error(ctx));
        fbmdr_ctx_free(ctx);
        return 1;
    }
    for (const auto &p : plugins) {
        if (fbmdr_load_plugin(ctx, p.c_str()) != FBMDR_OK) {
            std::fprintf(stderr, "error: %s\n", fbmdr_last_error(ctx));
            fbmdr_ctx_free(ctx);
            return 1;
        }
    }
    if (list) {
        for (size_t i = 0; i < fbmdr_reporter_count(ctx); ++i) std::printf("%s\n", fbmdr_reporter_name(ctx, i));
        fbmdr_ctx_free(ctx);
        return 0;
    }

    fbmdr_stats  st;
    fbmdr_status rc;
    if (use_stdin) {
        fbmdr_stream *s = nullptr;
        rc              = fbmdr_stream_open(ctx, &s);
        if (rc == FBMDR_OK) {
            std::vector<char> buf(1 << 20);
            size_t            n;
            while ((n = std::fread(buf.data(), 1, buf.size(), stdin)) > 0) {
                if (fbmdr_stream_feed(s, buf.data(), n) != FBMDR_OK) break;
            }
            rc = fbmdr_stream_close(s, &st);
        }
    } else {
        rc = fbmdr_report_file(ctx, input.c_str(), &st);
    }
    if (rc != FBMDR_OK) {
        std::fprintf(stderr, "error: %s (%s)\n", fbmdr_last_error(ctx), fbmdr_status_str(rc));
        fbmdr_ctx_free(ctx);
        return 1;
    }
    if (!quiet || json_stats) print_stats(st, json_stats);
    fbmdr_ctx_free(ctx);
    return 0;
}
