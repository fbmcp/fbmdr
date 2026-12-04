// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#ifndef FBMDR_SRC_LICENSE_ED25519_VERIFY_H_
#define FBMDR_SRC_LICENSE_ED25519_VERIFY_H_

#include <cstddef>
#include <cstdint>

namespace fbmdr::license {

// FIPS 180-4 SHA-512.
void Sha512(const uint8_t* data, size_t len, uint8_t out[64]);

// Strict RFC 8032 §5.1.7 Ed25519 signature verification.
bool VerifyEd25519(const uint8_t* msg, size_t msg_len, const uint8_t sig[64],
                   const uint8_t pub[32]);

}  // namespace fbmdr::license

#endif  // FBMDR_SRC_LICENSE_ED25519_VERIFY_H_
