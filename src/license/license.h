// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// fbmdr's offline license check (FBM1 tokens, fbmcp-l).
// This header is C++17; license.cpp is compiled as C++20.

#ifndef FBMDR_SRC_LICENSE_LICENSE_H_
#define FBMDR_SRC_LICENSE_LICENSE_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fbmdr.h"
#include "license/pubkeys.generated.h"

namespace fbmdr::license {

// Same values as fbmdr_license_state.
enum class LicenseState : uint8_t {
  kValid = 0,
  kExpiringSoon = 1,
  kGracePeriod = 2,
  kMissing = 3,
  kInvalidFormat = 4,
  kUnknownKey = 5,
  kInvalidSignature = 6,
  kWrongProduct = 7,
  kUnsupportedVersion = 8,
  kRevoked = 9,
  kClockSkew = 10,
  kNotYetValid = 11,
  kExpired = 12,
};

struct LicenseInfo {
  LicenseState state = LicenseState::kMissing;
  bool usable = false;
  bool in_grace = false;
  bool expiring_soon = false;
  int64_t expires_at = 0;     // UTC epoch seconds; 0 = perpetual.
  int64_t grace_ends_at = 0;  // UTC epoch seconds; 0 = none/perpetual.
  int max_major = 0;
  std::string customer;
  std::string license_id;
  fbmdr_status status = FBMDR_ERR_LICENSE_MISSING;  // FBMDR_OK or FBMDR_ERR_LICENSE_*.
};

struct VerifiedLicense {
  LicenseInfo info;
  int64_t exp = 0;
  int64_t grace_end = 0;
  bool initially_usable = false;
  fbmdr_status initial_status = FBMDR_ERR_LICENSE_MISSING;
};

// Returns the compiled-in production keys. No build trusts fbmcp-l's test keys.
std::vector<PublicKeyEntry> DefaultPublicKeys();

// Returns the compiled-in revoked license IDs.
std::vector<std::string_view> RevokedJtis();

// Returns the build-time UTC epoch floor (0 if unset).
int64_t BuildEpochUnix();

// Returns current UTC time in seconds since the Unix epoch.
int64_t CurrentUnixSeconds();

// Verifies an FBM1 license token against an explicit key set and clock.
VerifiedLicense VerifyToken(std::string_view token,
                            std::string_view expected_product,
                            int current_major,
                            const std::vector<PublicKeyEntry>& keys,
                            int64_t now_unix, int64_t build_epoch_unix,
                            const std::vector<std::string_view>& revoked_jtis);

// Verifies a token with the compiled-in keys and the current clock.
VerifiedLicense VerifyWithDefaults(std::string_view token);

// Finds and verifies the license: explicit text, explicit path, FBMDR_LICENSE,
// FBMDR_LICENSE_FILE, then fbmdr.lic in the working directory, next to the
// library, next to the program (macOS), %ProgramData%\fbm (Windows) or /etc/fbm.
VerifiedLicense ResolveAndVerify(std::string_view explicit_text,
                                 std::string_view explicit_path);

// O(1) check before each report: FBMDR_OK or FBMDR_ERR_LICENSE_*.
fbmdr_status CheckCachedLicense(const VerifiedLicense& cached);

// Human readable reason for a license state, for fbmdr_last_error().
const char* StateMessage(LicenseState state);

// Computes an integrity attestation digest binding runtime crypto self-tests,
// unmasked key material, library version, and caller nonce.
bool Attest(std::string_view version, const uint8_t nonce[32],
            uint8_t out_mac[64]);

}  // namespace fbmdr::license

#endif  // FBMDR_SRC_LICENSE_LICENSE_H_
