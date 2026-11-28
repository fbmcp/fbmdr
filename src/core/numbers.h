// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Fast number and time parsing / formatting without locale or allocation.
//
// Parsing doubles: the exact Clinger fast path (mantissa <= 2^53 and
// |exponent| <= 22) covers nearly all real-world data with one multiply or
// divide; anything else falls back to strtod_l with the C locale.
// Formatting uses std::to_chars (shortest round-trip representation).
#pragma once

#include "core/common.h"

#include <charconv>
#include <cstring>

namespace fbmdr {

// Length of the JSON number token starting at p (0 if none).
FBMDR_INLINE size_t scan_number(const char *p, const char *end) {
    const char *s = p;
    while (p < end) {
        char c = *p;
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') ++p;
        else break;
    }
    return (size_t)(p - s);
}

// Strict integer: optional '-', digits, no overflow. Also accepts a number
// with a zero fraction ("12.0") and exponents that keep it integral ("1e3").
bool parse_int64(const char *p, size_t n, int64_t *out);
bool parse_double(const char *p, size_t n, double *out);
// "true"/"false"/"1"/"0"/"yes"/"no" (case-insensitive).
bool parse_bool_text(const char *p, size_t n, bool *out);

// Microseconds since the Unix epoch from ISO 8601 / RFC 3339 text:
//   YYYY-MM-DD, YYYY-MM-DDTHH:MM[:SS[.ffffff]][Z|+HH:MM|-HH:MM]
// ('T' may also be a space).
bool parse_iso8601(const char *p, size_t n, int64_t *out_us);

// Days since epoch <-> civil date (proleptic Gregorian, H. Hinnant).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d);
void    civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d);

// Writers return the number of bytes written. Callers guarantee room:
// 21 bytes for int64, 32 for doubles, 32 for timestamps.
FBMDR_INLINE size_t write_int64(char *dst, int64_t v) {
    auto r = std::to_chars(dst, dst + 21, v);
    return (size_t)(r.ptr - dst);
}
// Shortest round-trip form. Writes "null"-free output: callers handle NaN/inf.
FBMDR_INLINE size_t write_double(char *dst, double v) {
    auto r = std::to_chars(dst, dst + 32, v);
    return (size_t)(r.ptr - dst);
}
FBMDR_INLINE size_t write_float(char *dst, float v) {
    auto r = std::to_chars(dst, dst + 32, v);
    return (size_t)(r.ptr - dst);
}
// "YYYY-MM-DDTHH:MM:SS[.ffffff]Z"
size_t write_iso8601(char *dst, int64_t us);

// Excel serial date (days since 1899-12-30, fractional day).
double excel_serial_from_us(int64_t us);

} // namespace fbmdr
