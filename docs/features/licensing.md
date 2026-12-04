<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# Licensing

fbmdr needs a license token to run reports, like fbme and fbmp. Without a usable one, `fbmdr_report_file`, `fbmdr_report_buffer` and `fbmdr_stream_open` return `FBMDR_ERR_LICENSE_MISSING`, `FBMDR_ERR_LICENSE_INVALID` or `FBMDR_ERR_LICENSE_EXPIRED`, and `fbmdr_last_error(ctx)` says why. Creating a context, loading plugins and listing reporters work without a license. The token format and the tool that issues tokens live in the separate repository fbmcp-l (product `fbmdr`).

## The token

A token is one line of ASCII:

```text
FBM1.<base64url(payload JSON)>.<base64url(Ed25519 signature)>
```

The payload holds `kid`, `jti` (the license ID), `product` (`"fbmdr"`), `customer`, `iat`, `nbf`, `exp` (0 = perpetual), `warn_days` (default 30), `grace_days` (default 14) and `max_major`.

## Where fbmdr looks (`ResolveAndVerify`, `src/license/license.cpp`)

A new context looks once, at creation. The first source that is set wins:
1. The `FBMDR_LICENSE` environment variable: the token.
2. The `FBMDR_LICENSE_FILE` environment variable: a file path.
3. A file named `fbmdr.lic`, tried in this order: the current folder; the folder of the fbmdr library; on macOS the folder of the executable; then `/etc/fbm/fbmdr.lic` (macOS, Linux) or `%ProgramData%\fbm\fbmdr.lic` (Windows).

`fbmdr_ctx_set_license(ctx, path, text)` replaces it: the token text, else the file at `path`. Both `NULL` looks again as at creation. `fbmdr-cli --license FILE` calls it.

License files larger than 16 KB are ignored. Leading and trailing whitespace is trimmed.

## How it is checked (`VerifyToken`)

The same verifier as fbme and fbmp. The checks run in this order, and the first failure decides the state:

| Check | State on failure |
|---|---|
| Three dot-separated parts, prefix `FBM1`, strict base64url, a 64-byte signature, a JSON payload with `v = 1` and all required fields | `INVALID_FORMAT` (or `MISSING` if empty) |
| `kid` names a public key compiled into fbmdr | `UNKNOWN_KEY` |
| The Ed25519 signature over `FBM1.<payload>` is valid (RFC 8032, `src/license/ed25519_verify.cpp`) | `INVALID_SIGNATURE` |
| `jti` is not on the compiled-in revocation list | `REVOKED` |
| `product` is `"fbmdr"` | `WRONG_PRODUCT` |
| fbmdr's major version is at most `max_major` | `UNSUPPORTED_VERSION` |
| The clock is not more than one day before the build time or before `iat` | `CLOCK_SKEW` |
| Now is at or after `nbf` | `NOT_YET_VALID` |
| Now is before `exp` + `grace_days` | `EXPIRED` |

A token that passes is `VALID`, `EXPIRING_SOON` (within `warn_days` of `exp`) or `GRACE_PERIOD` (after `exp`, before the grace end). All three are usable. Missing maps to `FBMDR_ERR_LICENSE_MISSING`, expired to `FBMDR_ERR_LICENSE_EXPIRED`, every other failure to `FBMDR_ERR_LICENSE_INVALID`.

Each report then does one cheap check (`CheckCachedLicense`): if the token was usable and has an end date, it compares the clock with the grace end. So a long-running process stops reporting when its license runs out.

## Inspecting it

`fbmdr_ctx_license_info(ctx, &info)` and `fbmdr_verify_license(token, &info)` fill an `fbmdr_license_info` (set `info.size = sizeof(info)` first): state, usable, in grace, expiring soon, status, `max_major`, expiry, grace end, customer and license ID.

From C#: `ctx.SetLicense(path, text)`, `ctx.GetLicenseInfo()` and `FbmdrContext.VerifyLicense(token)` return an `FbmdrLicenseInfo`.

## Keys and builds

- Public keys are generated into `src/license/pubkeys.generated.h` by fbmcp-l (`export-pubkeys fbmdr`). Every build, test builds included, trusts only these real keys. No build trusts fbmcp-l's test keys.
- The license code is compiled as C++20 (`fbmdr_license` in `CMakeLists.txt`), like fbme's and fbmp's; the rest of fbmdr stays C++17.
- `FBMDR_BUILD_EPOCH` (CMake cache, default: the configure time) is the clock-skew floor.
- The tests need a real license. `tests/CMakeLists.txt` takes `FBMDR_LICENSE` at configure time (CI: the `FBMDR_LICENSE` GitHub secret), else `../fbmcp-l/fbmdr/issued/fbmcp-ci.lic`, and passes it to every test that reports as `FBMDR_LICENSE`. Without one, those tests fail.
- `tests/test_license.cpp` checks all golden vectors and the RFC 8032 Ed25519 vectors. It reads the test key from `testdata/license/vectors.json` (`testPublicKeyHex`) and gives it to the verifier itself. `testdata/license/expired.lic` is a real license that expired in January 2026.
- `fbmdr-bench` and the examples report too, so they need `FBMDR_LICENSE` (or `fbmdr.lic`) as well.
