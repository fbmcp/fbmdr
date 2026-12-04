// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Zero-dependency FIPS 180-4 SHA-512 and strict RFC 8032 §5.1.7 Ed25519
// verification using 16-bit signed limbs (portable, no __int128, no
// exceptions).

#include "license/ed25519_verify.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace fbmdr::license {
namespace {

uint64_t LoadBe64(const uint8_t* p) {
  return (static_cast<uint64_t>(p[0]) << 56) |
         (static_cast<uint64_t>(p[1]) << 48) |
         (static_cast<uint64_t>(p[2]) << 40) |
         (static_cast<uint64_t>(p[3]) << 32) |
         (static_cast<uint64_t>(p[4]) << 24) |
         (static_cast<uint64_t>(p[5]) << 16) |
         (static_cast<uint64_t>(p[6]) << 8) | static_cast<uint64_t>(p[7]);
}

void StoreBe64(uint8_t* p, uint64_t v) {
  p[0] = static_cast<uint8_t>(v >> 56);
  p[1] = static_cast<uint8_t>(v >> 48);
  p[2] = static_cast<uint8_t>(v >> 40);
  p[3] = static_cast<uint8_t>(v >> 32);
  p[4] = static_cast<uint8_t>(v >> 24);
  p[5] = static_cast<uint8_t>(v >> 16);
  p[6] = static_cast<uint8_t>(v >> 8);
  p[7] = static_cast<uint8_t>(v);
}

uint64_t RotR(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

constexpr std::array<uint64_t, 80> kSha512K = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL,
    0xe9b5dba58189dbbcULL, 0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL, 0xd807aa98a3030242ULL,
    0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL,
    0xc19bf174cf692694ULL, 0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL, 0x2de92c6f592b0275ULL,
    0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL,
    0xbf597fc7beef0ee4ULL, 0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL, 0x27b70a8546d22ffcULL,
    0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL,
    0x92722c851482353bULL, 0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL, 0xd192e819d6ef5218ULL,
    0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL,
    0x34b0bcb5e19b48a8ULL, 0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL, 0x748f82ee5defb2fcULL,
    0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL,
    0xc67178f2e372532bULL, 0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL, 0x06f067aa72176fbaULL,
    0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL,
    0x431d67c49c100d4cULL, 0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

struct Sha512State {
  uint64_t h[8] = {
      0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
      0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
      0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
  };
  uint8_t buf[128] = {};
  size_t buf_len = 0;
  uint64_t total_low = 0;
  uint64_t total_high = 0;

  void Compress(const uint8_t block[128]) {
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = LoadBe64(block + i * 8);
    for (int i = 16; i < 80; ++i) {
      const uint64_t s0 =
          RotR(w[i - 15], 1) ^ RotR(w[i - 15], 8) ^ (w[i - 15] >> 7);
      const uint64_t s1 =
          RotR(w[i - 2], 19) ^ RotR(w[i - 2], 61) ^ (w[i - 2] >> 6);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint64_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 80; ++i) {
      const uint64_t S1 = RotR(e, 14) ^ RotR(e, 18) ^ RotR(e, 41);
      const uint64_t ch = (e & f) ^ ((~e) & g);
      const uint64_t temp1 = hh + S1 + ch + kSha512K[i] + w[i];
      const uint64_t S0 = RotR(a, 28) ^ RotR(a, 34) ^ RotR(a, 39);
      const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint64_t temp2 = S0 + maj;
      hh = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  void Update(const uint8_t* data, size_t len) {
    if (len == 0) return;
    const uint64_t prev = total_low;
    total_low += static_cast<uint64_t>(len) * 8;
    if (total_low < prev) ++total_high;
    total_high += static_cast<uint64_t>(len) >> 61;

    size_t offset = 0;
    if (buf_len > 0) {
      const size_t take = std::min(128 - buf_len, len);
      std::memcpy(buf + buf_len, data, take);
      buf_len += take;
      offset += take;
      if (buf_len == 128) {
        Compress(buf);
        buf_len = 0;
      }
    }
    while (offset + 128 <= len) {
      Compress(data + offset);
      offset += 128;
    }
    if (offset < len) {
      buf_len = len - offset;
      std::memcpy(buf, data + offset, buf_len);
    }
  }

  void Final(uint8_t out[64]) {
    const uint64_t bits_low = total_low;
    const uint64_t bits_high = total_high;
    buf[buf_len++] = 0x80;
    if (buf_len > 112) {
      std::memset(buf + buf_len, 0, 128 - buf_len);
      Compress(buf);
      buf_len = 0;
    }
    std::memset(buf + buf_len, 0, 112 - buf_len);
    StoreBe64(buf + 112, bits_high);
    StoreBe64(buf + 120, bits_low);
    Compress(buf);
    for (int i = 0; i < 8; ++i) StoreBe64(out + i * 8, h[i]);
  }
};

using Gf = int64_t[16];

constexpr Gf kGf0 = {0};
constexpr Gf kGf1 = {1};
constexpr Gf kD = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141,
                   0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7,
                   0xfe73, 0x2b6f, 0x6cee, 0x5203};
constexpr Gf kD2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283,
                    0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e,
                    0xfce7, 0x56df, 0xd9dc, 0x2406};
constexpr Gf kX = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525,
                   0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4,
                   0x53fe, 0xcd6e, 0x36d3, 0x2169};
constexpr Gf kY = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                   0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                   0x6666, 0x6666, 0x6666, 0x6666};
constexpr Gf kI = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f,
                   0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d,
                   0xdf0b, 0x4fc1, 0x2480, 0x2b83};

void SetGf(Gf o, const Gf a) {
  for (int i = 0; i < 16; ++i) o[i] = a[i];
}

void Car25519(Gf o) {
  for (int i = 0; i < 16; ++i) {
    o[i] += 1LL << 16;
    const int64_t c = o[i] >> 16;
    o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
    o[i] -= c << 16;
  }
}

void Sel25519(Gf p, Gf q, int b) {
  const int64_t c = ~(b - 1);
  for (int i = 0; i < 16; ++i) {
    const int64_t t = c & (p[i] ^ q[i]);
    p[i] ^= t;
    q[i] ^= t;
  }
}

void Pack25519(uint8_t o[32], const Gf n) {
  Gf m, t;
  SetGf(t, n);
  Car25519(t);
  Car25519(t);
  Car25519(t);
  for (int j = 0; j < 2; ++j) {
    m[0] = t[0] - 0xffed;
    for (int i = 1; i < 15; ++i) {
      m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
      m[i - 1] &= 0xffff;
    }
    m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
    const int b = static_cast<int>((m[15] >> 16) & 1);
    m[14] &= 0xffff;
    Sel25519(t, m, 1 - b);
  }
  for (int i = 0; i < 16; ++i) {
    o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
    o[2 * i + 1] = static_cast<uint8_t>(t[i] >> 8);
  }
}

void Unpack25519(Gf o, const uint8_t n[32]) {
  for (int i = 0; i < 16; ++i) {
    o[i] = static_cast<int64_t>(n[2 * i]) +
           (static_cast<int64_t>(n[2 * i + 1]) << 8);
  }
  o[15] &= 0x7fff;
}

void A(Gf o, const Gf a, const Gf b) {
  for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void Z(Gf o, const Gf a, const Gf b) {
  for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void M(Gf o, const Gf a, const Gf b) {
  int64_t t[31] = {};
  for (int i = 0; i < 16; ++i) {
    for (int j = 0; j < 16; ++j) {
      t[i + j] += a[i] * b[j];
    }
  }
  for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
  for (int i = 0; i < 16; ++i) o[i] = t[i];
  Car25519(o);
  Car25519(o);
}

void S(Gf o, const Gf a) { M(o, a, a); }

void Inv25519(Gf o, const Gf i) {
  Gf c;
  SetGf(c, i);
  for (int a = 253; a >= 0; --a) {
    S(c, c);
    if (a != 2 && a != 4) M(c, c, i);
  }
  SetGf(o, c);
}

void Pow2523(Gf o, const Gf i) {
  Gf c;
  SetGf(c, i);
  for (int a = 250; a >= 0; --a) {
    S(c, c);
    if (a != 1) M(c, c, i);
  }
  SetGf(o, c);
}

bool Neq25519(const Gf a, const Gf b) {
  uint8_t c[32], d[32];
  Pack25519(c, a);
  Pack25519(d, b);
  return std::memcmp(c, d, 32) != 0;
}

uint8_t Par25519(const Gf a) {
  uint8_t d[32];
  Pack25519(d, a);
  return d[0] & 1;
}

bool IsCanonicalY(const uint8_t p[32]) {
  static constexpr uint8_t kPrime[32] = {
      0xed, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f};
  uint8_t y[32];
  std::memcpy(y, p, 32);
  y[31] &= 0x7f;
  for (int i = 31; i >= 0; --i) {
    if (y[i] < kPrime[i]) return true;
    if (y[i] > kPrime[i]) return false;
  }
  return false;
}

bool IsCanonicalScalar(const uint8_t s[32]) {
  static constexpr uint8_t kOrderL[32] = {
      0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
      0xa2, 0xde, 0xf9, 0xde, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10};
  for (int i = 31; i >= 0; --i) {
    if (s[i] < kOrderL[i]) return true;
    if (s[i] > kOrderL[i]) return false;
  }
  return false;
}

void AddPoints(Gf p[4], const Gf q[4]) {
  Gf a, b, c, d, t, e, f, g, h;
  Z(a, p[1], p[0]);
  Z(t, q[1], q[0]);
  M(a, a, t);
  A(b, p[0], p[1]);
  A(t, q[0], q[1]);
  M(b, b, t);
  M(c, p[3], q[3]);
  M(c, c, kD2);
  M(d, p[2], q[2]);
  A(d, d, d);
  Z(e, b, a);
  Z(f, d, c);
  A(g, d, c);
  A(h, b, a);
  M(p[0], e, f);
  M(p[1], h, g);
  M(p[2], g, f);
  M(p[3], e, h);
}

void CswapPoints(Gf p[4], Gf q[4], int b) {
  for (int i = 0; i < 4; ++i) Sel25519(p[i], q[i], b);
}

void PackPoint(uint8_t r[32], const Gf p[4]) {
  Gf tx, ty, zi;
  Inv25519(zi, p[2]);
  M(tx, p[0], zi);
  M(ty, p[1], zi);
  Pack25519(r, ty);
  r[31] ^= static_cast<uint8_t>(Par25519(tx) << 7);
}

void ScalarMult(Gf p[4], const Gf q[4], const uint8_t s[32]) {
  SetGf(p[0], kGf0);
  SetGf(p[1], kGf1);
  SetGf(p[2], kGf1);
  SetGf(p[3], kGf0);
  Gf base[4];
  for (int i = 0; i < 4; ++i) SetGf(base[i], q[i]);
  for (int i = 255; i >= 0; --i) {
    const int b = (s[i / 8] >> (i & 7)) & 1;
    CswapPoints(p, base, b);
    AddPoints(base, p);
    AddPoints(p, p);
    CswapPoints(p, base, b);
  }
}

void ScalarBase(Gf p[4], const uint8_t s[32]) {
  Gf q[4];
  SetGf(q[0], kX);
  SetGf(q[1], kY);
  SetGf(q[2], kGf1);
  M(q[3], kX, kY);
  ScalarMult(p, q, s);
}

bool UnpackPoint(Gf r[4], const uint8_t p[32], bool negate_x) {
  if (!IsCanonicalY(p)) return false;
  Gf t, chk, num, den, den2, den4, den6;
  SetGf(r[2], kGf1);
  Unpack25519(r[1], p);
  S(num, r[1]);
  M(den, num, kD);
  Z(num, num, r[2]);
  A(den, r[2], den);
  S(den2, den);
  S(den4, den2);
  M(den6, den4, den2);
  M(t, den6, num);
  M(t, t, den);
  Pow2523(t, t);
  M(t, t, num);
  M(t, t, den);
  M(t, t, den);
  M(r[0], t, den);

  S(chk, r[0]);
  M(chk, chk, den);
  if (Neq25519(chk, num)) M(r[0], r[0], kI);
  S(chk, r[0]);
  M(chk, chk, den);
  if (Neq25519(chk, num)) return false;

  const uint8_t sign = static_cast<uint8_t>(p[31] >> 7);
  uint8_t x_packed[32];
  Pack25519(x_packed, r[0]);
  uint8_t any_nonzero = 0;
  for (int i = 0; i < 32; ++i) any_nonzero |= x_packed[i];
  if (any_nonzero == 0 && sign == 1) return false;

  const bool flip = negate_x ? (Par25519(r[0]) == sign)
                             : (Par25519(r[0]) != sign);
  if (flip) Z(r[0], kGf0, r[0]);
  M(r[3], r[0], r[1]);
  return true;
}

void ModL(uint8_t r[32], int64_t x[64]) {
  static constexpr uint8_t kL[32] = {
      0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
      0xa2, 0xde, 0xf9, 0xde, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10};
  for (int i = 63; i >= 32; --i) {
    int64_t carry = 0;
    for (int j = i - 32; j < i - 12; ++j) {
      x[j] += carry - 16 * x[i] * static_cast<int64_t>(kL[j - (i - 32)]);
      carry = (x[j] + 128) >> 8;
      x[j] -= carry * 256;
    }
    x[i - 12] += carry;
    x[i] = 0;
  }
  int64_t carry = 0;
  for (int j = 0; j < 32; ++j) {
    x[j] += carry - (x[31] >> 4) * static_cast<int64_t>(kL[j]);
    carry = x[j] >> 8;
    x[j] &= 255;
  }
  for (int j = 0; j < 32; ++j) {
    x[j] -= carry * static_cast<int64_t>(kL[j]);
  }
  for (int i = 0; i < 32; ++i) {
    x[i + 1] += x[i] >> 8;
    r[i] = static_cast<uint8_t>(x[i] & 255);
  }
}

void Reduce64ModL(uint8_t r[32], const uint8_t h[64]) {
  static constexpr uint8_t kL[32] = {
      0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
      0xa2, 0xde, 0xf9, 0xde, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10};
  int64_t x[64];
  for (int i = 0; i < 64; ++i) x[i] = static_cast<int64_t>(h[i]);
  ModL(r, x);
  if (!IsCanonicalScalar(r)) {
    int borrow = 0;
    for (int i = 0; i < 32; ++i) {
      const int diff = static_cast<int>(r[i]) - static_cast<int>(kL[i]) - borrow;
      borrow = diff < 0 ? 1 : 0;
      r[i] = static_cast<uint8_t>(diff + borrow * 256);
    }
  }
}

}  // namespace

void Sha512(const uint8_t* data, size_t len, uint8_t out[64]) {
  Sha512State state;
  if (len > 0 && data != nullptr) state.Update(data, len);
  state.Final(out);
}

bool VerifyEd25519(const uint8_t* msg, size_t msg_len, const uint8_t sig[64],
                   const uint8_t pub[32]) {
  if (sig == nullptr || pub == nullptr) return false;
  if (msg_len > 0 && msg == nullptr) return false;

  if (!IsCanonicalScalar(sig + 32)) return false;

  Gf neg_a[4];
  if (!UnpackPoint(neg_a, pub, /*negate_x=*/true)) return false;

  Gf r_check[4];
  if (!UnpackPoint(r_check, sig, /*negate_x=*/false)) return false;

  Sha512State sha;
  sha.Update(sig, 32);
  sha.Update(pub, 32);
  if (msg_len > 0) sha.Update(msg, msg_len);
  uint8_t h[64];
  sha.Final(h);
  uint8_t k[32];
  Reduce64ModL(k, h);

  Gf p[4], q[4];
  ScalarMult(p, neg_a, k);
  ScalarBase(q, sig + 32);
  AddPoints(p, q);

  uint8_t t[32];
  PackPoint(t, p);

  uint8_t diff = 0;
  for (int i = 0; i < 32; ++i) diff |= static_cast<uint8_t>(t[i] ^ sig[i]);
  return diff == 0;
}

}  // namespace fbmdr::license
