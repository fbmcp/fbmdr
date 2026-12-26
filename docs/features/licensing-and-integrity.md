# Licensing and Integrity

`fbmdr` enforces offline Ed25519 FBM1 licensing (`fbmcp-l`, product `fbmdr`) and provides runtime library attestation and release manifest signing. Implementation: [src/license/license.h](../../src/license/license.h), [src/license/license.cpp](../../src/license/license.cpp), [src/license/ed25519_verify.cpp](../../src/license/ed25519_verify.cpp), [scripts/sign-manifest.mjs](../../scripts/sign-manifest.mjs), [scripts/verify-manifest.mjs](../../scripts/verify-manifest.mjs).

## License Lookup Order

When `fbmdr_ctx_create_from_config*` runs (or `fbmdr_ctx_set_license(ctx, NULL, NULL)` is called), `ResolveAndVerify()` searches in this order:

1. Explicit token text (when passed to `fbmdr_ctx_set_license`)
2. Explicit file path (when passed to `fbmdr_ctx_set_license`)
3. `FBMDR_LICENSE` environment variable (raw token text)
4. `FBMDR_LICENSE_FILE` environment variable (path to `.lic` file)
5. `fbmdr.lic` in the current working directory
6. `fbmdr.lic` next to the `libfbmdr` shared library
7. `fbmdr.lic` next to the host executable (macOS)
8. `%ProgramData%\fbm\fbmdr.lic` (Windows) or `/etc/fbm/fbmdr.lic` (POSIX)

## Offline Verification Rules

- Verifies Ed25519 signatures against the production public keys compiled into `src/license/pubkeys.generated.h` (no build trusts test keys).
- Checks token format, key ID, product (`"fbmdr"`), major version (`max_major >= 4`), compiled-in revoked JTI list, clock-skew floor (`FBMDR_BUILD_EPOCH`), `not_before`, `expires_at` (`0` = perpetual), and grace period (`grace_ends_at`).
- Usable states (`usable != 0`, `status == FBMDR_OK`): `FBMDR_LICENSE_STATE_VALID`, `FBMDR_LICENSE_STATE_EXPIRING_SOON`, and `FBMDR_LICENSE_STATE_GRACE_PERIOD`.
- Unusable states map to `FBMDR_ERR_LICENSE_MISSING`, `FBMDR_ERR_LICENSE_INVALID`, or `FBMDR_ERR_LICENSE_EXPIRED`.
- Every `fbmdr_report_file`, `fbmdr_report_buffer`, and `fbmdr_stream_open` call executes `CheckCachedLicense()` in O(1) time before starting the pipeline.

## C and C# License APIs

- C (`include/fbmdr.h`): `fbmdr_ctx_set_license(ctx, path, text)`, `fbmdr_ctx_license_info(ctx, &info)`, `fbmdr_verify_license(token, &info)`.
- C# (`FbmdrContext`): `SetLicense(path, text)`, `GetLicenseInfo()`, `FbmdrContext.VerifyLicense(token)` returning `FbmdrLicenseInfo`.

## Runtime Attestation (`fbmdr_attest`)

```c
int fbmdr_attest(const uint8_t nonce[32], uint8_t out_mac[64]);
```

Computes a 64-byte attestation digest binding runtime cryptographic self-tests, unmasked key material, `fbmdr_version()`, and the caller-supplied 32-byte `nonce`. Returns `FBMDR_OK` on success or `FBMDR_ERR_INVALID_ARG` on invalid arguments.

## Release Manifest Signing (`FBMINT1`)

- `scripts/sign-manifest.mjs --dir <package_dir> --product fbmdr --version <ver>` hashes every file in `<package_dir>` with SHA-512 (rejecting `.pdb` and `.dSYM/` debug artifacts), signs `FBMINT1.<base64url(payload)>` with Ed25519 using `INTEGRITY_SIGNING_KEY` and `INTEGRITY_KEY_ID`, and writes `integrity.json`.
- `scripts/verify-manifest.mjs` verifies the signature and file hashes against `integrity.json`.
