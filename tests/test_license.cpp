// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// License tests: the verifier against fbmcp-l's golden vectors (signed with
// fbmcp-l's test key, read from the vectors file), and the C API with real
// licenses. No build trusts the test key: the usable license is a real one
// issued to "fbmcp CI" (FBMDR_LICENSE, set by tests/CMakeLists.txt), and the
// expired one is a real license that expired in January 2026.
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "fbmdr.h"
#include "json/dom.h"
#include "license/ed25519_verify.h"
#include "license/license.h"
#include "test.h"

using fbmdr::license::LicenseState;

static std::string slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static std::vector<uint8_t> hex(const std::string& h) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < h.size(); i += 2)
    out.push_back((uint8_t)std::strtoul(h.substr(i, 2).c_str(), nullptr, 16));
  return out;
}

static LicenseState state_named(const std::string& n) {
  static const char* names[] = {"Valid",
                                "ExpiringSoon",
                                "GracePeriod",
                                "Missing",
                                "InvalidFormat",
                                "UnknownKey",
                                "InvalidSignature",
                                "WrongProduct",
                                "UnsupportedVersion",
                                "Revoked",
                                "ClockSkew",
                                "NotYetValid",
                                "Expired"};
  for (int i = 0; i < 13; ++i)
    if (n == names[i]) return (LicenseState)i;
  std::fprintf(stderr, "    unknown state name %s\n", n.c_str());
  ++t::failures();
  return LicenseState::kMissing;
}

static fbmdr::Value vectors() {
  std::string text =
      slurp(std::string(FBMDR_TESTDATA_DIR) + "/license/vectors.json");
  return fbmdr::parse_json(text.data(), text.size(), "vectors.json");
}

static std::string vector_token(const fbmdr::Value& v,
                                const std::string& name) {
  for (const fbmdr::Value& c : v.get("cases")->items())
    if (c.get_string("name") == name) return c.get_string("token");
  return {};
}

static std::string real_license() {
  const char* env = std::getenv("FBMDR_LICENSE");
  return env ? env : "";
}

static std::string expired_license() {
  return slurp(std::string(FBMDR_TESTDATA_DIR) + "/license/expired.lic");
}

TEST(ed25519_rfc8032_vectors) {
  struct Vec {
    const char *pub, *msg, *sig;
  };
  static const Vec vecs[] = {
      {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
       "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
       "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
      {"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
       "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
       "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
      {"fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
       "af82",
       "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
       "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
  };
  for (const Vec& v : vecs) {
    std::vector<uint8_t> pub = hex(v.pub), msg = hex(v.msg), sig = hex(v.sig);
    CHECK(fbmdr::license::VerifyEd25519(msg.data(), msg.size(), sig.data(),
                                        pub.data()));
    std::vector<uint8_t> bad = sig;
    bad[10] ^= 0x01;
    CHECK(!fbmdr::license::VerifyEd25519(msg.data(), msg.size(), bad.data(),
                                         pub.data()));
    std::vector<uint8_t> non_canonical = sig;
    non_canonical[63] = 0xff;
    CHECK(!fbmdr::license::VerifyEd25519(msg.data(), msg.size(),
                                         non_canonical.data(), pub.data()));
  }
}

TEST(matches_all_golden_vectors) {
  fbmdr::Value v = vectors();
  CHECK_EQ(v.get_string("product"), std::string("fbmdr"));
  const int major = (int)v.get("currentMajor")->as_int();
  const int64_t now = v.get("nowUnix")->as_int();
  const int64_t epoch = v.get("buildEpochUnix")->as_int();
  // The test key that signs the vectors, read from the vectors file. The
  // library never trusts it.
  fbmdr::license::PublicKeyEntry key{};
  const std::string kid = v.get_string("testKid");
  key.kid = kid;
  std::vector<uint8_t> pub = hex(v.get_string("testPublicKeyHex"));
  CHECK_EQ(pub.size(), (size_t)32);
  std::memcpy(key.key.data(), pub.data(), 32);
  std::vector<std::string> revoked_store;
  std::vector<std::string_view> revoked;
  for (const fbmdr::Value& r : v.get("revokedJtis")->items())
    revoked_store.push_back(r.as_string());
  for (const std::string& r : revoked_store) revoked.push_back(r);

  int count = 0;
  for (const fbmdr::Value& c : v.get("cases")->items()) {
    const fbmdr::Value* major_override = c.get("currentMajorOverride");
    const fbmdr::Value* now_override = c.get("nowUnixOverride");
    LicenseState expected = state_named(c.get_string("expectedState"));
    fbmdr::license::VerifiedLicense res = fbmdr::license::VerifyToken(
        c.get_string("token"), "fbmdr",
        major_override ? (int)major_override->as_int() : major, {key},
        now_override ? now_override->as_int() : now, epoch, revoked);
    if (res.info.state != expected)
      std::fprintf(stderr, "    vector %s\n", c.get_string("name").c_str());
    CHECK_EQ((int)res.info.state, (int)expected);
    ++count;
  }
  CHECK(count >= 17);
}

TEST(the_library_trusts_only_real_keys) {
  fbmdr::Value v = vectors();
  for (const fbmdr::license::PublicKeyEntry& k :
       fbmdr::license::DefaultPublicKeys())
    CHECK(std::string(k.kid) != v.get_string("testKid"));
  // A license signed with fbmcp-l's test key is an unknown key to every build.
  fbmdr::license::VerifiedLicense res =
      fbmdr::license::VerifyWithDefaults(vector_token(v, "valid_perpetual"));
  CHECK_EQ((int)res.info.state, (int)LicenseState::kUnknownKey);
}

TEST(verify_license_reports_real_licenses) {
  const std::string real = real_license();
  CHECK(!real.empty());
  fbmdr_license_info info;
  std::memset(&info, 0, sizeof(info));
  info.size = sizeof(info);
  CHECK_EQ(fbmdr_verify_license(real.c_str(), &info), FBMDR_OK);
  CHECK(info.usable != 0);
  CHECK_EQ(info.status, (int32_t)FBMDR_OK);
  CHECK(std::strlen(info.customer) > 0);
  CHECK(std::strncmp(info.license_id, "lic_", 4) == 0);

  std::memset(&info, 0, sizeof(info));
  info.size = sizeof(info);
  CHECK_EQ(fbmdr_verify_license(expired_license().c_str(), &info), FBMDR_OK);
  CHECK_EQ(info.state, (int32_t)FBMDR_LICENSE_STATE_EXPIRED);
  CHECK_EQ(info.status, (int32_t)FBMDR_ERR_LICENSE_EXPIRED);
  CHECK(info.usable == 0);

  info.size = 4;  // too small
  CHECK_EQ(fbmdr_verify_license(real.c_str(), &info), FBMDR_ERR_INVALID_ARG);
}

TEST(reports_need_a_usable_license) {
  const std::string cfg =
      "{\"input\":{\"records\":\"\",\"fields\":[{\"name\":\"id\",\"type\":"
      "\"int64\"}]},"
      "\"reporters\":[{\"type\":\"csv\",\"path\":\"" +
      std::string(FBMDR_TEST_TMP) + "/license.csv\"}]}";
  const std::string in = "{\"id\":1}\n{\"id\":2}\n";
  fbmdr_ctx* ctx = nullptr;
  CHECK_EQ(fbmdr_ctx_create_from_config(cfg.data(), cfg.size(), &ctx),
           FBMDR_OK);
  if (!ctx) return;

  // The context found FBMDR_LICENSE at creation.
  fbmdr_stats st;
  CHECK_EQ(fbmdr_report_buffer(ctx, in.data(), in.size(), &st), FBMDR_OK);
  CHECK_EQ(st.rows_out, (uint64_t)2);

  CHECK_EQ(fbmdr_ctx_set_license(ctx, nullptr, expired_license().c_str()),
           FBMDR_ERR_LICENSE_EXPIRED);
  CHECK_EQ(fbmdr_report_buffer(ctx, in.data(), in.size(), &st),
           FBMDR_ERR_LICENSE_EXPIRED);
  CHECK(std::strstr(fbmdr_last_error(ctx), "expired") != nullptr);
  fbmdr_stream* s = nullptr;
  CHECK_EQ(fbmdr_stream_open(ctx, &s), FBMDR_ERR_LICENSE_EXPIRED);
  CHECK(s == nullptr);

  CHECK_EQ(
      fbmdr_ctx_set_license(
          ctx, (std::string(FBMDR_TEST_TMP) + "/no-such.lic").c_str(), nullptr),
      FBMDR_ERR_LICENSE_MISSING);
  CHECK_EQ(fbmdr_report_buffer(ctx, in.data(), in.size(), &st),
           FBMDR_ERR_LICENSE_MISSING);

  const std::string test_signed = vector_token(vectors(), "valid_perpetual");
  CHECK_EQ(fbmdr_ctx_set_license(ctx, nullptr, test_signed.c_str()),
           FBMDR_ERR_LICENSE_INVALID);
  fbmdr_license_info info;
  std::memset(&info, 0, sizeof(info));
  info.size = sizeof(info);
  CHECK_EQ(fbmdr_ctx_license_info(ctx, &info), FBMDR_OK);
  CHECK_EQ(info.state, (int32_t)FBMDR_LICENSE_STATE_UNKNOWN_KEY);

  // A license file path works too.
  const std::string path = std::string(FBMDR_TEST_TMP) + "/fbmdr.lic";
  {
    std::ofstream out(path, std::ios::binary);
    out << real_license() << "\n";
  }
  CHECK_EQ(fbmdr_ctx_set_license(ctx, path.c_str(), nullptr), FBMDR_OK);
  CHECK_EQ(fbmdr_report_buffer(ctx, in.data(), in.size(), &st), FBMDR_OK);
  CHECK_EQ(fbmdr_ctx_license_info(ctx, &info), FBMDR_OK);
  CHECK(info.usable != 0);
  fbmdr_ctx_free(ctx);
}

int main(int argc, char** argv) { return t::run_all(argc, argv); }
