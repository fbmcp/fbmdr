// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "json/splitter.h"

#include "core/numbers.h"
#include "core/simd.h"

#include <cstring>

namespace fbmdr {

namespace {

// p points after the opening quote. Returns pointer after the closing quote.
FBMDR_INLINE const char *skip_string_body(const char *p, const char *end, ScanStatus *st) {
    for (;;) {
        p = simd::find_quote_or_escape(p, end);
        if (p >= end) {
            *st = ScanStatus::Incomplete;
            return end;
        }
        if (*p == '"') return p + 1;
        p += 2; // backslash + escaped char
        if (p > end) {
            *st = ScanStatus::Incomplete;
            return end;
        }
    }
}

bool literal_matches(const char *p, const char *end, const char *lit, size_t n, ScanStatus *st) {
    size_t avail = (size_t)(end - p);
    if (avail < n) {
        if (std::memcmp(p, lit, avail) == 0) *st = ScanStatus::Incomplete;
        else *st = ScanStatus::Error;
        return false;
    }
    if (std::memcmp(p, lit, n) != 0) {
        *st = ScanStatus::Error;
        return false;
    }
    return true;
}

} // namespace

const char *skip_value(const char *p, const char *end, ScanStatus *st) {
    *st = ScanStatus::Ok;
    if (p >= end) {
        *st = ScanStatus::Incomplete;
        return end;
    }
    char c = *p;
    if (c == '"') {
        const char *q = skip_string_body(p + 1, end, st);
        return q;
    }
    if (c == '{' || c == '[') {
        // Depth counting. Only quotes and brackets matter; mismatched bracket
        // kinds are not detected here (the mapper validates what it reads).
        int depth = 1;
        ++p;
        while (depth > 0) {
            p = simd::find_quote_or_bracket(p, end);
            if (p >= end) {
                *st = ScanStatus::Incomplete;
                return end;
            }
            char ch = *p++;
            if (ch == '"') {
                p = skip_string_body(p, end, st);
                if (*st != ScanStatus::Ok) return end;
            } else if (ch == '{' || ch == '[') {
                ++depth;
            } else {
                --depth;
            }
        }
        return p;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t n = scan_number(p, end);
        return p + n;
    }
    if (c == 't') return literal_matches(p, end, "true", 4, st) ? p + 4 : end;
    if (c == 'f') return literal_matches(p, end, "false", 5, st) ? p + 5 : end;
    if (c == 'n') return literal_matches(p, end, "null", 4, st) ? p + 4 : end;
    *st = ScanStatus::Error;
    return p;
}

RecordsPath RecordsPath::parse(const std::string &text) {
    RecordsPath rp;
    if (text.empty() || text == "auto") {
        rp.mode = Auto;
        return rp;
    }
    std::vector<PathStep> steps = parse_path(text);
    if (steps.empty()) {
        rp.mode = Whole;
        return rp;
    }
    for (size_t i = 0; i + 1 < steps.size(); ++i)
        if (steps[i].kind == PathStep::Wildcard)
            fail(FBMDR_ERR_CONFIG, "input.records: only one [*], at the end, is supported: '" + text + "'");
    if (steps.back().kind != PathStep::Wildcard) {
        // A path to a single object: that object is the one record.
        fail(FBMDR_ERR_CONFIG, "input.records must end with [*] (e.g. \"$.items[*]\") or be \"$\": '" + text + "'");
    }
    steps.pop_back();
    rp.mode   = Array;
    rp.prefix = std::move(steps);
    return rp;
}

namespace {

// Read a key string at p (pointing at '"'). Handles the common unescaped case
// without copying; escaped keys are decoded into tmp.
bool read_key(const char *p, const char *end, const char **kb, size_t *kn, const char **after, std::string &tmp,
              ScanStatus *st) {
    ScanStatus s  = ScanStatus::Ok;
    const char *q = skip_string_body(p + 1, end, &s);
    if (s != ScanStatus::Ok) {
        *st = s;
        return false;
    }
    const char *b = p + 1, *e = q - 1;
    if (std::memchr(b, '\\', (size_t)(e - b)) == nullptr) {
        *kb = b, *kn = (size_t)(e - b);
    } else {
        tmp.clear();
        for (const char *x = b; x < e; ++x) {
            if (*x == '\\' && x + 1 < e) {
                ++x;
                switch (*x) {
                case 'n': tmp.push_back('\n'); break;
                case 't': tmp.push_back('\t'); break;
                case 'r': tmp.push_back('\r'); break;
                default: tmp.push_back(*x); break; // good enough for key matching
                }
            } else {
                tmp.push_back(*x);
            }
        }
        *kb = tmp.data(), *kn = tmp.size();
    }
    *after = q;
    return true;
}

} // namespace

NavResult navigate(const RecordsPath &rp, const char *p, const char *end, const char **body) {
    p = simd::skip_ws(p, end);
    if (p == end) return NavResult::Incomplete;
    if (rp.mode == RecordsPath::Whole) {
        *body = p;
        return NavResult::Whole;
    }
    if (rp.mode == RecordsPath::Auto) {
        if (*p == '[') {
            *body = p + 1;
            return NavResult::FoundArray;
        }
        *body = p;
        return NavResult::Whole;
    }
    std::string tmp;
    for (const PathStep &step : rp.prefix) {
        p = simd::skip_ws(p, end);
        if (p == end) return NavResult::Incomplete;
        if (step.kind == PathStep::Key) {
            if (*p != '{') return NavResult::NotFound;
            ++p;
            bool found = false;
            for (;;) {
                p = simd::skip_ws(p, end);
                if (p == end) return NavResult::Incomplete;
                if (*p == '}') return NavResult::NotFound;
                if (*p == ',') {
                    ++p;
                    continue;
                }
                if (*p != '"') return NavResult::Error;
                const char *kb;
                size_t      kn;
                ScanStatus  st = ScanStatus::Ok;
                if (!read_key(p, end, &kb, &kn, &p, tmp, &st))
                    return st == ScanStatus::Incomplete ? NavResult::Incomplete : NavResult::Error;
                p = simd::skip_ws(p, end);
                if (p == end) return NavResult::Incomplete;
                if (*p != ':') return NavResult::Error;
                p = simd::skip_ws(p + 1, end);
                if (p == end) return NavResult::Incomplete;
                if (kn == step.key.size() && std::memcmp(kb, step.key.data(), kn) == 0) {
                    found = true;
                    break;
                }
                p = skip_value(p, end, &st);
                if (st == ScanStatus::Incomplete) return NavResult::Incomplete;
                if (st == ScanStatus::Error) return NavResult::Error;
            }
            if (!found) return NavResult::NotFound;
        } else { // Index
            if (*p != '[') return NavResult::NotFound;
            ++p;
            for (uint64_t i = 0;; ++i) {
                p = simd::skip_ws(p, end);
                if (p == end) return NavResult::Incomplete;
                if (*p == ']') return NavResult::NotFound;
                if (i == step.index) break;
                ScanStatus st;
                p = skip_value(p, end, &st);
                if (st == ScanStatus::Incomplete) return NavResult::Incomplete;
                if (st == ScanStatus::Error) return NavResult::Error;
                p = simd::skip_ws(p, end);
                if (p == end) return NavResult::Incomplete;
                if (*p == ',') ++p;
            }
        }
    }
    p = simd::skip_ws(p, end);
    if (p == end) return NavResult::Incomplete;
    if (*p != '[') return NavResult::NotFound;
    *body = p + 1;
    return NavResult::FoundArray;
}

} // namespace fbmdr
