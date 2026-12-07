// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "license/license.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "license/ed25519_verify.h"

#if defined(_WIN32)
#include <windows.h>  // NOMINMAX is set for the whole build (CMakeLists.txt).
#elif defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace fbmdr::license {
namespace {

constexpr int64_t kSecondsPerDay = 86400;
constexpr int64_t kClockSkewToleranceSeconds = 86400;
constexpr size_t kMaxLicenseFileBytes = 16384;

#ifdef FBMDR_BUILD_EPOCH
constexpr uint64_t kObfSeed =
    static_cast<uint64_t>(FBMDR_BUILD_EPOCH) ^ 0x739d25ab4e21f983ULL;
#else
constexpr uint64_t kObfSeed = 0x739d25ab4e21f983ULL;
#endif

template <size_t N, uint64_t Salt>
struct ObfStr {
  std::array<uint8_t, N> enc{};
  consteval ObfStr(const char (&s)[N]) {
    uint64_t k = Salt ^ (static_cast<uint64_t>(N) * 0x9e3779b97f4a7c15ULL);
    for (size_t idx = 0; idx < N; ++idx) {
      k ^= (k << 13);
      k ^= (k >> 7);
      k ^= (k << 17);
      const uint8_t mask = static_cast<uint8_t>(
          (k >> ((idx & 7U) * 8U)) ^ (idx * 0x5dU) ^ 0xa7U);
      enc[idx] = static_cast<uint8_t>(static_cast<uint8_t>(s[idx]) ^ mask);
    }
  }
  std::string Decode() const {
    std::string out(N > 0 ? N - 1 : 0, '\0');
    const volatile uint8_t* ep = enc.data();
    uint64_t k = Salt ^ (static_cast<uint64_t>(N) * 0x9e3779b97f4a7c15ULL);
    for (size_t idx = 0; idx < N; ++idx) {
      k ^= (k << 13);
      k ^= (k >> 7);
      k ^= (k << 17);
      if (idx + 1 < N) {
        const volatile uint8_t m = static_cast<uint8_t>(
            (k >> ((idx & 7U) * 8U)) ^ (idx * 0x5dU) ^ 0xa7U);
        out[idx] = static_cast<char>(ep[idx] ^ m);
      }
    }
    return out;
  }
};

#define FBMDR_OBF(salt, lit)                                                \
  ([]() -> std::string {                                                    \
    static constexpr ObfStr<sizeof(lit), (kObfSeed ^ uint64_t{salt})> v(    \
        lit);                                                               \
    return v.Decode();                                                      \
  }())

template <size_t N, uint64_t Salt>
struct MaskedBlob {
  std::array<uint8_t, N> masked{};
  std::array<uint8_t, N> mask{};
  consteval MaskedBlob(const std::array<uint8_t, N>& src) {
    uint64_t state = Salt ^ (static_cast<uint64_t>(N) * 0x9e3779b97f4a7c15ULL);
    for (size_t idx = 0; idx < N; ++idx) {
      state ^= (state << 13);
      state ^= (state >> 7);
      state ^= (state << 17);
      const uint8_t m = static_cast<uint8_t>(state ^ (idx * 0x3dU));
      mask[idx] = m;
      masked[idx] = static_cast<uint8_t>(src[idx] ^ m);
    }
  }
  void Decode(uint8_t* dst) const {
    const volatile uint8_t* mp = masked.data();
    const volatile uint8_t* sp = mask.data();
    for (size_t idx = 0; idx < N; ++idx) {
      dst[idx] = static_cast<uint8_t>(mp[idx] ^ sp[idx]);
    }
  }
};

struct MaskedKey {
  std::string_view kid;
  std::array<uint8_t, 32> masked_key{};
  std::array<uint8_t, 32> mask{};
};

template <size_t N>
consteval std::array<MaskedKey, N> BuildMaskedKeys(
    const std::array<PublicKeyEntry, N>& src) {
  std::array<MaskedKey, N> out{};
  for (size_t kidx = 0; kidx < N; ++kidx) {
    out[kidx].kid = src[kidx].kid;
    uint64_t state =
        kObfSeed ^ (static_cast<uint64_t>(kidx + 1U) * 0x9e3779b97f4a7c15ULL);
    for (size_t bidx = 0; bidx < 32; ++bidx) {
      state ^= (state << 13);
      state ^= (state >> 7);
      state ^= (state << 17);
      const uint8_t m = static_cast<uint8_t>(state ^ (bidx * 0x3dU));
      out[kidx].mask[bidx] = m;
      out[kidx].masked_key[bidx] =
          static_cast<uint8_t>(src[kidx].key[bidx] ^ m);
    }
  }
  return out;
}

constexpr std::array<std::string_view, 0> kRevokedJtis = {};

int DecodeB64UrlChar(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '-') return 62;
  if (c == '_') return 63;
  return -1;
}

bool Base64UrlDecode(std::string_view in, std::vector<uint8_t>& out) {
  out.clear();
  if (in.empty() || (in.size() % 4) == 1) return false;

  const size_t full_quads = in.size() / 4;
  const size_t rem = in.size() % 4;
  out.reserve(full_quads * 3 + (rem > 0 ? rem - 1 : 0));

  size_t i = 0;
  for (size_t q = 0; q < full_quads; ++q, i += 4) {
    const int d0 = DecodeB64UrlChar(static_cast<unsigned char>(in[i]));
    const int d1 = DecodeB64UrlChar(static_cast<unsigned char>(in[i + 1]));
    const int d2 = DecodeB64UrlChar(static_cast<unsigned char>(in[i + 2]));
    const int d3 = DecodeB64UrlChar(static_cast<unsigned char>(in[i + 3]));
    if (d0 < 0 || d1 < 0 || d2 < 0 || d3 < 0) return false;
    const uint32_t v = (static_cast<uint32_t>(d0) << 18) |
                       (static_cast<uint32_t>(d1) << 12) |
                       (static_cast<uint32_t>(d2) << 6) |
                       static_cast<uint32_t>(d3);
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(v & 0xff));
  }

  if (rem == 2) {
    const int d0 = DecodeB64UrlChar(static_cast<unsigned char>(in[i]));
    const int d1 = DecodeB64UrlChar(static_cast<unsigned char>(in[i + 1]));
    if (d0 < 0 || d1 < 0) return false;
    if ((d1 & 0x0f) != 0) return false;
    const uint32_t v =
        (static_cast<uint32_t>(d0) << 6) | static_cast<uint32_t>(d1);
    out.push_back(static_cast<uint8_t>(v >> 4));
  } else if (rem == 3) {
    const int d0 = DecodeB64UrlChar(static_cast<unsigned char>(in[i]));
    const int d1 = DecodeB64UrlChar(static_cast<unsigned char>(in[i + 1]));
    const int d2 = DecodeB64UrlChar(static_cast<unsigned char>(in[i + 2]));
    if (d0 < 0 || d1 < 0 || d2 < 0) return false;
    if ((d2 & 0x03) != 0) return false;
    const uint32_t v = (static_cast<uint32_t>(d0) << 12) |
                       (static_cast<uint32_t>(d1) << 6) |
                       static_cast<uint32_t>(d2);
    out.push_back(static_cast<uint8_t>(v >> 10));
    out.push_back(static_cast<uint8_t>((v >> 2) & 0xff));
  }
  return true;
}

struct ParsedPayload {
  int64_t v = 0;
  std::string kid;
  std::string jti;
  std::string product;
  std::string customer;
  int64_t iat = 0;
  int64_t nbf = 0;
  int64_t exp = 0;
  int64_t warn_days = 30;
  int64_t grace_days = 14;
  int64_t max_major = 0;
};

class JsonCursor {
 public:
  explicit JsonCursor(std::string_view src) : src_(src) {}

  void SkipWs() {
    while (pos_ < src_.size()) {
      const char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool Consume(char ch) {
    SkipWs();
    if (pos_ < src_.size() && src_[pos_] == ch) {
      ++pos_;
      return true;
    }
    return false;
  }

  bool AtEnd() {
    SkipWs();
    return pos_ == src_.size();
  }

  bool ParseString(std::string& out) {
    out.clear();
    SkipWs();
    if (pos_ >= src_.size() || src_[pos_] != '"') return false;
    ++pos_;
    while (pos_ < src_.size()) {
      const char c = src_[pos_++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) return false;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (pos_ >= src_.size()) return false;
      const char esc = src_[pos_++];
      switch (esc) {
        case '"':
        case '\\':
        case '/':
          out.push_back(esc);
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          uint32_t cp = 0;
          if (!ParseHex4(cp)) return false;
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (pos_ + 6 > src_.size() || src_[pos_] != '\\' ||
                src_[pos_ + 1] != 'u') {
              return false;
            }
            pos_ += 2;
            uint32_t low = 0;
            if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return false;
          }
          AppendUtf8(cp, out);
          break;
        }
        default:
          return false;
      }
    }
    return false;
  }

  bool ParseInt64(int64_t& out) {
    SkipWs();
    if (pos_ >= src_.size()) return false;
    bool neg = false;
    if (src_[pos_] == '-') {
      neg = true;
      ++pos_;
    }
    if (pos_ >= src_.size()) return false;
    if (src_[pos_] < '0' || src_[pos_] > '9') return false;
    if (src_[pos_] == '0' && pos_ + 1 < src_.size() && src_[pos_ + 1] >= '0' &&
        src_[pos_ + 1] <= '9') {
      return false;
    }
    uint64_t acc = 0;
    const uint64_t limit =
        neg ? static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ULL
            : static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
      const uint64_t d = static_cast<uint64_t>(src_[pos_++] - '0');
      if (acc > (limit - d) / 10) return false;
      acc = acc * 10 + d;
    }
    if (pos_ < src_.size() &&
        (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) {
      return false;
    }
    out = neg ? (acc == limit ? std::numeric_limits<int64_t>::min()
                              : -static_cast<int64_t>(acc))
              : static_cast<int64_t>(acc);
    return true;
  }

  bool SkipValue() {
    SkipWs();
    if (pos_ >= src_.size()) return false;
    const char c = src_[pos_];
    if (c == '"') {
      std::string dummy;
      return ParseString(dummy);
    }
    if (c == '{') {
      ++pos_;
      if (Consume('}')) return true;
      while (true) {
        std::string key;
        if (!ParseString(key) || !Consume(':') || !SkipValue()) return false;
        if (Consume('}')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (c == '[') {
      ++pos_;
      if (Consume(']')) return true;
      while (true) {
        if (!SkipValue()) return false;
        if (Consume(']')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (src_.substr(pos_).starts_with("true")) {
      pos_ += 4;
      return true;
    }
    if (src_.substr(pos_).starts_with("false")) {
      pos_ += 5;
      return true;
    }
    if (src_.substr(pos_).starts_with("null")) {
      pos_ += 4;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      if (src_[pos_] == '-') ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
        return false;
      }
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
        ++pos_;
      }
      if (pos_ < src_.size() && src_[pos_] == '.') {
        ++pos_;
        if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
          return false;
        }
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
          ++pos_;
        }
      }
      if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
        ++pos_;
        if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) {
          ++pos_;
        }
        if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
          return false;
        }
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
          ++pos_;
        }
      }
      return true;
    }
    return false;
  }

 private:
  bool ParseHex4(uint32_t& out) {
    if (pos_ + 4 > src_.size()) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = src_[pos_++];
      uint32_t d = 0;
      if (ch >= '0' && ch <= '9') {
        d = static_cast<uint32_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        d = static_cast<uint32_t>(ch - 'a' + 10);
      } else if (ch >= 'A' && ch <= 'F') {
        d = static_cast<uint32_t>(ch - 'A' + 10);
      } else {
        return false;
      }
      v = (v << 4) | d;
    }
    out = v;
    return true;
  }

  static void AppendUtf8(uint32_t cp, std::string& out) {
    if (cp <= 0x7f) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7ff) {
      out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp <= 0xffff) {
      out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
      out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
  }

  std::string_view src_;
  size_t pos_ = 0;
};

bool ParsePayloadJson(std::string_view json, ParsedPayload& out) {
  JsonCursor cur(json);
  if (!cur.Consume('{')) return false;
  if (cur.Consume('}')) return false;

  while (true) {
    std::string key;
    if (!cur.ParseString(key) || !cur.Consume(':')) return false;

    if (key == "v") {
      if (!cur.ParseInt64(out.v)) return false;
    } else if (key == "kid") {
      if (!cur.ParseString(out.kid)) return false;
    } else if (key == "jti") {
      if (!cur.ParseString(out.jti)) return false;
    } else if (key == "product") {
      if (!cur.ParseString(out.product)) return false;
    } else if (key == "customer") {
      if (!cur.ParseString(out.customer)) return false;
    } else if (key == "iat") {
      if (!cur.ParseInt64(out.iat)) return false;
    } else if (key == "nbf") {
      if (!cur.ParseInt64(out.nbf)) return false;
    } else if (key == "exp") {
      if (!cur.ParseInt64(out.exp)) return false;
    } else if (key == "warn_days") {
      if (!cur.ParseInt64(out.warn_days)) return false;
    } else if (key == "grace_days") {
      if (!cur.ParseInt64(out.grace_days)) return false;
    } else if (key == "max_major") {
      if (!cur.ParseInt64(out.max_major)) return false;
    } else {
      if (!cur.SkipValue()) return false;
    }

    if (cur.Consume('}')) break;
    if (!cur.Consume(',')) return false;
  }
  return cur.AtEnd();
}

bool IsBlankString(std::string_view s) {
  for (char c : s) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
  }
  return true;
}

std::string_view TrimAscii(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' ||
                        s.front() == '\r' || s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' ||
                        s.back() == '\r' || s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

fbmdr_status StatusForState(LicenseState state) {
  switch (state) {
    case LicenseState::kValid:
    case LicenseState::kExpiringSoon:
    case LicenseState::kGracePeriod:
      return FBMDR_OK;
    case LicenseState::kMissing:
      return FBMDR_ERR_LICENSE_MISSING;
    case LicenseState::kExpired:
      return FBMDR_ERR_LICENSE_EXPIRED;
    default:
      return FBMDR_ERR_LICENSE_INVALID;
  }
}

VerifiedLicense MakeResult(LicenseState state, const ParsedPayload* p = nullptr,
                           int64_t grace_end = 0) {
  VerifiedLicense res;
  res.info.state = state;
  res.info.usable =
      (state == LicenseState::kValid || state == LicenseState::kExpiringSoon ||
       state == LicenseState::kGracePeriod);
  res.info.in_grace = (state == LicenseState::kGracePeriod);
  res.info.expiring_soon = (state == LicenseState::kExpiringSoon);
  res.info.status = StatusForState(state);
  res.initially_usable = res.info.usable;
  res.initial_status = res.info.status;
  if (p != nullptr) {
    res.info.expires_at = p->exp;
    res.info.grace_ends_at = grace_end;
    res.info.max_major = static_cast<int>(p->max_major);
    res.info.customer = p->customer;
    res.info.license_id = p->jti;
    res.exp = p->exp;
    res.grace_end = grace_end;
  }
  return res;
}

std::optional<std::string> ReadFileText(std::string_view utf8_path) {
  if (utf8_path.empty()) return std::nullopt;
  std::filesystem::path p(
      std::u8string(reinterpret_cast<const char8_t*>(utf8_path.data()),
                    utf8_path.size()));
  std::error_code ec;
  if (!std::filesystem::is_regular_file(p, ec)) return std::nullopt;
  std::ifstream f(p, std::ios::binary);
  if (!f.is_open()) return std::nullopt;
  std::string out;
  char buf[1024];
  while (f.read(buf, sizeof(buf)) || f.gcount() > 0) {
    const size_t n = static_cast<size_t>(f.gcount());
    if (out.size() + n > kMaxLicenseFileBytes) return std::nullopt;
    out.append(buf, n);
  }
  return out;
}

std::vector<std::filesystem::path> DefaultCandidatePaths() {
  std::vector<std::filesystem::path> paths;
  const std::string lic_name = FBMDR_OBF(0x5101ULL, "fbmdr.lic");
  paths.emplace_back(lic_name);

#if defined(_WIN32)
  HMODULE mod = nullptr;
  if (GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&DefaultCandidatePaths), &mod)) {
    wchar_t buf[MAX_PATH];
    DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
      paths.push_back(std::filesystem::path(buf).parent_path() / lic_name);
    }
  }
  const std::string pd_env = FBMDR_OBF(0x5102ULL, "ProgramData");
  if (const char* pd = std::getenv(pd_env.c_str()); pd != nullptr && *pd != '\0') {
    const std::string vendor_dir = FBMDR_OBF(0x5103ULL, "fbm");
    paths.push_back(std::filesystem::path(pd) / vendor_dir / lic_name);
  }
#else
  Dl_info dl{};
  if (dladdr(reinterpret_cast<const void*>(&DefaultCandidatePaths), &dl) != 0 &&
      dl.dli_fname != nullptr) {
    paths.push_back(std::filesystem::path(dl.dli_fname).parent_path() /
                    lic_name);
  }
#if defined(__APPLE__)
  char exe_buf[4096];
  uint32_t exe_size = sizeof(exe_buf);
  if (_NSGetExecutablePath(exe_buf, &exe_size) == 0) {
    paths.push_back(std::filesystem::path(exe_buf).parent_path() / lic_name);
  }
#endif
  paths.emplace_back(FBMDR_OBF(0x5104ULL, "/etc/fbm/fbmdr.lic"));
#endif
  return paths;
}

}  // namespace

std::vector<PublicKeyEntry> DefaultPublicKeys() {
  static constexpr auto kMasked = BuildMaskedKeys(kProductionPublicKeys);
  std::vector<PublicKeyEntry> keys;
  keys.reserve(kMasked.size());
  for (size_t kidx = 0; kidx < kMasked.size(); ++kidx) {
    PublicKeyEntry entry{};
    entry.kid = kMasked[kidx].kid;
    const volatile uint8_t* mk = kMasked[kidx].masked_key.data();
    const volatile uint8_t* ms = kMasked[kidx].mask.data();
    for (size_t bidx = 0; bidx < 32; ++bidx) {
      entry.key[bidx] = static_cast<uint8_t>(mk[bidx] ^ ms[bidx]);
    }
    keys.push_back(entry);
  }
  return keys;
}

std::vector<std::string_view> RevokedJtis() {
  return std::vector<std::string_view>(kRevokedJtis.begin(), kRevokedJtis.end());
}

int64_t BuildEpochUnix() {
#ifdef FBMDR_BUILD_EPOCH
  return static_cast<int64_t>(FBMDR_BUILD_EPOCH);
#else
  return 0;
#endif
}

int64_t CurrentUnixSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

VerifiedLicense VerifyToken(std::string_view token,
                            std::string_view expected_product,
                            int current_major,
                            const std::vector<PublicKeyEntry>& keys,
                            int64_t now_unix, int64_t build_epoch_unix,
                            const std::vector<std::string_view>& revoked_jtis) {
  const std::string_view trimmed = TrimAscii(token);
  if (trimmed.empty()) return MakeResult(LicenseState::kMissing);

  const size_t dot1 = trimmed.find('.');
  if (dot1 == std::string_view::npos) {
    return MakeResult(LicenseState::kInvalidFormat);
  }
  const size_t dot2 = trimmed.find('.', dot1 + 1);
  if (dot2 == std::string_view::npos ||
      trimmed.find('.', dot2 + 1) != std::string_view::npos) {
    return MakeResult(LicenseState::kInvalidFormat);
  }

  const std::string_view prefix = trimmed.substr(0, dot1);
  const std::string_view payload_b64 = trimmed.substr(dot1 + 1, dot2 - dot1 - 1);
  const std::string_view sig_b64 = trimmed.substr(dot2 + 1);
  if (prefix != FBMDR_OBF(0x5105ULL, "FBM1")) {
    return MakeResult(LicenseState::kInvalidFormat);
  }

  std::vector<uint8_t> payload_bytes;
  std::vector<uint8_t> sig_bytes;
  if (!Base64UrlDecode(payload_b64, payload_bytes) ||
      !Base64UrlDecode(sig_b64, sig_bytes) || sig_bytes.size() != 64) {
    return MakeResult(LicenseState::kInvalidFormat);
  }

  ParsedPayload payload;
  const std::string_view payload_json(
      reinterpret_cast<const char*>(payload_bytes.data()),
      payload_bytes.size());
  if (!ParsePayloadJson(payload_json, payload)) {
    return MakeResult(LicenseState::kInvalidFormat);
  }

  if (payload.v != 1 || IsBlankString(payload.kid) ||
      IsBlankString(payload.jti) || IsBlankString(payload.product) ||
      IsBlankString(payload.customer) || payload.iat <= 0 || payload.nbf < 0 ||
      payload.exp < 0 || payload.warn_days < 0 || payload.grace_days < 0 ||
      payload.max_major < 0 ||
      payload.max_major > std::numeric_limits<int>::max()) {
    return MakeResult(LicenseState::kInvalidFormat);
  }

  const PublicKeyEntry* matched_key = nullptr;
  for (const PublicKeyEntry& entry : keys) {
    if (entry.kid == payload.kid) {
      matched_key = &entry;
      break;
    }
  }
  if (matched_key == nullptr) {
    return MakeResult(LicenseState::kUnknownKey, &payload);
  }

  const std::string_view signing_input = trimmed.substr(0, dot2);
  if (!VerifyEd25519(reinterpret_cast<const uint8_t*>(signing_input.data()),
                     signing_input.size(), sig_bytes.data(),
                     matched_key->key.data())) {
    return MakeResult(LicenseState::kInvalidSignature, &payload);
  }

  for (std::string_view rev : revoked_jtis) {
    if (rev == payload.jti) {
      return MakeResult(LicenseState::kRevoked, &payload);
    }
  }

  if (payload.product != expected_product) {
    return MakeResult(LicenseState::kWrongProduct, &payload);
  }

  if (static_cast<int64_t>(current_major) > payload.max_major) {
    return MakeResult(LicenseState::kUnsupportedVersion, &payload);
  }

  if ((build_epoch_unix > 0 &&
       now_unix < build_epoch_unix - kClockSkewToleranceSeconds) ||
      now_unix < payload.iat - kClockSkewToleranceSeconds) {
    return MakeResult(LicenseState::kClockSkew, &payload);
  }

  if (now_unix < payload.nbf) {
    return MakeResult(LicenseState::kNotYetValid, &payload);
  }

  if (payload.exp == 0) {
    return MakeResult(LicenseState::kValid, &payload, 0);
  }

  if (payload.grace_days >
      (std::numeric_limits<int64_t>::max() - payload.exp) / kSecondsPerDay) {
    return MakeResult(LicenseState::kInvalidFormat);
  }
  const int64_t grace_end = payload.exp + payload.grace_days * kSecondsPerDay;
  if (now_unix >= grace_end) {
    return MakeResult(LicenseState::kExpired, &payload, grace_end);
  }

  if (now_unix >= payload.exp) {
    return MakeResult(LicenseState::kGracePeriod, &payload, grace_end);
  }

  const int64_t warn_span =
      payload.warn_days > std::numeric_limits<int64_t>::max() / kSecondsPerDay
          ? std::numeric_limits<int64_t>::max()
          : payload.warn_days * kSecondsPerDay;
  const int64_t warn_start =
      payload.exp > warn_span ? payload.exp - warn_span : 0;
  if (now_unix >= warn_start) {
    return MakeResult(LicenseState::kExpiringSoon, &payload, grace_end);
  }

  return MakeResult(LicenseState::kValid, &payload, grace_end);
}

VerifiedLicense ResolveAndVerify(std::string_view explicit_text,
                                 std::string_view explicit_path) {
  std::string token;
  const std::string env_text_name = FBMDR_OBF(0x5106ULL, "FBMDR_LICENSE");
  const std::string env_file_name = FBMDR_OBF(0x5107ULL, "FBMDR_LICENSE_FILE");
  if (!explicit_text.empty()) {
    token.assign(explicit_text);
  } else if (!explicit_path.empty()) {
    std::optional<std::string> contents = ReadFileText(explicit_path);
    if (!contents.has_value()) return MakeResult(LicenseState::kMissing);
    token = std::move(*contents);
  } else if (const char* env_text = std::getenv(env_text_name.c_str());
             env_text != nullptr && *env_text != '\0') {
    token.assign(env_text);
  } else if (const char* env_path = std::getenv(env_file_name.c_str());
             env_path != nullptr && *env_path != '\0') {
    std::optional<std::string> contents = ReadFileText(env_path);
    if (!contents.has_value()) return MakeResult(LicenseState::kMissing);
    token = std::move(*contents);
  } else {
    bool found = false;
    for (const std::filesystem::path& candidate : DefaultCandidatePaths()) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(candidate, ec)) continue;
      std::ifstream f(candidate, std::ios::binary);
      if (!f.is_open()) continue;
      char buf[1024];
      while (f.read(buf, sizeof(buf)) || f.gcount() > 0) {
        const size_t n = static_cast<size_t>(f.gcount());
        if (token.size() + n > kMaxLicenseFileBytes) {
          token.clear();
          break;
        }
        token.append(buf, n);
      }
      found = true;
      break;
    }
    if (!found) return MakeResult(LicenseState::kMissing);
  }

  const std::vector<PublicKeyEntry> keys = DefaultPublicKeys();
  const std::string prod_name = FBMDR_OBF(0x5108ULL, "fbmdr");
  return VerifyToken(token, prod_name, FBMDR_VERSION_MAJOR, keys,
                     CurrentUnixSeconds(), BuildEpochUnix(), RevokedJtis());
}

VerifiedLicense VerifyWithDefaults(std::string_view token) {
  const std::string prod_name = FBMDR_OBF(0x5108ULL, "fbmdr");
  return VerifyToken(token, prod_name, FBMDR_VERSION_MAJOR,
                     DefaultPublicKeys(), CurrentUnixSeconds(),
                     BuildEpochUnix(), RevokedJtis());
}

fbmdr_status CheckCachedLicense(const VerifiedLicense& cached) {
  if (!cached.initially_usable) return cached.initial_status;
  if (cached.exp > 0 && CurrentUnixSeconds() >= cached.grace_end) {
    return FBMDR_ERR_LICENSE_EXPIRED;
  }
  return FBMDR_OK;
}

const char* StateMessage(LicenseState state) {
  switch (state) {
    case LicenseState::kValid: {
      static const std::string s = FBMDR_OBF(0x6201ULL, "license is valid");
      return s.c_str();
    }
    case LicenseState::kExpiringSoon: {
      static const std::string s = FBMDR_OBF(0x6202ULL, "license expires soon");
      return s.c_str();
    }
    case LicenseState::kGracePeriod: {
      static const std::string s =
          FBMDR_OBF(0x6203ULL, "license expired and is in its grace period");
      return s.c_str();
    }
    case LicenseState::kMissing: {
      static const std::string s = FBMDR_OBF(
          0x6204ULL,
          "no fbmdr license: set FBMDR_LICENSE or FBMDR_LICENSE_FILE, or put fbmdr.lic next to the program");
      return s.c_str();
    }
    case LicenseState::kInvalidFormat: {
      static const std::string s =
          FBMDR_OBF(0x6205ULL, "the fbmdr license is not a valid FBM1 token");
      return s.c_str();
    }
    case LicenseState::kUnknownKey: {
      static const std::string s =
          FBMDR_OBF(0x6206ULL, "the fbmdr license is signed with an unknown key");
      return s.c_str();
    }
    case LicenseState::kInvalidSignature: {
      static const std::string s =
          FBMDR_OBF(0x6207ULL, "the fbmdr license signature is invalid");
      return s.c_str();
    }
    case LicenseState::kWrongProduct: {
      static const std::string s =
          FBMDR_OBF(0x6208ULL, "the license is not for fbmdr");
      return s.c_str();
    }
    case LicenseState::kUnsupportedVersion: {
      static const std::string s = FBMDR_OBF(
          0x6209ULL, "the fbmdr license does not cover this major version");
      return s.c_str();
    }
    case LicenseState::kRevoked: {
      static const std::string s =
          FBMDR_OBF(0x620aULL, "the fbmdr license was revoked");
      return s.c_str();
    }
    case LicenseState::kClockSkew: {
      static const std::string s = FBMDR_OBF(
          0x620bULL, "the system clock is set before the license or build date");
      return s.c_str();
    }
    case LicenseState::kNotYetValid: {
      static const std::string s =
          FBMDR_OBF(0x620cULL, "the fbmdr license is not valid yet");
      return s.c_str();
    }
    case LicenseState::kExpired: {
      static const std::string s =
          FBMDR_OBF(0x620dULL, "the fbmdr license has expired");
      return s.c_str();
    }
  }
  static const std::string s_unk = FBMDR_OBF(0x620eULL, "unknown license state");
  return s_unk.c_str();
}

bool Attest(std::string_view version, const uint8_t nonce[32],
            uint8_t out_mac[64]) {
  if (nonce == nullptr || out_mac == nullptr) return false;

  static constexpr std::array<uint8_t, 32> kSelfTestPubRaw = {
      0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b, 0xfe,
      0xd3, 0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6,
      0x23, 0x25, 0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a};
  static constexpr std::array<uint8_t, 64> kSelfTestSigRaw = {
      0xe5, 0x56, 0x43, 0x00, 0xc3, 0x60, 0xac, 0x72, 0x90, 0x86, 0xe2,
      0xcc, 0x80, 0x6e, 0x82, 0x8a, 0x84, 0x87, 0x7f, 0x1e, 0xb8, 0xe5,
      0xd9, 0x74, 0xd8, 0x73, 0xe0, 0x65, 0x22, 0x49, 0x01, 0x55, 0x5f,
      0xb8, 0x82, 0x15, 0x90, 0xa3, 0x3b, 0xac, 0xc6, 0x1e, 0x39, 0x70,
      0x1c, 0xf9, 0xb4, 0x6b, 0xd2, 0x5b, 0xf5, 0xf0, 0x59, 0x5b, 0xbe,
      0x24, 0x65, 0x51, 0x41, 0x43, 0x8e, 0x7a, 0x10, 0x0b};

  static constexpr MaskedBlob<32, kObfSeed ^ 0x6101ULL> kTestPubMasked(
      kSelfTestPubRaw);
  static constexpr MaskedBlob<64, kObfSeed ^ 0x6102ULL> kTestSigMasked(
      kSelfTestSigRaw);

  uint8_t pub[32];
  uint8_t sig[64];
  kTestPubMasked.Decode(pub);
  kTestSigMasked.Decode(sig);

  if (!VerifyEd25519(nullptr, 0, sig, pub)) return false;
  sig[0] ^= 0x01U;
  if (VerifyEd25519(nullptr, 0, sig, pub)) return false;

  const std::vector<PublicKeyEntry> keys = DefaultPublicKeys();
  if (keys.empty()) return false;

  const std::string tag = FBMDR_OBF(0x6103ULL, "FBMATTEST1|fbmdr|");
  std::vector<uint8_t> msg;
  msg.reserve(tag.size() + version.size() + 1U + 32U + 32U);
  msg.insert(msg.end(), tag.begin(), tag.end());
  msg.insert(msg.end(), version.begin(), version.end());
  msg.push_back('|');
  msg.insert(msg.end(), nonce, nonce + 32);
  msg.insert(msg.end(), keys[0].key.begin(), keys[0].key.end());
  Sha512(msg.data(), msg.size(), out_mac);
  return true;
}

}  // namespace fbmdr::license
