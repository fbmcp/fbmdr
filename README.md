# fbmdr

`fbmdr` (fast bare metal data reporter, v4.0.0) is a native C++17 streaming JSON/NDJSON-to-columnar data reporting library and CLI. It maps JSON records into typed columnar batches using a single-pass key trie and SIMD scanning, then fans batches out across built-in and plugin reporters under a bounded memory budget.

For the full documentation map, see [index.md](./index.md).

## What It Does

- Parses JSON arrays, nested JSON envelopes, and NDJSON/JSONL inputs from memory-mapped files, in-memory buffers, or arbitrary byte streams.
- Extracts typed columns (`bool`, `int32`, `int64`, `float32`, `float64`, `timestamp`, `string`, `json`) in a single pass with configurable defaults and row error policies (`skip`, `null`, `fail`).
- Fans out columnar batches concurrently to one or more reporters: built-in `csv`, `json`, `sqlite`, `xlsx`, `http` (optional via `libcurl`), `duckdb` (optional), and `null`, plus C, C++, and C# NativeAOT plugins.
- Exposes a pure C11 shared-library API (`include/fbmdr.h`), a header-only C++17 reporter SDK (`include/fbmdr.hpp`), and .NET 8 NativeAOT-compatible C# bindings (`bindings/csharp/Fbmdr`).
- Enforces offline Ed25519 FBM1 licensing (`fbmcp-l`, product `fbmdr`) before running reports.

## Prerequisites

- CMake >= 3.20
- C11 and C++17/C++20 compiler (Clang or GCC; `src/license/` compiles as C++20)
- `libcurl` development headers when `FBMDR_CURL=ON` (default)
- Optional: Python 3 for integration tests, .NET 8 SDK for `bindings/csharp/Fbmdr` and C# examples, `libduckdb` (auto-downloaded or local) when `FBMDR_DUCKDB=ON`
- A valid `fbmdr` FBM1 license (`FBMDR_LICENSE`, `FBMDR_LICENSE_FILE`, or `fbmdr.lic`) to run reports and report-executing tests

## Build and Test

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Run tests (set `FBMDR_LICENSE` before configuring so report tests have a license):

```bash
export FBMDR_LICENSE="<FBM1 token>"
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Common CMake options:

- `-DFBMDR_CURL=OFF` — disable `libcurl` and the `http` reporter
- `-DFBMDR_DUCKDB=ON` — enable the `duckdb` reporter (downloads `libduckdb` 1.4.2 unless `-DFBMDR_DUCKDB_DIR` is set)
- `-DFBMDR_NATIVE=OFF` — disable `-march=native` / `-mcpu=native` for portable builds
- `-DFBMDR_SANITIZE=ON` / `-DFBMDR_TSAN=ON` — build with ASan+UBSan or TSan
- `-DFBMDR_TEST_DOTNET=ON` — enable the C# example tests (requires .NET SDK)

## Quick CLI Usage

```bash
./build/gen-data --rows 10000 --format ndjson --out sample.ndjson
./build/fbmdr-cli --config examples/configs/csv.json --input sample.ndjson
cat sample.ndjson | ./build/fbmdr-cli --config examples/configs/csv.json --stdin
./build/fbmdr-cli --config examples/configs/csv.json --list-reporters
```

## Format and Lint

```bash
scripts/lint.sh                        # check every source file (needs uv)
scripts/lint.sh --fix                  # fix what the tools can fix
git config core.hooksPath .githooks    # once per clone: run the check before every commit
```

## Documentation

See [index.md](./index.md) for architecture guides, suite integration details, and per-feature references.
