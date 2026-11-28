// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// End-to-end tests through the public C API (links the shared core library).
#include "test.h"

#include "fbmdr.h"

#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

static std::string tmp(const std::string &name) { return std::string(FBMDR_TEST_TMP) + "/" + name; }

static std::string slurp(const std::string &path) {
    std::ifstream      in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void spit(const std::string &path, const std::string &data) {
    std::ofstream out(path, std::ios::binary);
    out << data;
}

// N records as NDJSON and as {"data":{"items":[...]}}.
static void make_data(int n, std::string *ndjson, std::string *json) {
    std::ostringstream nd, js;
    js << "{\"meta\":{\"note\":\"ignore [me], {please}\"},\"data\":{\"items\":[\n";
    for (int i = 0; i < n; ++i) {
        std::ostringstream r;
        r << "{\"id\":" << i << ",\"user\":{\"name\":\"u\\\"" << i << "\\u00e9\"},\"amount\":" << (i % 100) * 0.5
          << ",\"ts\":\"2026-01-0" << (1 + i % 9) << "T10:00:00Z\",\"tags\":[" << i % 3 << "],\"maybe\":"
          << (i % 5 == 0 ? "null" : "\"m\"") << "}";
        nd << r.str() << (i % 7 == 0 ? "\r\n" : "\n");
        js << (i ? ",\n" : "") << r.str();
    }
    js << "\n]}}";
    *ndjson = nd.str();
    *json   = js.str();
}

static std::string config(const std::string &records, const std::string &reporters, const std::string &runtime = "") {
    return "{\"runtime\":{" + (runtime.empty() ? std::string("\"threads\":4") : runtime) + "}," +
           "\"input\":{\"records\":\"" + records +
           "\",\"fields\":["
           "{\"name\":\"id\",\"type\":\"int64\"},"
           "{\"name\":\"name\",\"path\":\"$.user.name\"},"
           "{\"name\":\"amount\",\"type\":\"float64\"},"
           "{\"name\":\"ts\",\"type\":\"timestamp\"},"
           "{\"name\":\"tags\",\"type\":\"json\"},"
           "{\"name\":\"maybe\"}]},"
           "\"reporters\":[" + reporters + "]}";
}

static fbmdr_ctx *make_ctx(const std::string &cfg) {
    fbmdr_ctx *ctx = nullptr;
    fbmdr_status st = fbmdr_ctx_create_from_config(cfg.data(), cfg.size(), &ctx);
    if (st != FBMDR_OK) std::fprintf(stderr, "    config error: %s\n", fbmdr_last_error(nullptr));
    return ctx;
}

TEST(all_input_paths_give_identical_output) {
    std::string nd, js;
    make_data(5000, &nd, &js);
    spit(tmp("in.ndjson"), nd);
    spit(tmp("in.json"), js);

    // Small chunks and batches force many parallel chunks and reordering.
    const std::string rt = "\"threads\":8,\"batch_rows\":97,\"chunk_kb\":4";
    struct Case {
        std::string name, records;
        int         kind; // 0 file, 1 buffer, 2 stream
        bool        json;
    } cases[] = {
        {"nd_file", "", 0, false},       {"nd_buf", "", 1, false},       {"nd_stream", "", 2, false},
        {"js_file", "$.data.items[*]", 0, true}, {"js_buf", "$.data.items[*]", 1, true}, {"js_stream", "$.data.items[*]", 2, true},
    };
    std::string reference;
    for (const Case &c : cases) {
        std::string out = tmp("out_" + c.name + ".csv");
        fbmdr_ctx  *ctx = make_ctx(config(c.records, "{\"type\":\"csv\",\"path\":\"" + out + "\"}", rt));
        CHECK(ctx != nullptr);
        if (!ctx) continue;
        const std::string &data = c.json ? js : nd;
        fbmdr_stats        st;
        fbmdr_status       rc;
        if (c.kind == 0) {
            rc = fbmdr_report_file(ctx, tmp(c.json ? "in.json" : "in.ndjson").c_str(), &st);
        } else if (c.kind == 1) {
            rc = fbmdr_report_buffer(ctx, data.data(), data.size(), &st);
        } else {
            fbmdr_stream *s = nullptr;
            CHECK_EQ(fbmdr_stream_open(ctx, &s), FBMDR_OK);
            std::mt19937 rng(42);
            size_t       pos = 0;
            while (pos < data.size()) {
                size_t n = std::min<size_t>(1 + rng() % 5000, data.size() - pos);
                fbmdr_stream_feed(s, data.data() + pos, n);
                pos += n;
            }
            rc = fbmdr_stream_close(s, &st);
        }
        if (rc != FBMDR_OK) std::fprintf(stderr, "    %s: %s\n", c.name.c_str(), fbmdr_last_error(ctx));
        CHECK_EQ(rc, FBMDR_OK);
        CHECK_EQ(st.rows_out, (uint64_t)5000);
        CHECK_EQ(st.rows_rejected, (uint64_t)0);
        std::string got = slurp(out);
        if (reference.empty()) reference = got;
        else CHECK(got == reference);
        fbmdr_ctx_free(ctx);
    }
    // Spot check content.
    CHECK(reference.find("id,name,amount,ts,tags,maybe\n0,u\"0\xc3\xa9,0,2026-01-01T10:00:00Z,[0],\n") == 0 ||
          reference.find("id,name,amount,ts,tags,maybe\n0,\"u\"\"0\xc3\xa9\",0,2026-01-01T10:00:00Z,[0],\n") == 0);
}

// ---- a reporter implemented by the host application in plain C style

struct HostCounter {
    std::atomic<uint64_t> rows{0}, batches{0};
    bool                  ordered = true;
    uint64_t              next    = 0;
    int                   sleep_ms = 0;
};

static fbmdr_status hc_create(const fbmdr_reporter_init *init, void **state) {
    *state = init->user_data;
    return FBMDR_OK;
}
static fbmdr_status hc_write(void *state, const fbmdr_batch *b) {
    auto *h = (HostCounter *)state;
    if (b->first_row != h->next) h->ordered = false;
    h->next += b->num_rows;
    h->rows += b->num_rows;
    h->batches++;
    if (h->sleep_ms) std::this_thread::sleep_for(std::chrono::milliseconds(h->sleep_ms));
    return FBMDR_OK;
}
static fbmdr_status hc_flush(void *) { return FBMDR_OK; }
static fbmdr_status hc_close(void *state, fbmdr_reporter_stats *st) {
    st->rows_written = ((HostCounter *)state)->rows;
    return FBMDR_OK;
}
static void hc_destroy(void *) {}

static fbmdr_reporter_vtable host_vtable(HostCounter *h) {
    fbmdr_reporter_vtable vt{};
    vt.abi_version = FBMDR_REPORTER_ABI_VERSION;
    vt.struct_size = sizeof(vt);
    vt.name        = "host_counter";
    vt.user_data   = h;
    vt.create      = hc_create;
    vt.write_batch = hc_write;
    vt.flush       = hc_flush;
    vt.close       = hc_close;
    vt.destroy     = hc_destroy;
    return vt;
}

TEST(host_registered_reporter_and_fan_out) {
    std::string nd, js;
    make_data(20000, &nd, &js);
    HostCounter           h;
    fbmdr_reporter_vtable vt  = host_vtable(&h);
    std::string           db  = tmp("fan.db");
    std::remove(db.c_str());
    fbmdr_ctx *ctx = make_ctx(config("", "{\"type\":\"host_counter\"},{\"type\":\"null\"},{\"type\":\"sqlite\",\"path\":\"" + db +
                                             "\",\"mode\":\"replace\"},{\"type\":\"json\",\"path\":\"" + tmp("fan.ndjson") + "\"}",
                                     "\"threads\":6,\"batch_rows\":500,\"chunk_kb\":16"));
    CHECK(ctx != nullptr);
    // Registered after context creation: resolved when the report starts.
    CHECK_EQ(fbmdr_register_reporter(ctx, &vt), FBMDR_OK);
    fbmdr_stats st;
    CHECK_EQ(fbmdr_report_buffer(ctx, nd.data(), nd.size(), &st), FBMDR_OK);
    CHECK_EQ(h.rows.load(), (uint64_t)20000);
    CHECK(h.ordered);
    CHECK_EQ(st.num_reporters, 4u);
    for (uint32_t i = 0; i < st.num_reporters; ++i) CHECK_EQ(st.reporters[i].stats.rows_written, (uint64_t)20000);

    sqlite3 *s = nullptr;
    CHECK_EQ(sqlite3_open(db.c_str(), &s), SQLITE_OK);
    sqlite3_stmt *q = nullptr;
    sqlite3_prepare_v2(s, "select count(*), sum(id), sum(maybe is null), min(ts) from report", -1, &q, nullptr);
    CHECK_EQ(sqlite3_step(q), SQLITE_ROW);
    CHECK_EQ(sqlite3_column_int64(q, 0), (sqlite3_int64)20000);
    CHECK_EQ(sqlite3_column_int64(q, 1), (sqlite3_int64)20000 * 19999 / 2);
    CHECK_EQ(sqlite3_column_int64(q, 2), (sqlite3_int64)4000);
    CHECK_EQ(std::string((const char *)sqlite3_column_text(q, 3)), std::string("2026-01-01T10:00:00Z"));
    sqlite3_finalize(q);
    sqlite3_close(s);

    // Same rows in the NDJSON output.
    std::string out   = slurp(tmp("fan.ndjson"));
    size_t      lines = (size_t)std::count(out.begin(), out.end(), '\n');
    CHECK_EQ(lines, (size_t)20000);
    fbmdr_ctx_free(ctx);
}

TEST(row_error_policies) {
    std::string data = "{\"id\":1}\n{\"id\":\"bad\"}\n{\"id\":3}\nnot json\n{\"id\":5}\n";
    {
        fbmdr_ctx  *ctx = make_ctx(config("", "{\"type\":\"null\"}", "\"on_row_error\":\"skip\",\"max_error_logs\":0"));
        fbmdr_stats st;
        CHECK_EQ(fbmdr_report_buffer(ctx, data.data(), data.size(), &st), FBMDR_OK);
        CHECK_EQ(st.rows_out, (uint64_t)3);
        CHECK_EQ(st.rows_rejected, (uint64_t)2);
        fbmdr_ctx_free(ctx);
    }
    {
        fbmdr_ctx  *ctx = make_ctx(config("", "{\"type\":\"null\"}", "\"on_row_error\":\"null\",\"max_error_logs\":0"));
        fbmdr_stats st;
        CHECK_EQ(fbmdr_report_buffer(ctx, data.data(), data.size(), &st), FBMDR_OK);
        CHECK_EQ(st.rows_out, (uint64_t)4); // bad id -> null; malformed line still rejected
        fbmdr_ctx_free(ctx);
    }
    {
        fbmdr_ctx *ctx = make_ctx(config("", "{\"type\":\"null\"}", "\"on_row_error\":\"fail\""));
        CHECK_EQ(fbmdr_report_buffer(ctx, data.data(), data.size(), nullptr), FBMDR_ERR_TYPE);
        CHECK(std::strstr(fbmdr_last_error(ctx), "record at byte 9") != nullptr);
        fbmdr_ctx_free(ctx);
    }
}

TEST(config_and_reporter_errors) {
    fbmdr_ctx  *ctx = nullptr;
    const char *bad = "{\"input\":{\"fields\":[]},\"reporters\":[]}";
    CHECK_EQ(fbmdr_ctx_create_from_config(bad, std::strlen(bad), &ctx), FBMDR_ERR_CONFIG);
    CHECK(ctx == nullptr);
    CHECK(std::strstr(fbmdr_last_error(nullptr), "input.fields") != nullptr);
    const char *syntax = "{\"input\": {";
    CHECK_EQ(fbmdr_ctx_create_from_config(syntax, std::strlen(syntax), &ctx), FBMDR_ERR_CONFIG);
    CHECK(std::strstr(fbmdr_last_error(nullptr), "line 1") != nullptr);

    ctx = make_ctx(config("", "{\"type\":\"does_not_exist\"}"));
    CHECK_EQ(fbmdr_report_buffer(ctx, "{}", 2, nullptr), FBMDR_ERR_NOT_FOUND);
    CHECK(std::strstr(fbmdr_last_error(ctx), "known: ") != nullptr);
    fbmdr_ctx_free(ctx);

    ctx = make_ctx(config("", "{\"type\":\"csv\"}")); // missing path
    CHECK_EQ(fbmdr_report_buffer(ctx, "{}", 2, nullptr), FBMDR_ERR_CONFIG);
    CHECK(std::strstr(fbmdr_last_error(ctx), "path") != nullptr);
    fbmdr_ctx_free(ctx);

    ctx = make_ctx(config("$.items[*]", "{\"type\":\"null\"}"));
    const char *trunc = "{\"items\":[{\"id\":1},{\"id\":";
    CHECK_EQ(fbmdr_report_buffer(ctx, trunc, std::strlen(trunc), nullptr), FBMDR_ERR_PARSE);
    fbmdr_ctx_free(ctx);
}

TEST(plugins) {
    fbmdr_ctx *ctx = make_ctx(config("", "{\"type\":\"test_counter\",\"plugin\":\"" FBMDR_GOOD_PLUGIN "\",\"out\":\"" +
                                         tmp("counter.txt") + "\"}"));
    std::string nd, js;
    make_data(3000, &nd, &js);
    CHECK_EQ(fbmdr_report_buffer(ctx, nd.data(), nd.size(), nullptr), FBMDR_OK);
    std::istringstream in(slurp(tmp("counter.txt")));
    uint64_t           rows = 0, batches = 0;
    long long          sum  = 0;
    int                ordered = 0;
    in >> rows >> batches >> sum >> ordered;
    CHECK_EQ(rows, (uint64_t)3000);
    CHECK(batches >= 1);
    CHECK_EQ(sum, 3000ll * 2999 / 2);
    CHECK_EQ(ordered, 1);
    bool found = false;
    for (size_t i = 0; i < fbmdr_reporter_count(ctx); ++i)
        if (std::string(fbmdr_reporter_name(ctx, i)) == "test_thrower") found = true;
    CHECK(found);
    fbmdr_ctx_free(ctx);

    ctx = make_ctx(config("", "{\"type\":\"test_thrower\",\"plugin\":\"" FBMDR_GOOD_PLUGIN "\"}"));
    CHECK_EQ(fbmdr_report_buffer(ctx, "{}", 2, nullptr), FBMDR_ERR_REPORTER);
    CHECK(std::strstr(fbmdr_last_error(ctx), "refusing to open") != nullptr);
    fbmdr_ctx_free(ctx);

    ctx = make_ctx(config("", "{\"type\":\"test_thrower\",\"when\":\"write\",\"plugin\":\"" FBMDR_GOOD_PLUGIN "\"}"));
    CHECK_EQ(fbmdr_report_buffer(ctx, nd.data(), nd.size(), nullptr), FBMDR_ERR_REPORTER);
    CHECK(std::strstr(fbmdr_last_error(ctx), "refusing to write") != nullptr);
    fbmdr_ctx_free(ctx);

    ctx = make_ctx(config("", "{\"type\":\"null\"}"));
    CHECK_EQ(fbmdr_load_plugin(ctx, FBMDR_BAD_ABI_PLUGIN), FBMDR_ERR_ABI);
    CHECK(std::strstr(fbmdr_last_error(ctx), "ABI version 999") != nullptr);
    CHECK_EQ(fbmdr_load_plugin(ctx, FBMDR_NO_INIT_PLUGIN), FBMDR_ERR_ABI);
    CHECK(std::strstr(fbmdr_last_error(ctx), "does not export") != nullptr);
    CHECK_EQ(fbmdr_load_plugin(ctx, "/no/such/plugin.dylib"), FBMDR_ERR_NOT_FOUND);
    fbmdr_reporter_vtable bad{};
    bad.abi_version = FBMDR_REPORTER_ABI_VERSION;
    bad.struct_size = sizeof(bad);
    bad.name        = "incomplete";
    CHECK_EQ(fbmdr_register_reporter(ctx, &bad), FBMDR_ERR_INVALID_ARG);
    fbmdr_ctx_free(ctx);
}

TEST(cancel) {
    std::string nd, js;
    make_data(20000, &nd, &js);
    HostCounter h;
    h.sleep_ms                = 20;
    fbmdr_reporter_vtable vt  = host_vtable(&h);
    fbmdr_ctx            *ctx = make_ctx(config("", "{\"type\":\"host_counter\"}", "\"batch_rows\":100,\"chunk_kb\":4"));
    fbmdr_register_reporter(ctx, &vt);
    std::thread killer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        fbmdr_cancel(ctx);
    });
    fbmdr_status st = fbmdr_report_buffer(ctx, nd.data(), nd.size(), nullptr);
    killer.join();
    CHECK_EQ(st, FBMDR_ERR_CANCELLED);
    CHECK(h.rows.load() < 20000);
    // The context is reusable after a cancelled run.
    h.sleep_ms = 0;
    h.next     = 0;
    h.rows     = 0;
    CHECK_EQ(fbmdr_report_buffer(ctx, nd.data(), nd.size(), nullptr), FBMDR_OK);
    CHECK_EQ(h.rows.load(), (uint64_t)20000);
    fbmdr_ctx_free(ctx);
}

// A reporter that keeps the previous batch alive and releases the last one
// only in close(). Regression test: finish() used to wait for all batches
// before calling close(), which deadlocked here.
struct Retainer {
    const fbmdr_host_api *host = nullptr;
    const fbmdr_batch    *held = nullptr;
    int64_t               sum  = 0;
};
static fbmdr_status rt_create(const fbmdr_reporter_init *init, void **state) {
    auto *r = (Retainer *)init->user_data;
    r->host = init->host;
    *state  = r;
    return FBMDR_OK;
}
static fbmdr_status rt_write(void *state, const fbmdr_batch *b) {
    auto *r = (Retainer *)state;
    r->host->batch_retain(b);
    if (r->held) {
        // Read the held batch after newer ones arrived: it must still be intact.
        for (uint64_t i = 0; i < r->held->num_rows; ++i) r->sum += fbmdr_column_int64(&r->held->columns[0], i);
        r->host->batch_release(r->held);
    }
    r->held = b;
    return FBMDR_OK;
}
static fbmdr_status rt_close(void *state, fbmdr_reporter_stats *) {
    auto *r = (Retainer *)state;
    if (r->held) {
        for (uint64_t i = 0; i < r->held->num_rows; ++i) r->sum += fbmdr_column_int64(&r->held->columns[0], i);
        r->host->batch_release(r->held);
        r->held = nullptr;
    }
    return FBMDR_OK;
}

TEST(retained_batches) {
    std::string nd, js;
    make_data(10000, &nd, &js);
    Retainer              r;
    fbmdr_reporter_vtable vt = host_vtable(nullptr);
    vt.name                  = "retainer";
    vt.caps                  = FBMDR_CAP_RETAINS_BATCHES;
    vt.user_data             = &r;
    vt.create                = rt_create;
    vt.write_batch           = rt_write;
    vt.close                 = rt_close;
    fbmdr_ctx *ctx = make_ctx(config("", "{\"type\":\"retainer\"},{\"type\":\"null\"}", "\"batch_rows\":300,\"chunk_kb\":8"));
    CHECK_EQ(fbmdr_register_reporter(ctx, &vt), FBMDR_OK);
    CHECK_EQ(fbmdr_report_buffer(ctx, nd.data(), nd.size(), nullptr), FBMDR_OK);
    CHECK_EQ(r.sum, (int64_t)10000 * 9999 / 2);
    fbmdr_ctx_free(ctx);
}

TEST(host_api_encoders) {
    const fbmdr_host_api *h = fbmdr_host();
    CHECK(h && h->abi_version == FBMDR_REPORTER_ABI_VERSION);
    int64_t      ids[2] = {7, 8};
    fbmdr_column col    = {"id", FBMDR_TYPE_INT64, ids, nullptr};
    fbmdr_batch  b{};
    b.struct_size = sizeof(b);
    b.num_columns = 1;
    b.num_rows    = 2;
    b.columns     = &col;
    fbmdr_buffer buf{};
    CHECK_EQ(h->encode_batch(&b, FBMDR_ENCODING_JSON_ARRAY, 0, 2, &buf), FBMDR_OK);
    CHECK_EQ(std::string(buf.data, buf.len), std::string("[{\"id\":7},{\"id\":8}]"));
    h->buffer_free(&buf);
    CHECK(buf.data == nullptr);
}

int main(int argc, char **argv) { return t::run_all(argc, argv); }
