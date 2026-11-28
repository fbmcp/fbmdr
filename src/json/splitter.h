// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Finding records in a JSON document without building a DOM.
//
//  - skip_value():   jumps over one JSON value with SIMD scanning.
//  - navigate():     walks from the document root to the records array.
//  - ElementScanner: incrementally splits the records array into element
//                    spans; it can stop at any point and resume later, which
//                    is what streaming input needs.
#pragma once

#include "core/common.h"
#include "json/path.h"

#include <vector>

namespace fbmdr {

enum class ScanStatus { Ok, Incomplete, Error };

// p must point at the first byte of a value (no leading whitespace).
// Returns the pointer after the value. Validation is light: brackets and
// strings must balance; contents of skipped values are not checked.
const char *skip_value(const char *p, const char *end, ScanStatus *st);

// Where the records are, from input.records.
struct RecordsPath {
    enum Mode { Auto, Whole, Array } mode = Auto;
    std::vector<PathStep> prefix; // steps before the final [*] (Array mode)

    static RecordsPath parse(const std::string &text); // "" or "auto" -> Auto
};

enum class NavResult { FoundArray, Whole, NotFound, Incomplete, Error };

// Find where records start in [p, end).
//  FoundArray: *body points just after the '[' of the records array.
//  Whole:      the document itself is one record; *body = first value byte.
NavResult navigate(const RecordsPath &rp, const char *p, const char *end, const char **body);

// Splits the records array into element spans with the stage 1 bitmask
// scanner (64 bytes per step). Elements are only checked for balanced
// brackets and strings here; the mapper validates each one fully.
class ElementScanner {
public:
    // Scan array elements starting at p (just after '[' or after a ',').
    // For each complete element calls emit(begin, end). Returns where
    // scanning stopped: the start of the first incomplete element (resume
    // there with more data, *st = Incomplete) or just after the closing ']'
    // when done() is true.
    template <typename Emit> const char *scan(const char *p, const char *end, Emit &&emit, ScanStatus *st);

    bool done() const { return done_; }
    void reset() { done_ = false; }

private:
    bool done_ = false;
};

// ---------------------------------------------------------------- inline

} // namespace fbmdr

#include "core/simd.h"
#include "json/stage1.h"

#include <cstring>

namespace fbmdr {

template <typename Emit>
const char *ElementScanner::scan(const char *p, const char *end, Emit &&emit, ScanStatus *st) {
    *st = ScanStatus::Ok;
    if (done_) return p;
    const char *elem         = p; // start of the current element region
    int64_t     depth        = 0;
    uint64_t    prev_in_str  = 0;
    uint64_t    prev_escaped = 0;
    auto        emit_span    = [&](const char *b, const char *e) {
        b = simd::skip_ws(b, e);
        while (e > b && simd::is_ws(e[-1])) --e;
        if (b < e) emit(b, e);
    };
    alignas(64) char pad[64];
    for (const char *blk = p; blk < end; blk += 64) {
        size_t      n   = (size_t)(end - blk);
        const char *src = blk;
        if (n < 64) {
            std::memset(pad, ' ', sizeof(pad));
            std::memcpy(pad, blk, n);
            src = pad;
        }
        stage1::Masks m       = stage1::classify(src);
        uint64_t      escaped = stage1::find_escaped(m.backslash, &prev_escaped);
        uint64_t      quotes  = m.quote & ~escaped;
        uint64_t      in_str  = stage1::prefix_xor(quotes) ^ prev_in_str;
        prev_in_str           = (uint64_t)((int64_t)in_str >> 63);
        uint64_t s            = m.structural & ~in_str;
        if (n < 64) s &= (1ull << n) - 1;
        while (s) {
            unsigned    i = simd::ctz64(s);
            s &= s - 1;
            const char *at = blk + i;
            char        c  = *at;
            if (c == '{' || c == '[') {
                ++depth;
            } else if (c == '}' || c == ']') {
                if (depth == 0) {
                    if (c != ']') {
                        *st = ScanStatus::Error;
                        return at;
                    }
                    emit_span(elem, at);
                    done_ = true;
                    return at + 1;
                }
                --depth;
            } else if (depth == 0) { // ',' between elements
                emit_span(elem, at);
                elem = at + 1;
            }
        }
    }
    *st = ScanStatus::Incomplete;
    return elem;
}

} // namespace fbmdr
