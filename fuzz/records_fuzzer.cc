// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Fuzzes the input side: finding the records array, splitting it into elements and mapping each element into a
// row, with a schema that uses every field type, nested paths and array indexes. Rows come from parsed logs, so
// any byte sequence must end in Ok, RowError or ParseError.
#include "batch.h"
#include "json/dom.h"
#include "json/mapper.h"
#include "json/splitter.h"
#include "schema.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

using namespace fbmdr;

namespace {

const char kFields[] = R"([
  {"name":"id","type":"int64"},
  {"name":"n32","type":"int32"},
  {"name":"name","path":"$.user.name"},
  {"name":"city","path":"$.user.address.city","default":"n/a"},
  {"name":"first","path":"$.tags[0]"},
  {"name":"tags","type":"json"},
  {"name":"amount","type":"float64"},
  {"name":"ok","type":"bool"},
  {"name":"ts","type":"timestamp"},
  {"name":"esc","path":"$['we\"ird']"}
])";

struct State {
    Schema    schema;
    BatchPool pool;
    State() {
        Value v = parse_json(kFields, std::strlen(kFields));
        schema  = parse_schema(v);
    }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static State st;
    // A copy, so reads past the end are caught by AddressSanitizer.
    std::string     in(reinterpret_cast<const char *>(data), size);
    const char     *p   = in.data();
    const char     *end = p + in.size();
    Batch          *b   = st.pool.acquire(st.schema, 64);
    RecordMapper    m(st.schema, RowErrorPolicy::Skip);
    std::string     err;
    const char     *body = nullptr;
    NavResult       nav  = navigate(RecordsPath::parse("$.items[*]"), p, end, &body);
    if (nav == NavResult::FoundArray) {
        ElementScanner sc;
        ScanStatus     s;
        sc.scan(body, end, [&](const char *eb, const char *ee) {
            if (b->rows < 64) m.map(eb, ee, *b, &err);
        }, &s);
    } else if (nav == NavResult::Whole) {
        m.map(body, end, *b, &err);
    }
    // The same bytes as one record, without navigation.
    if (b->rows < 64) m.map(p, end, *b, &err);
    st.pool.recycle(b);
    return 0;
}
