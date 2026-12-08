// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Unit tests: numbers, SIMD kernels, stage 1, arena, thread pool, encoders.
#include "test.h"

#include "core/memory.h"
#include "core/numbers.h"
#include "core/simd.h"
#include "core/threads.h"
#include "encode/encode.h"
#include "encode/template.h"
#include "encode/zip_writer.h"
#include "json/stage1.h"

#include <miniz.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <random>

using namespace fbmdr;

TEST(parse_numbers) {
    int64_t i;
    CHECK(parse_int64("0", 1, &i) && i == 0);
    CHECK(parse_int64("-42", 3, &i) && i == -42);
    CHECK(parse_int64("9223372036854775807", 19, &i) && i == INT64_MAX);
    CHECK(parse_int64("-9223372036854775808", 20, &i) && i == INT64_MIN);
    CHECK(!parse_int64("9223372036854775808", 19, &i));
    CHECK(parse_int64("12.0", 4, &i) && i == 12);
    CHECK(parse_int64("1e3", 3, &i) && i == 1000);
    CHECK(!parse_int64("1.5", 3, &i));
    CHECK(!parse_int64("abc", 3, &i));
    double d;
    CHECK(parse_double("3.25", 4, &d) && d == 3.25);
    CHECK(parse_double("-0.1", 4, &d) && d == -0.1);
    CHECK(parse_double("1e-300", 6, &d) && d == 1e-300);
    CHECK(parse_double("123456789012345678901234567890", 30, &d) && d == 123456789012345678901234567890.0);
    CHECK(parse_double("2.2250738585072014e-308", 23, &d) && d == 2.2250738585072014e-308);
    CHECK(!parse_double("1.", 2, &d));
    CHECK(!parse_double("--1", 3, &d));
    // Round trip: shortest output parses back exactly.
    std::mt19937_64 rng(7);
    for (int k = 0; k < 20000; ++k) {
        uint64_t bits = rng();
        double   v;
        std::memcpy(&v, &bits, 8);
        if (!std::isfinite(v)) continue;
        char   buf[40];
        size_t n = write_double(buf, v);
        double back;
        CHECK(parse_double(buf, n, &back) && back == v);
    }
}

TEST(iso8601) {
    int64_t us;
    CHECK(parse_iso8601("1970-01-01T00:00:00Z", 20, &us) && us == 0);
    CHECK(parse_iso8601("2026-01-01", 10, &us) && us == 1767225600ll * 1000000);
    CHECK(parse_iso8601("2026-01-01T01:02:03.5+01:00", 27, &us) && us == (1767225600ll + 2 * 60 + 3) * 1000000 + 500000);
    CHECK(parse_iso8601("2026-01-01 00:00:00", 19, &us) && us == 1767225600ll * 1000000);
    CHECK(!parse_iso8601("2026-13-01", 10, &us));
    CHECK(!parse_iso8601("not a date", 10, &us));
    char   buf[40];
    size_t n = write_iso8601(buf, 1767225600ll * 1000000 + 123456);
    CHECK_EQ(std::string(buf, n), std::string("2026-01-01T00:00:00.123456Z"));
    n = write_iso8601(buf, -1);
    CHECK_EQ(std::string(buf, n), std::string("1969-12-31T23:59:59.999999Z"));
    for (int64_t days = -800000; days < 800000; days += 997) {
        int64_t  y;
        unsigned m, d;
        civil_from_days(days, &y, &m, &d);
        CHECK_EQ(days_from_civil(y, m, d), days);
    }
}

TEST(simd_find_any_matches_scalar) {
    std::mt19937 rng(1);
    const char   alphabet[] = "abc\"\\{}[],:\n\x01 xyz";
    for (int iter = 0; iter < 3000; ++iter) {
        std::string s(rng() % 200, 'a');
        for (char &c : s) c = alphabet[rng() % (sizeof(alphabet) - 1)];
        const char *b = s.data(), *e = s.data() + s.size();
        for (size_t start = 0; start < s.size(); start += 7) {
            CHECK(simd::find_quote_or_escape(b + start, e) == simd::find_any_scalar<false>(b + start, e, '"', '\\', '"', '"', '"', '"'));
            CHECK(simd::find_json_escape(b + start, e) == simd::find_any_scalar<true>(b + start, e, '"', '\\', '"', '"', '"', '"'));
            CHECK(simd::find_structural(b + start, e) == simd::find_any_scalar<false>(b + start, e, '"', '{', '}', '[', ']', ','));
            CHECK(simd::find_csv_special(b + start, e, ',', '"') == simd::find_any_scalar<false>(b + start, e, ',', '"', '\n', '\r', ',', ','));
        }
    }
}

// Scalar reference for stage 1: structural characters outside strings.
static uint64_t ref_structural(const char *p, bool *in_str, bool *esc) {
    uint64_t m = 0;
    for (int i = 0; i < 64; ++i) {
        char c = p[i];
        if (*esc) {
            *esc = false;
            continue;
        }
        if (*in_str) {
            if (c == '\\') *esc = true;
            else if (c == '"') *in_str = false;
            continue;
        }
        if (c == '"') *in_str = true;
        else if (c == '{' || c == '}' || c == '[' || c == ']' || c == ',') m |= 1ull << i;
    }
    return m;
}

TEST(stage1_escape_detection) {
    // Brute force: a character is escaped when it follows an odd run of
    // backslashes (carried across 64-byte blocks).
    std::mt19937_64 rng(5);
    for (int it = 0; it < 50000; ++it) {
        bool     esc  = false;
        uint64_t prev = 0;
        for (int blk = 0; blk < 4; ++blk) {
            uint64_t b = rng();
            if (it % 3 == 1) b &= rng();
            if (it % 3 == 2) b |= rng();
            uint64_t want = 0;
            for (int i = 0; i < 64; ++i) {
                if (esc) want |= 1ull << i, esc = false;
                else if ((b >> i) & 1) esc = true;
            }
            CHECK_EQ(stage1::find_escaped(b, &prev), want);
        }
    }
}

TEST(stage1_matches_scalar) {
    // Random JSON-like text: backslashes only appear inside strings, as in
    // valid JSON.
    std::mt19937 rng(3);
    const char   outside[] = "{}[],:x1 \n";
    const char   inside[]  = "ab{}[],\\";
    for (int iter = 0; iter < 5000; ++iter) {
        std::string s;
        size_t      len = 64 * (1 + rng() % 4);
        while (s.size() < len) {
            if (rng() % 4 == 0) {
                s.push_back('"');
                int n = (int)(rng() % 12);
                for (int k = 0; k < n; ++k) {
                    char c = inside[rng() % (sizeof(inside) - 1)];
                    if (c == '\\') {
                        s.push_back('\\');
                        s.push_back("\"\\n{"[rng() % 4]);
                    } else {
                        s.push_back(c);
                    }
                }
                s.push_back('"');
            } else {
                char c = outside[rng() % (sizeof(outside) - 1)];
                if (c != '\\') s.push_back(c);
            }
        }
        s.resize(len, ' ');
        bool     in_str = false, esc = false;
        uint64_t prev_in = 0, prev_esc = 0;
        for (size_t off = 0; off < s.size(); off += 64) {
            stage1::Masks m       = stage1::classify(s.data() + off);
            uint64_t      escaped = stage1::find_escaped(m.backslash, &prev_esc);
            uint64_t      in      = stage1::prefix_xor(m.quote & ~escaped) ^ prev_in;
            prev_in               = (uint64_t)((int64_t)in >> 63);
            CHECK_EQ(m.structural & ~in, ref_structural(s.data() + off, &in_str, &esc));
        }
    }
}

TEST(arena_and_buf) {
    Arena a(1024);
    std::vector<char *> ptrs;
    for (int i = 0; i < 1000; ++i) {
        char *p = (char *)a.alloc(100, 16);
        CHECK(((uintptr_t)p & 15) == 0);
        std::memset(p, i & 0xff, 100);
        ptrs.push_back(p);
    }
    for (int i = 0; i < 1000; ++i) CHECK((unsigned char)ptrs[i][99] == (unsigned char)(i & 0xff));
    size_t cap = a.capacity();
    a.reset();
    CHECK_EQ(a.capacity(), cap); // merged, not freed
    Buf b;
    for (int i = 0; i < 100000; ++i) b.push((char)('a' + i % 26));
    CHECK_EQ(b.size(), (size_t)100000);
    CHECK(b.data()[25] == 'z');
}

TEST(thread_pool_parallel_for) {
    ThreadPool            pool(4);
    std::atomic<uint64_t> sum{0};
    pool.parallel_for(100000, 100, [&](uint64_t b, uint64_t e, unsigned) {
        uint64_t s = 0;
        for (uint64_t i = b; i < e; ++i) s += i;
        sum += s;
    });
    CHECK_EQ(sum.load(), (uint64_t)100000 * 99999 / 2);
    // Nested use from a pool task must not deadlock.
    WaitGroup wg;
    wg.add(1);
    std::atomic<uint64_t> n{0};
    pool.submit([&] {
        pool.parallel_for(1000, 1, [&](uint64_t b, uint64_t e, unsigned) { n += e - b; });
        wg.done();
    });
    wg.wait();
    CHECK_EQ(n.load(), (uint64_t)1000);
}

static fbmdr_batch make_batch(std::vector<fbmdr_column> &cols, uint64_t rows) {
    fbmdr_batch b{};
    b.struct_size = sizeof(b);
    b.num_columns = (uint32_t)cols.size();
    b.num_rows    = rows;
    b.columns     = cols.data();
    return b;
}

TEST(csv_escapes_formulas) {
    CsvOptions o;
    auto field = [&](const char *s) {
        Buf b;
        csv_append_field(b, s, std::strlen(s), o);
        return std::string(b.data(), b.size());
    };
    CHECK_EQ(field("=HYPERLINK(\"http://x\")"), std::string("\"'=HYPERLINK(\"\"http://x\"\")\""));
    CHECK_EQ(field("+1"), std::string("'+1"));
    CHECK_EQ(field("-2"), std::string("'-2"));
    CHECK_EQ(field("@SUM(A1)"), std::string("'@SUM(A1)"));
    CHECK_EQ(field("\tx"), std::string("'\tx"));
    CHECK_EQ(field("plain"), std::string("plain"));
    CHECK_EQ(field(""), std::string(""));
    o.quote_all = true;
    CHECK_EQ(field("=1+1"), std::string("\"'=1+1\""));
}

TEST(encoders) {
    int64_t   ids[2]   = {1, -2};
    double    amt[2]   = {1.5, NAN};
    fbmdr_str names[2] = {{"a,\"b\"", 5}, {"line\nbreak", 10}};
    uint8_t   valid[1] = {0x1};
    uint8_t   flags[2] = {1, 0};
    int64_t   ts[2]    = {0, 1767225600ll * 1000000};
    std::vector<fbmdr_column> cols = {
        {"id", FBMDR_TYPE_INT64, ids, nullptr},
        {"amount", FBMDR_TYPE_FLOAT64, amt, nullptr},
        {"name", FBMDR_TYPE_STRING, names, nullptr},
        {"flag", FBMDR_TYPE_BOOL, flags, valid},
        {"ts", FBMDR_TYPE_TIMESTAMP, ts, nullptr},
    };
    fbmdr_batch b = make_batch(cols, 2);
    RowSel      sel;
    sel.begin = 0, sel.end = 2;

    Buf        csv;
    CsvOptions o;
    csv_encode_header(cols.data(), (uint32_t)cols.size(), o, csv);
    csv_encode_rows(&b, sel, o, csv);
    CHECK_EQ(std::string(csv.data(), csv.size()),
             std::string("id,amount,name,flag,ts\n1,1.5,\"a,\"\"b\"\"\",true,1970-01-01T00:00:00Z\n"
                         "-2,nan,\"line\nbreak\",,2026-01-01T00:00:00Z\n"));

    Buf         js;
    JsonEncoder je(&b);
    je.encode_rows(&b, sel, "\n", js);
    CHECK_EQ(std::string(js.data(), js.size()),
             std::string("{\"id\":1,\"amount\":1.5,\"name\":\"a,\\\"b\\\"\",\"flag\":true,\"ts\":\"1970-01-01T00:00:00Z\"}\n"
                         "{\"id\":-2,\"amount\":null,\"name\":\"line\\nbreak\",\"flag\":null,\"ts\":\"2026-01-01T00:00:00Z\"}"));

    Buf x;
    append_xml_text(x, "<a & \"b\">\x01", 11);
    CHECK_EQ(std::string(x.data(), x.size()), std::string("&lt;a &amp; &quot;b&quot;&gt;"));

    Buf u;
    append_url_encoded(u, "a b/ü", 6);
    CHECK_EQ(std::string(u.data(), u.size()), std::string("a%20b%2F%C3%BC"));

    fbmdr_field fields[2] = {{"id", FBMDR_TYPE_INT64}, {"name", FBMDR_TYPE_STRING}};
    Template    t         = Template::compile("/x/{{name|url}}?n={{row_count}}&id={{id}}", fields, 2, TplEscape::Url);
    std::vector<fbmdr_column> two = {cols[0], cols[2]};
    fbmdr_batch               b2  = make_batch(two, 2);
    TplContext                c;
    c.batch     = &b2;
    c.row       = 0;
    c.row_count = 5;
    CHECK_EQ(t.render_string(c), std::string("/x/a%2C%22b%22?n=5&id=1"));
    bool threw = false;
    try {
        Template::compile("{{nope}}", fields, 2, TplEscape::Raw);
    } catch (const Error &) {
        threw = true;
    }
    CHECK(threw);
}

TEST(crc_and_parallel_deflate) {
    std::string a(300000, 'x'), b;
    for (int i = 0; i < 200000; ++i) b.push_back((char)('a' + (i * 7) % 26));
    uint32_t ca = crc32_update(0, a.data(), a.size()), cb = crc32_update(0, b.data(), b.size());
    std::string ab = a + b;
    CHECK_EQ(crc32_combine(ca, cb, b.size()), crc32_update(0, ab.data(), ab.size()));
    CHECK_EQ(crc32_update(0, ab.data(), ab.size()), (uint32_t)mz_crc32(0, (const unsigned char *)ab.data(), ab.size()));
    // Sync-flushed slices concatenate into one valid deflate stream.
    Deflater d(1);
    Buf      z1, z2;
    d.compress(a.data(), a.size(), false, z1);
    d.compress(b.data(), b.size(), true, z2);
    std::string z(z1.data(), z1.size());
    z.append(z2.data(), z2.size());
    size_t out_len = 0;
    void  *out     = tinfl_decompress_mem_to_heap(z.data(), z.size(), &out_len, 0);
    CHECK(out != nullptr);
    CHECK_EQ(out_len, ab.size());
    CHECK(out && std::memcmp(out, ab.data(), ab.size()) == 0);
    mz_free(out);
}

int main(int argc, char **argv) { return t::run_all(argc, argv); }
