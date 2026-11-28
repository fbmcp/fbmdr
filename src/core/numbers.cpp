// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "core/numbers.h"

#include <cmath>
#include <cstdlib>
#include <string>

#if defined(_WIN32)
#  include <locale.h>
#else
#  include <locale.h>
#  if defined(__APPLE__)
#    include <xlocale.h>
#  endif
#endif

namespace fbmdr {

namespace {

const double kPow10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                         1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

double strtod_c(const char *p, size_t n, bool *ok) {
    char        stack[64];
    std::string heap;
    char       *s;
    if (n < sizeof(stack)) {
        std::memcpy(stack, p, n);
        stack[n] = 0;
        s        = stack;
    } else {
        heap.assign(p, n);
        s = &heap[0];
    }
    char *endp = nullptr;
#if defined(_WIN32)
    static _locale_t loc = _create_locale(LC_NUMERIC, "C");
    double           v   = _strtod_l(s, &endp, loc);
#else
    static locale_t loc = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    double          v   = strtod_l(s, &endp, loc);
#endif
    *ok = endp == s + n && n > 0;
    return v;
}

struct Decimal {
    bool     neg       = false;
    uint64_t mantissa  = 0;
    int      digits    = 0;  // significant digits accumulated in mantissa
    int      exp10     = 0;  // value = mantissa * 10^exp10
    bool     truncated = false;
    bool     has_frac  = false;
};

// Parse JSON-ish number syntax into a Decimal. Returns false on bad syntax.
bool parse_decimal(const char *p, size_t n, Decimal *d) {
    const char *end = p + n;
    if (p == end) return false;
    if (*p == '-') d->neg = true, ++p;
    else if (*p == '+') ++p;
    if (p == end) return false;
    const char *digits_start = p;
    while (p < end && *p >= '0' && *p <= '9') {
        if (d->digits < 19) {
            d->mantissa = d->mantissa * 10 + (uint64_t)(*p - '0');
            if (d->mantissa) ++d->digits;
        } else {
            ++d->exp10;
            if (*p != '0') d->truncated = true;
        }
        ++p;
    }
    bool int_digits = p != digits_start;
    bool frac_digits = false;
    if (p < end && *p == '.') {
        ++p;
        d->has_frac = true;
        while (p < end && *p >= '0' && *p <= '9') {
            frac_digits = true;
            if (d->digits < 19) {
                d->mantissa = d->mantissa * 10 + (uint64_t)(*p - '0');
                if (d->mantissa) ++d->digits;
                --d->exp10;
            } else if (*p != '0') {
                d->truncated = true;
            }
            ++p;
        }
    }
    if (!int_digits && !frac_digits) return false;
    if (d->has_frac && !frac_digits) return false; // "1." is not a JSON number
    if (p < end && (*p == 'e' || *p == 'E')) {
        ++p;
        bool eneg = false;
        if (p < end && (*p == '-' || *p == '+')) eneg = *p == '-', ++p;
        if (p == end || *p < '0' || *p > '9') return false;
        int e = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            if (e < 100000) e = e * 10 + (*p - '0');
            ++p;
        }
        d->exp10 += eneg ? -e : e;
    }
    return p == end;
}

} // namespace

bool parse_double(const char *p, size_t n, double *out) {
    Decimal d;
    if (!parse_decimal(p, n, &d)) return false;
    if (!d.truncated && d.mantissa <= (1ull << 53) && d.exp10 >= -22 && d.exp10 <= 22) {
        double v = (double)d.mantissa;
        v        = d.exp10 < 0 ? v / kPow10[-d.exp10] : v * kPow10[d.exp10];
        *out     = d.neg ? -v : v;
        return true;
    }
    if (d.mantissa == 0 && !d.truncated) {
        *out = d.neg ? -0.0 : 0.0;
        return true;
    }
    bool   ok = false;
    double v  = strtod_c(p, n, &ok);
    if (!ok) return false;
    *out = v;
    return true;
}

bool parse_int64(const char *p, size_t n, int64_t *out) {
    const char *end = p + n;
    const char *s   = p;
    bool        neg = false;
    if (s < end && *s == '-') neg = true, ++s;
    if (s == end) return false;
    uint64_t v = 0;
    const char *ds = s;
    while (s < end && *s >= '0' && *s <= '9') {
        uint64_t nv = v * 10 + (uint64_t)(*s - '0');
        if (v > (UINT64_MAX / 10) || nv < v) return false;
        v = nv;
        ++s;
    }
    if (s == end && s != ds) {
        if (neg) {
            if (v > (uint64_t)INT64_MAX + 1) return false;
            *out = (int64_t)(0 - v);
        } else {
            if (v > (uint64_t)INT64_MAX) return false;
            *out = (int64_t)v;
        }
        return true;
    }
    // Fraction or exponent: accept only if the value is integral.
    double dv;
    if (!parse_double(p, n, &dv)) return false;
    if (!(dv >= -9223372036854775808.0 && dv < 9223372036854775808.0) || std::floor(dv) != dv) return false;
    *out = (int64_t)dv;
    return true;
}

bool parse_bool_text(const char *p, size_t n, bool *out) {
    auto eq = [&](const char *lit) {
        size_t l = std::strlen(lit);
        if (l != n) return false;
        for (size_t i = 0; i < n; ++i) {
            char c = p[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if (c != lit[i]) return false;
        }
        return true;
    };
    if (eq("true") || eq("1") || eq("yes") || eq("y")) return *out = true, true;
    if (eq("false") || eq("0") || eq("no") || eq("n")) return *out = false, true;
    return false;
}

int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d) {
    z += 719468;
    const int64_t  era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp  = (5 * doy + 2) / 153;
    *d                 = doy - (153 * mp + 2) / 5 + 1;
    *m                 = mp < 10 ? mp + 3 : mp - 9;
    *y                 = (int64_t)yoe + era * 400 + (*m <= 2);
}

namespace {
inline bool digits(const char *p, int n, int *out) {
    int v = 0;
    for (int i = 0; i < n; ++i) {
        if (p[i] < '0' || p[i] > '9') return false;
        v = v * 10 + (p[i] - '0');
    }
    *out = v;
    return true;
}
} // namespace

bool parse_iso8601(const char *p, size_t n, int64_t *out_us) {
    int Y, M, D, h = 0, mi = 0, s = 0;
    if (n < 10 || p[4] != '-' || p[7] != '-') return false;
    if (!digits(p, 4, &Y) || !digits(p + 5, 2, &M) || !digits(p + 8, 2, &D)) return false;
    if (M < 1 || M > 12 || D < 1 || D > 31) return false;
    size_t  i    = 10;
    int64_t frac = 0;
    int64_t off  = 0; // seconds east of UTC
    if (i < n && (p[i] == 'T' || p[i] == 't' || p[i] == ' ')) {
        ++i;
        if (i + 5 > n || p[i + 2] != ':' || !digits(p + i, 2, &h) || !digits(p + i + 3, 2, &mi)) return false;
        i += 5;
        if (i < n && p[i] == ':') {
            if (i + 3 > n || !digits(p + i + 1, 2, &s)) return false;
            i += 3;
            if (i < n && (p[i] == '.' || p[i] == ',')) {
                ++i;
                int64_t scale = 100000;
                size_t  fs    = i;
                while (i < n && p[i] >= '0' && p[i] <= '9') {
                    if (scale > 0) frac += (p[i] - '0') * scale, scale /= 10;
                    ++i;
                }
                if (i == fs) return false;
            }
        }
        if (h > 23 || mi > 59 || s > 60) return false;
        if (i < n) {
            if (p[i] == 'Z' || p[i] == 'z') {
                ++i;
            } else if (p[i] == '+' || p[i] == '-') {
                int  oh, om = 0;
                bool neg = p[i] == '-';
                ++i;
                if (i + 2 > n || !digits(p + i, 2, &oh)) return false;
                i += 2;
                if (i < n && p[i] == ':') ++i;
                if (i + 2 <= n && digits(p + i, 2, &om)) i += 2;
                off = (oh * 3600 + om * 60) * (neg ? -1 : 1);
            }
        }
    }
    if (i != n) return false;
    int64_t days = days_from_civil(Y, (unsigned)M, (unsigned)D);
    int64_t secs = days * 86400 + h * 3600 + mi * 60 + s - off;
    *out_us      = secs * 1000000 + frac;
    return true;
}

size_t write_iso8601(char *dst, int64_t us) {
    int64_t secs = us / 1000000;
    int64_t frac = us % 1000000;
    if (frac < 0) frac += 1000000, secs -= 1;
    int64_t days = secs / 86400;
    int64_t rem  = secs % 86400;
    if (rem < 0) rem += 86400, days -= 1;
    int64_t  y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    unsigned h = (unsigned)(rem / 3600), mi = (unsigned)(rem % 3600 / 60), s = (unsigned)(rem % 60);
    char    *o = dst;
    if (y < 0 || y > 9999) { // out of the 4 digit range: write plainly
        o += write_int64(o, y);
    } else {
        o[0] = (char)('0' + y / 1000), o[1] = (char)('0' + y / 100 % 10);
        o[2] = (char)('0' + y / 10 % 10), o[3] = (char)('0' + y % 10);
        o += 4;
    }
    auto two = [&](unsigned v) {
        o[0] = (char)('0' + v / 10), o[1] = (char)('0' + v % 10);
        o += 2;
    };
    *o++ = '-', two(m), *o++ = '-', two(d), *o++ = 'T', two(h), *o++ = ':', two(mi), *o++ = ':', two(s);
    if (frac) {
        *o++ = '.';
        int64_t div = 100000;
        for (int k = 0; k < 6; ++k, div /= 10) *o++ = (char)('0' + (frac / div) % 10);
    }
    *o++ = 'Z';
    return (size_t)(o - dst);
}

double excel_serial_from_us(int64_t us) {
    // 1899-12-30 is 25569 days before the Unix epoch.
    return 25569.0 + (double)us / 86400e6;
}

} // namespace fbmdr
