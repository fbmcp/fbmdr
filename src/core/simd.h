// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// SIMD byte scanning kernels (NEON on ARM, AVX2 / SSE2 on x86, scalar
// fallback). Every hot loop in fbmdr that looks for "the next interesting
// byte" goes through these: JSON string scanning, value skipping, record
// splitting, and the output escapers (JSON, CSV, XML).
//
// find_any<LT>(p, end, a, b, c, d, e, f) returns a pointer to the first byte
// in [p, end) equal to one of a..f (or below 0x20 when LT is true), or end.
// Unused needles are passed as duplicates of a used one.
#pragma once

#include <cstring>

#include "core/common.h"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define FBMDR_SIMD_NEON 1
#elif defined(__AVX2__)
#include <immintrin.h>
#define FBMDR_SIMD_AVX2 1
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define FBMDR_SIMD_SSE2 1
#endif

namespace fbmdr {
namespace simd {

inline const char* simd_name() {
#if defined(FBMDR_SIMD_NEON)
  return "neon";
#elif defined(FBMDR_SIMD_AVX2)
  return "avx2";
#elif defined(FBMDR_SIMD_SSE2)
  return "sse2";
#else
  return "scalar";
#endif
}

inline unsigned ctz64(uint64_t x) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_ctzll(x);
#else
  unsigned n = 0;
  while (!(x & 1)) x >>= 1, ++n;
  return n;
#endif
}

template <bool LT>
FBMDR_INLINE bool scalar_match(unsigned char ch, char a, char b, char c, char d,
                               char e, char f) {
  return ch == (unsigned char)a || ch == (unsigned char)b ||
         ch == (unsigned char)c || ch == (unsigned char)d ||
         ch == (unsigned char)e || ch == (unsigned char)f || (LT && ch < 0x20);
}

template <bool LT>
FBMDR_INLINE const char* find_any_scalar(const char* p, const char* end, char a,
                                         char b, char c, char d, char e,
                                         char f) {
  while (p < end && !scalar_match<LT>((unsigned char)*p, a, b, c, d, e, f)) ++p;
  return p;
}

template <bool LT>
FBMDR_INLINE const char* find_any(const char* p, const char* end, char a,
                                  char b, char c, char d, char e, char f) {
#if defined(FBMDR_SIMD_NEON)
  const uint8x16_t va = vdupq_n_u8((uint8_t)a), vb = vdupq_n_u8((uint8_t)b),
                   vc = vdupq_n_u8((uint8_t)c);
  const uint8x16_t vd = vdupq_n_u8((uint8_t)d), ve = vdupq_n_u8((uint8_t)e),
                   vf = vdupq_n_u8((uint8_t)f);
  const uint8x16_t v20 = vdupq_n_u8(0x20);
  while (end - p >= 16) {
    uint8x16_t v = vld1q_u8((const uint8_t*)p);
    uint8x16_t m =
        vorrq_u8(vorrq_u8(vceqq_u8(v, va), vceqq_u8(v, vb)),
                 vorrq_u8(vorrq_u8(vceqq_u8(v, vc), vceqq_u8(v, vd)),
                          vorrq_u8(vceqq_u8(v, ve), vceqq_u8(v, vf))));
    if (LT) m = vorrq_u8(m, vcltq_u8(v, v20));
    // Narrow 16 x 8-bit masks to 16 x 4-bit nibbles in one 64-bit word.
    uint64_t bits = vget_lane_u64(
        vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m), 4)), 0);
    if (bits) return p + (ctz64(bits) >> 2);
    p += 16;
  }
#elif defined(FBMDR_SIMD_AVX2)
  const __m256i va = _mm256_set1_epi8(a), vb = _mm256_set1_epi8(b),
                vc = _mm256_set1_epi8(c);
  const __m256i vd = _mm256_set1_epi8(d), ve = _mm256_set1_epi8(e),
                vf = _mm256_set1_epi8(f);
  const __m256i v1f = _mm256_set1_epi8(0x1f);
  while (end - p >= 32) {
    __m256i v = _mm256_loadu_si256((const __m256i*)p);
    __m256i m = _mm256_or_si256(
        _mm256_or_si256(_mm256_cmpeq_epi8(v, va), _mm256_cmpeq_epi8(v, vb)),
        _mm256_or_si256(
            _mm256_or_si256(_mm256_cmpeq_epi8(v, vc), _mm256_cmpeq_epi8(v, vd)),
            _mm256_or_si256(_mm256_cmpeq_epi8(v, ve),
                            _mm256_cmpeq_epi8(v, vf))));
    if (LT)
      m = _mm256_or_si256(m, _mm256_cmpeq_epi8(_mm256_min_epu8(v, v1f), v));
    uint32_t bits = (uint32_t)_mm256_movemask_epi8(m);
    if (bits) return p + ctz64(bits);
    p += 32;
  }
#elif defined(FBMDR_SIMD_SSE2)
  const __m128i va = _mm_set1_epi8(a), vb = _mm_set1_epi8(b),
                vc = _mm_set1_epi8(c);
  const __m128i vd = _mm_set1_epi8(d), ve = _mm_set1_epi8(e),
                vf = _mm_set1_epi8(f);
  const __m128i v1f = _mm_set1_epi8(0x1f);
  while (end - p >= 16) {
    __m128i v = _mm_loadu_si128((const __m128i*)p);
    __m128i m = _mm_or_si128(
        _mm_or_si128(_mm_cmpeq_epi8(v, va), _mm_cmpeq_epi8(v, vb)),
        _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(v, vc), _mm_cmpeq_epi8(v, vd)),
            _mm_or_si128(_mm_cmpeq_epi8(v, ve), _mm_cmpeq_epi8(v, vf))));
    if (LT) m = _mm_or_si128(m, _mm_cmpeq_epi8(_mm_min_epu8(v, v1f), v));
    uint32_t bits = (uint32_t)_mm_movemask_epi8(m);
    if (bits) return p + ctz64(bits);
    p += 16;
  }
#endif
  return find_any_scalar<LT>(p, end, a, b, c, d, e, f);
}

// ---- named kernels -------------------------------------------------------

// Next '"' or '\\' (JSON string body scanning).
FBMDR_INLINE const char* find_quote_or_escape(const char* p, const char* end) {
  return find_any<false>(p, end, '"', '\\', '"', '"', '"', '"');
}
// Next byte that a JSON string encoder must escape.
FBMDR_INLINE const char* find_json_escape(const char* p, const char* end) {
  return find_any<true>(p, end, '"', '\\', '"', '"', '"', '"');
}
// Next byte that forces CSV quoting.
FBMDR_INLINE const char* find_csv_special(const char* p, const char* end,
                                          char delim, char quote) {
  return find_any<false>(p, end, delim, quote, '\n', '\r', delim, delim);
}
// Next byte that needs XML escaping or removal.
FBMDR_INLINE const char* find_xml_special(const char* p, const char* end) {
  return find_any<true>(p, end, '<', '>', '&', '"', '<', '<');
}
// Next quote or bracket (skipping inside a JSON value).
FBMDR_INLINE const char* find_quote_or_bracket(const char* p, const char* end) {
  return find_any<false>(p, end, '"', '{', '}', '[', ']', '"');
}
// Next quote, bracket or comma (record splitting).
FBMDR_INLINE const char* find_structural(const char* p, const char* end) {
  return find_any<false>(p, end, '"', '{', '}', '[', ']', ',');
}
// Next newline.
FBMDR_INLINE const char* find_newline(const char* p, const char* end) {
  const void* r = std::memchr(p, '\n', (size_t)(end - p));
  return r ? (const char*)r : end;
}

FBMDR_INLINE bool is_ws(char c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

FBMDR_INLINE const char* skip_ws(const char* p, const char* end) {
  while (p < end && is_ws(*p)) ++p;
  return p;
}

}  // namespace simd
}  // namespace fbmdr
