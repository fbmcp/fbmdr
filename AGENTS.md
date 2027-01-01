# AGENTS.md

Mandatory instructions for coding and documentation agents working in `fbmdr`.

## Documentation Structure Rules

1. Keep `README.md` flat and starter-friendly: what `fbmdr` does, prerequisites, build/test commands, quick CLI usage, and a direct link to `[index.md](./index.md)`. Place detailed documentation under `docs/`.
2. Keep `index.md` updated whenever any documentation file is added, renamed, or removed. Every document in the repository must appear in `index.md` with a relative link and a one-sentence description.
3. Maintain `docs/architecture.md` for internal engine architecture and `docs/system-architecture.md` for `fbmcp-suite` integration.
4. Maintain one focused file per implemented feature under `docs/features/<feature>.md`.
5. No documents in code comments. Never name, link to, or cite a documentation file (`*.md`) in a code comment, docstring, or configuration-file comment. Write the reason in the comment itself. When you edit a comment that names one, remove the reference. Files the program reads or packages at run time are not documentation files.

## Source-of-Truth and Writing Rules

1. Treat executed code, public headers, build files (`CMakeLists.txt`, `cmake/*.cmake`, `*.csproj`), and scripts as the sole source of truth. Verify every option, default value, CLI flag, C symbol, and behavior directly against source code before documenting it.
2. Document only implemented behavior. Never write roadmaps, future ideas, speculative designs, or placeholders (`TODO`, `TBD`, `FIXME`, `planned`, `future`, `coming soon`, `left for later`).
3. Write technical, simple, direct, and grounded prose. Avoid marketing language and rhetorical padding (do not use phrases such as "not only ... but also ...", "seamlessly", "leverages", or "empowers").
4. When modifying code that changes options, APIs, reporters, build flags, or behavior, update the corresponding files in `docs/` and `index.md` in the same change.

## Repository Layout

- `include/` — Public headers: `fbmdr.h` (C11 core API), `fbmdr_reporter.h` (C11 reporter ABI v1 and host API), `fbmdr.hpp` (header-only C++17 reporter SDK).
- `src/` — Core implementation:
  - `src/core/` — Logging, arena/buffer memory accounting, number/timestamp parsing and formatting, SIMD byte-scanning kernels, memory-mapped file I/O, thread pool and synchronization primitives.
  - `src/json/` — Config DOM parser, JSONPath parser, stage-1 64-byte bitmask classifier, incremental `ElementScanner` and `navigate()`, single-pass trie `RecordMapper`.
  - `src/encode/` — JSON/CSV/XML/URL encoders, buffered `FileWriter`, `Template` engine, streaming `ZipWriter` and `Deflater`.
  - `src/license/` — Offline FBM1 Ed25519 license verifier (`C++20`), compiled-in public keys (`pubkeys.generated.h`), and runtime `Attest()`.
  - `src/reporters/` — Auto-discovered built-in reporters (`csv`, `duckdb`, `http`, `json`, `null`, `sqlite`, `xlsx`), each with its own `CMakeLists.txt`.
  - `src/fbmdr.cpp`, `src/pipeline.cpp`, `src/config.cpp`, `src/schema.cpp`, `src/batch.cpp`, `src/registry.cpp`, `src/host_api.cpp`, `src/http_client.cpp` — Core runtime and C API entry points.
- `bindings/csharp/Fbmdr/` — .NET 8 (`net8.0`, NativeAOT-compatible) C# SDK (`Fbmdr.csproj`).
- `tools/` — `fbmdr-cli` and `gen-data` executables.
- `bench/` — `fbmdr-bench` benchmark executable.
- `fuzz/` — `fbmdr_config_fuzzer` and `fbmdr_records_fuzzer` libFuzzer targets.
- `tests/` — Unit tests (`test_core`, `test_json`, `test_license`), public C API tests (`test_api`), C11 example (`example_report_c`), test plugins (`tests/plugins/`), Python integration suite (`integration.py`, `http_server.py`), and C# example test runner (`dotnet_examples.py`).
- `examples/` — Sample configs (`examples/configs/*.json`), C example (`examples/report.c`), C++ plugin (`examples/reporters/cpp_plugin`), C# host (`examples/reporters/csharp_host`), and C# NativeAOT plugin (`examples/reporters/csharp_plugin`).
- `vendor/` — Vendored `sqlite3` amalgamation and `miniz`.
- `cmake/` — `FbmdrHardening.cmake`, `FbmdrReporter.cmake`, `fbmdrConfig.cmake.in`.
- `scripts/` — `sign-manifest.mjs` and `verify-manifest.mjs` for `FBMINT1` integrity manifests.

## Format and Lint

- Run `scripts/lint.sh --fix` after every change; `scripts/lint.sh` must pass. The release pipeline runs it as the `lint` job, and `.githooks/pre-commit` runs it before a commit in clones where `git config core.hooksPath .githooks` is set.
- `scripts/lint.sh` uses fixed tool versions. It skips vendored and generated files.
- Run `scripts/scan.sh` before a release and after changing packages; it needs Docker and `uv`. It looks for secrets, packages with known weaknesses, and dangerous code. `.github/workflows/security.yml` runs it on pull requests, on `main`, every week and in the release pipeline. An exception (`.gitleaks.toml`, or a `nosemgrep` comment on the line) says why.

## Build and Test Commands

Standard Release build and test run:

```bash
export FBMDR_LICENSE="<FBM1 token>"
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Key CMake options from `CMakeLists.txt` and `cmake/`:

- `FBMDR_NATIVE` (default `ON`) — `-march=native` / `-mcpu=native`
- `FBMDR_CURL` (default `ON`) — build `libcurl` HTTP reporter and host `http_request` helper
- `FBMDR_DUCKDB` (default `OFF`) — build DuckDB reporter (`FBMDR_DUCKDB_DIR` for local `duckdb.h`/`libduckdb`, otherwise downloads v1.4.2)
- `FBMDR_HARDEN` (default `ON`) — stack protector, stack-clash protection, `FORTIFY_SOURCE=2`, full RELRO/noexecstack on Linux (disabled under sanitizers/fuzzers)
- `FBMDR_SANITIZE` (default `OFF`) — ASan + UBSan
- `FBMDR_TSAN` (default `OFF`) — ThreadSanitizer
- `FBMDR_BUILD_TESTS` (default `ON`), `FBMDR_BUILD_BENCH` (default `ON`), `FBMDR_BUILD_TOOLS` (default `ON`), `FBMDR_BUILD_FUZZERS` (default `OFF`)
- `FBMDR_TEST_DOTNET` (default `OFF`) — build and run C# examples in `ctest`
- `FBMDR_BUILD_EPOCH` — UTC Unix timestamp floor used for license clock-skew checks (defaults to configure-time UTC epoch)

Fuzzer build (Clang / Homebrew LLVM on macOS):

```bash
cmake -B build-fuzz -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFBMDR_BUILD_FUZZERS=ON -DFBMDR_SANITIZE=ON \
      -DFBMDR_NATIVE=OFF -DFBMDR_CURL=OFF -DFBMDR_BUILD_TESTS=OFF -DFBMDR_BUILD_BENCH=OFF -DFBMDR_BUILD_TOOLS=OFF
cmake --build build-fuzz --parallel
```

C# SDK build:

```bash
dotnet build bindings/csharp/Fbmdr/Fbmdr.csproj -c Release
```
