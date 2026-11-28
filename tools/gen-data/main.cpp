// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// gen-data: write synthetic JSON / NDJSON test data quickly.
//
//   gen-data --rows 1000000 --format ndjson --out data.ndjson
//   gen-data --rows 1000 --format json --out data.json   ({"data":{"items":[...]}})
//
// Record shape:
//   {"id":1,"user":{"name":"user_1","email":"u1@example.com"},"ts":"2026-01-01T00:00:01Z",
//    "amount":12.34,"active":true,"tags":["a","b"],"note":"text with \"quotes\", commas"}
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static uint64_t rng_state = 88172645463325252ull;
static uint64_t rnd() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

int main(int argc, char **argv) {
    uint64_t    rows   = 1000;
    std::string format = "ndjson", out = "-";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--rows" && i + 1 < argc) rows = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--format" && i + 1 < argc) format = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else {
            std::fprintf(stderr, "usage: gen-data [--rows N] [--format ndjson|json] [--out FILE]\n");
            return 2;
        }
    }
    FILE *f = out == "-" ? stdout : std::fopen(out.c_str(), "wb");
    if (!f) {
        std::perror(out.c_str());
        return 1;
    }
    static char iobuf[1 << 20];
    std::setvbuf(f, iobuf, _IOFBF, sizeof(iobuf));
    bool json = format == "json";
    if (json) std::fputs("{\"meta\":{\"generator\":\"gen-data\"},\"data\":{\"items\":[\n", f);
    const char *tags[] = {"alpha", "beta", "gamma", "delta"};
    char        line[512];
    for (uint64_t i = 1; i <= rows; ++i) {
        uint64_t r      = rnd();
        int64_t  secs   = 1767225600 + (int64_t)(i % 31536000);
        int      day    = (int)(secs / 86400 - 20454);
        int      month  = day / 28 % 12 + 1;
        int      dom    = day % 28 + 1;
        int      hh     = (int)(secs % 86400 / 3600), mm = (int)(secs % 3600 / 60), ss = (int)(secs % 60);
        double   amount = (double)(r % 1000000) / 100.0;
        int n = std::snprintf(line, sizeof(line),
                              "%s{\"id\":%llu,\"user\":{\"name\":\"user_%llu\",\"email\":\"u%llu@example.com\"},"
                              "\"ts\":\"2026-%02d-%02dT%02d:%02d:%02dZ\",\"amount\":%.2f,\"active\":%s,"
                              "\"tags\":[\"%s\",\"%s\"],\"note\":\"row %llu says \\\"hi\\\", ok\"}%s",
                              (json && i > 1) ? ",\n" : "", (unsigned long long)i, (unsigned long long)(r % 100000),
                              (unsigned long long)(r % 100000), month, dom, hh, mm, ss, amount,
                              (r & 1) ? "true" : "false", tags[r % 4], tags[(r >> 8) % 4], (unsigned long long)i,
                              json ? "" : "\n");
        std::fwrite(line, 1, (size_t)n, f);
    }
    if (json) std::fputs("\n]}}\n", f);
    if (f != stdout) std::fclose(f);
    return 0;
}
