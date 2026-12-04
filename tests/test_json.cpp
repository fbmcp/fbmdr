// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Unit tests: paths, DOM, navigation, element splitting, record mapping.
#include "test.h"

#include "batch.h"
#include "config.h"
#include "json/dom.h"
#include "json/mapper.h"
#include "json/path.h"
#include "json/splitter.h"

#include <cstring>
#include <random>

using namespace fbmdr;

static bool throws(const std::function<void()> &f) {
    try {
        f();
    } catch (const Error &) {
        return true;
    }
    return false;
}

TEST(paths) {
    auto p = parse_path("$.data.items[3]['odd key'][\"x\"]");
    CHECK_EQ(p.size(), (size_t)5);
    CHECK(p[0].kind == PathStep::Key && p[0].key == "data");
    CHECK(p[2].kind == PathStep::Index && p[2].index == 3);
    CHECK(p[3].key == "odd key" && p[4].key == "x");
    CHECK(parse_path("$").empty());
    CHECK_EQ(parse_path("user.name").size(), (size_t)2);
    CHECK(parse_path("$.items[*]").back().kind == PathStep::Wildcard);
    CHECK(throws([] { parse_path("$..x"); }));
    CHECK(throws([] { parse_path("$.a[x]"); }));
    CHECK_EQ(path_to_string(parse_path("$.a[1][*]")), std::string("$.a[1][*]"));
}

TEST(dom_and_env) {
#ifdef _WIN32
    _putenv_s("FBMDR_TEST_VAR", "hello");
#else
    setenv("FBMDR_TEST_VAR", "hello", 1);
#endif
    std::string j = R"({ // comment
        "a": [1, 2.5, "xé", true, null,],
        "b": {"c": "${env:FBMDR_TEST_VAR}-${env:FBMDR_NOPE:-dflt}"}
    })";
    Value v = parse_json(j.data(), j.size());
    substitute_env(v);
    CHECK(v.get("a")->items()[0].is_int());
    CHECK_EQ(v.get("a")->items()[1].as_double(), 2.5);
    CHECK_EQ(v.get("a")->items()[2].as_string(), std::string("x\xc3\xa9"));
    CHECK_EQ(v.find_path("b.c")->as_string(), std::string("hello-dflt"));
    CHECK(throws([] { parse_json("{\"a\":", 5); }));
}

TEST(navigate_records) {
    std::string doc = R"({"meta":{"x":[1,{"y":"]"}]},"data":{"items":[{"id":1},{"id":2}]}})";
    const char *body;
    auto        rp = RecordsPath::parse("$.data.items[*]");
    CHECK(navigate(rp, doc.data(), doc.data() + doc.size(), &body) == NavResult::FoundArray);
    CHECK(*body == '{');
    CHECK(navigate(RecordsPath::parse("$.nope[*]"), doc.data(), doc.data() + doc.size(), &body) == NavResult::NotFound);
    CHECK(navigate(rp, doc.data(), doc.data() + 20, &body) == NavResult::Incomplete);
    std::string arr = "  [1,2]";
    CHECK(navigate(RecordsPath::parse(""), arr.data(), arr.data() + arr.size(), &body) == NavResult::FoundArray);
    std::string obj = "{\"a\":1}";
    CHECK(navigate(RecordsPath::parse(""), obj.data(), obj.data() + obj.size(), &body) == NavResult::Whole);
    std::string nested = R"({"pages":[{"rows":[0]},{"rows":[7,8]}]})";
    CHECK(navigate(RecordsPath::parse("$.pages[1].rows[*]"), nested.data(), nested.data() + nested.size(), &body) == NavResult::FoundArray);
    CHECK(*body == '7');
    CHECK(throws([] { RecordsPath::parse("$.a[*].b[*]"); }));
    CHECK(throws([] { RecordsPath::parse("$.a"); }));
}

static std::vector<std::string> split_all(const std::string &arr_body) {
    std::vector<std::string> out;
    ElementScanner           sc;
    ScanStatus               st;
    sc.scan(arr_body.data(), arr_body.data() + arr_body.size(), [&](const char *b, const char *e) { out.emplace_back(b, e); }, &st);
    return out;
}

TEST(element_scanner) {
    auto v = split_all(R"( {"a":"x,]}"} , [1,[2]] ,"s\"]" ,  12, true ,null ] trailing)");
    CHECK_EQ(v.size(), (size_t)6);
    CHECK_EQ(v[0], std::string(R"({"a":"x,]}"})"));
    CHECK_EQ(v[1], std::string("[1,[2]]"));
    // Not a raw string: MSVC cannot stringize a raw string with \" inside a macro argument.
    CHECK_EQ(v[2], std::string("\"s\\\"]\""));
    CHECK_EQ(v[3], std::string("12"));
    CHECK(split_all(" ]").empty());

    // Feeding the same array in random pieces gives identical elements.
    std::string body;
    for (int i = 0; i < 2000; ++i) body += (i ? "," : "") + std::string("{\"id\":") + std::to_string(i) + ",\"s\":\"a\\\\\\\"b,}\"}";
    body += "]";
    std::vector<std::string> whole = split_all(body);
    CHECK_EQ(whole.size(), (size_t)2000);
    std::mt19937 rng(9);
    for (int trial = 0; trial < 20; ++trial) {
        std::vector<std::string> got;
        ElementScanner           sc;
        std::string              buf;
        size_t                   pos = 0;
        while (pos < body.size()) {
            size_t n = 1 + rng() % 300;
            buf.append(body, pos, n);
            pos += n;
            ScanStatus  st;
            const char *q = sc.scan(buf.data(), buf.data() + buf.size(), [&](const char *b, const char *e) { got.emplace_back(b, e); }, &st);
            CHECK(st != ScanStatus::Error);
            buf.erase(0, (size_t)(q - buf.data()));
        }
        CHECK(sc.done());
        CHECK(got == whole);
    }
}

struct MapFixture {
    Schema        schema;
    BatchPool     pool;
    Batch        *b = nullptr;
    explicit MapFixture(const char *fields_json) {
        Value v = parse_json(fields_json, std::strlen(fields_json));
        schema  = parse_schema(v);
        b       = pool.acquire(schema, 16);
    }
    ~MapFixture() { pool.recycle(b); }
    RecordMapper::Result map(RecordMapper &m, const std::string &rec, std::string *err = nullptr) {
        std::string e;
        return m.map(rec.data(), rec.data() + rec.size(), *b, err ? err : &e);
    }
};

TEST(mapper_types_and_paths) {
    MapFixture   fx(R"([
        {"name":"id","type":"int64"},
        {"name":"name","path":"$.user.name"},
        {"name":"city","path":"$.user.address.city","default":"n/a"},
        {"name":"first","path":"$.tags[0]"},
        {"name":"tags","type":"json"},
        {"name":"amount","type":"float64"},
        {"name":"ok","type":"bool"},
        {"name":"ts","type":"timestamp"},
        {"name":"n32","type":"int32"},
        {"name":"esc","path":"$['we\"ird']"}
    ])");
    RecordMapper m(fx.schema, RowErrorPolicy::Skip);
    std::string  rec = R"({"id": "17", "extra": {"deep": [1, {"x": "}"}]}, "user": {"name": "Jörg \"J\"", "address": null},
        "tags": ["a", "b"], "amount": 1e2, "ok": "yes", "ts": 1767225600, "n32": 5, "we\"ird": "w"})";
    CHECK(fx.map(m, rec) == RecordMapper::Ok);
    Batch &b = *fx.b;
    b.finish();
    CHECK_EQ(b.col<int64_t>(0)[0], (int64_t)17);
    fbmdr_str s = b.col<fbmdr_str>(1)[0];
    CHECK_EQ(std::string(s.ptr, s.len), std::string("J\xc3\xb6rg \"J\""));
    s = b.col<fbmdr_str>(2)[0];
    CHECK_EQ(std::string(s.ptr, s.len), std::string("n/a"));
    s = b.col<fbmdr_str>(3)[0];
    CHECK_EQ(std::string(s.ptr, s.len), std::string("a"));
    s = b.col<fbmdr_str>(4)[0];
    CHECK_EQ(std::string(s.ptr, s.len), std::string("[\"a\", \"b\"]"));
    CHECK_EQ(b.col<double>(5)[0], 100.0);
    CHECK_EQ((int)b.col<uint8_t>(6)[0], 1);
    CHECK_EQ(b.col<int64_t>(7)[0], (int64_t)1767225600 * 1000000);
    CHECK_EQ(b.col<int32_t>(8)[0], 5);
    s = b.col<fbmdr_str>(9)[0];
    CHECK_EQ(std::string(s.ptr, s.len), std::string("w"));
    CHECK(b.cols[0].validity == nullptr); // no nulls -> no bitmap
}

TEST(mapper_nulls_and_errors) {
    const char *fields = R"([{"name":"id","type":"int64","required":true},{"name":"v","type":"float64"}])";
    {
        MapFixture   fx(fields);
        RecordMapper m(fx.schema, RowErrorPolicy::Skip);
        CHECK(fx.map(m, R"({"id":1})") == RecordMapper::Ok);           // v missing -> null
        CHECK(fx.map(m, R"({"v":2})") == RecordMapper::RowError);       // id required
        CHECK(fx.map(m, R"({"id":"x"})") == RecordMapper::RowError);    // type error
        CHECK(fx.map(m, R"({"id":1,)") == RecordMapper::ParseError);    // malformed
        CHECK(fx.map(m, R"({"id":2} x)") == RecordMapper::ParseError);  // trailing data
        CHECK(fx.map(m, R"({"id":3,"v":null})") == RecordMapper::Ok);
        fx.b->finish();
        CHECK_EQ(fx.b->rows, (uint64_t)2);
        CHECK(fbmdr_column_is_null(&fx.b->cols[1], 0));
        CHECK(!fbmdr_column_is_null(&fx.b->cols[0], 1));
        CHECK_EQ(fx.b->col<int64_t>(0)[1], (int64_t)3);
    }
    {
        MapFixture   fx(fields);
        RecordMapper m(fx.schema, RowErrorPolicy::Null);
        CHECK(fx.map(m, R"({"id":"x","v":"bad"})") == RecordMapper::Ok);
        fx.b->finish();
        CHECK(fbmdr_column_is_null(&fx.b->cols[0], 0));
        CHECK(fbmdr_column_is_null(&fx.b->cols[1], 0));
    }
}

int main(int argc, char **argv) { return t::run_all(argc, argv); }
