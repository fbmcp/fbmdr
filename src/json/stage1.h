// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// simdjson-style "stage 1": classify 64 input bytes at a time into bitmasks.
//
// For each 64-byte block we build bit masks of quotes, backslashes and
// structural characters ({}[],), work out which quotes are escaped, and turn
// the quote mask into an "inside string" mask with a carry-less multiply
// (prefix XOR). Structural bits inside strings are dropped. Callers then visit
// only the remaining structural bytes, which is what makes record splitting
// run at several GB/s on one core.
#pragma once

#include "core/simd.h"

#if defined(FBMDR_SIMD_NEON) && \
    (defined(__ARM_FEATURE_AES) || defined(__ARM_FEATURE_CRYPTO))
#define FBMDR_CLMUL_NEON 1
#elif (defined(FBMDR_SIMD_AVX2) || defined(FBMDR_SIMD_SSE2)) && \
    defined(__PCLMUL__)
#include <wmmintrin.h>
#define FBMDR_CLMUL_X86 1
#endif

namespace fbmdr {
namespace stage1 {

struct Masks {
  uint64_t quote;
  uint64_t backslash;
  uint64_t structural;  // { } [ ] ,
};

#if defined(FBMDR_SIMD_NEON)
FBMDR_INLINE uint64_t neon_movemask64(uint8x16_t a, uint8x16_t b, uint8x16_t c,
                                      uint8x16_t d) {
  const uint8x16_t bits = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
                           0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80};
  uint8x16_t s0 = vpaddq_u8(vandq_u8(a, bits), vandq_u8(b, bits));
  uint8x16_t s1 = vpaddq_u8(vandq_u8(c, bits), vandq_u8(d, bits));
  s0 = vpaddq_u8(s0, s1);
  s0 = vpaddq_u8(s0, s0);
  return vgetq_lane_u64(vreinterpretq_u64_u8(s0), 0);
}
#endif

// p must have 64 readable bytes.
FBMDR_INLINE Masks classify(const char* p) {
  Masks m;
#if defined(FBMDR_SIMD_NEON)
  const uint8_t* u = (const uint8_t*)p;
  uint8x16_t v[4] = {vld1q_u8(u), vld1q_u8(u + 16), vld1q_u8(u + 32),
                     vld1q_u8(u + 48)};
  const uint8x16_t q = vdupq_n_u8('"'), bs = vdupq_n_u8('\\'),
                   x20 = vdupq_n_u8(0x20);
  const uint8x16_t op = vdupq_n_u8('{'), cl = vdupq_n_u8('}'),
                   cm = vdupq_n_u8(',');
  uint8x16_t mq[4], mb[4], ms[4];
  for (int i = 0; i < 4; ++i) {
    mq[i] = vceqq_u8(v[i], q);
    mb[i] = vceqq_u8(v[i], bs);
    uint8x16_t low = vorrq_u8(v[i], x20);  // '[' -> '{', ']' -> '}'
    ms[i] = vorrq_u8(vorrq_u8(vceqq_u8(low, op), vceqq_u8(low, cl)),
                     vceqq_u8(v[i], cm));
  }
  m.quote = neon_movemask64(mq[0], mq[1], mq[2], mq[3]);
  m.backslash = neon_movemask64(mb[0], mb[1], mb[2], mb[3]);
  m.structural = neon_movemask64(ms[0], ms[1], ms[2], ms[3]);
#elif defined(FBMDR_SIMD_AVX2)
  const __m256i q = _mm256_set1_epi8('"'), bs = _mm256_set1_epi8('\\'),
                x20 = _mm256_set1_epi8(0x20);
  const __m256i op = _mm256_set1_epi8('{'), cl = _mm256_set1_epi8('}'),
                cm = _mm256_set1_epi8(',');
  uint64_t r[3][2];
  for (int h = 0; h < 2; ++h) {
    __m256i v = _mm256_loadu_si256((const __m256i*)(p + 32 * h));
    __m256i low = _mm256_or_si256(v, x20);
    r[0][h] = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, q));
    r[1][h] = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, bs));
    r[2][h] = (uint32_t)_mm256_movemask_epi8(_mm256_or_si256(
        _mm256_or_si256(_mm256_cmpeq_epi8(low, op), _mm256_cmpeq_epi8(low, cl)),
        _mm256_cmpeq_epi8(v, cm)));
  }
  m.quote = r[0][0] | (r[0][1] << 32);
  m.backslash = r[1][0] | (r[1][1] << 32);
  m.structural = r[2][0] | (r[2][1] << 32);
#elif defined(FBMDR_SIMD_SSE2)
  const __m128i q = _mm_set1_epi8('"'), bs = _mm_set1_epi8('\\'),
                x20 = _mm_set1_epi8(0x20);
  const __m128i op = _mm_set1_epi8('{'), cl = _mm_set1_epi8('}'),
                cm = _mm_set1_epi8(',');
  m.quote = m.backslash = m.structural = 0;
  for (int h = 0; h < 4; ++h) {
    __m128i v = _mm_loadu_si128((const __m128i*)(p + 16 * h));
    __m128i low = _mm_or_si128(v, x20);
    m.quote |= (uint64_t)(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, q))
               << (16 * h);
    m.backslash |= (uint64_t)(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, bs))
                   << (16 * h);
    m.structural |=
        (uint64_t)(uint32_t)_mm_movemask_epi8(_mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(low, op), _mm_cmpeq_epi8(low, cl)),
            _mm_cmpeq_epi8(v, cm)))
        << (16 * h);
  }
#else
  m.quote = m.backslash = m.structural = 0;
  for (int i = 0; i < 64; ++i) {
    unsigned char c = (unsigned char)p[i];
    uint64_t bit = 1ull << i;
    if (c == '"')
      m.quote |= bit;
    else if (c == '\\')
      m.backslash |= bit;
    else if (c == '{' || c == '}' || c == '[' || c == ']' || c == ',')
      m.structural |= bit;
  }
#endif
  return m;
}

// Bits of characters escaped by a backslash. prev_escaped carries across
// blocks (1 if the next block's first byte is escaped). From simdjson.
FBMDR_INLINE uint64_t find_escaped(uint64_t backslash, uint64_t* prev_escaped) {
  backslash &= ~*prev_escaped;
  uint64_t follows_escape = (backslash << 1) | *prev_escaped;
  const uint64_t even_bits = 0x5555555555555555ull;
  uint64_t odd_sequence_starts = backslash & ~even_bits & ~follows_escape;
  uint64_t seq_on_even;
#if defined(__GNUC__) || defined(__clang__)
  *prev_escaped =
      __builtin_add_overflow(odd_sequence_starts, backslash, &seq_on_even) ? 1
                                                                           : 0;
#else
  seq_on_even = odd_sequence_starts + backslash;
  *prev_escaped = seq_on_even < backslash ? 1 : 0;
#endif
  uint64_t invert_mask = seq_on_even << 1;
  return (even_bits ^ invert_mask) & follows_escape;
}

// Bit i set = odd number of bits set in x[0..i].
FBMDR_INLINE uint64_t prefix_xor(uint64_t x) {
#if defined(FBMDR_CLMUL_NEON)
  return vgetq_lane_u64(vreinterpretq_u64_p128(vmull_p64(x, ~0ull)), 0);
#elif defined(FBMDR_CLMUL_X86)
  __m128i r = _mm_clmulepi64_si128(_mm_set_epi64x(0, (long long)x),
                                   _mm_set1_epi8((char)0xFF), 0);
  return (uint64_t)_mm_cvtsi128_si64(r);
#else
  x ^= x << 1;
  x ^= x << 2;
  x ^= x << 4;
  x ^= x << 8;
  x ^= x << 16;
  x ^= x << 32;
  return x;
#endif
}

}  // namespace stage1
}  // namespace fbmdr
