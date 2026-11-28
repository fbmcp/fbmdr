<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis -->
<!-- SPDX-License-Identifier: MIT -->

# AGENTS.md

Rules for humans and coding agents working on fbmdr.

## What this is

fbmdr (fast bare metal data reporter) is a C++17 library with a C11 API.
It reads JSON or NDJSON whose shape the user describes in a config, maps it to typed columns, and sends the rows to reporters (CSV, JSON, XLSX, SQLite, DuckDB, HTTP APIs, or custom reporters in C, C++ or C#).

## Build and test

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

- Sanitizers: `-DFBMDR_SANITIZE=ON` (ASan + UBSan) or `-DFBMDR_TSAN=ON` (ThreadSanitizer). Run ctest in both before changing threading, the pipeline or memory handling.
- DuckDB: `-DFBMDR_DUCKDB=ON` downloads libduckdb (or set `FBMDR_DUCKDB_DIR`).
- C# examples as a test: `-DFBMDR_TEST_DOTNET=ON` (needs the .NET SDK).
- Benchmark: `./build/bench/fbmdr-bench 2000000`.

## Layout

| Path | What |
|---|---|
| `include/fbmdr.h` | Public C API (contexts, reports, streaming, plugins). |
| `include/fbmdr_reporter.h` | Reporter ABI. The only contract between the core and any reporter. |
| `include/fbmdr.hpp` | Header-only C++ reporter SDK. Built-in reporters use it too. |
| `src/core/` | Arena, buffers, SIMD kernels, numbers/time, thread pool, mmap. |
| `src/json/` | Config DOM, paths, stage-1 scanner, record splitter, record mapper. |
| `src/encode/` | JSON/CSV/XML encoders, templates, file writer, parallel zip writer. |
| `src/pipeline.*` | Producer, parallel parse, ordered dispatch, back-pressure. |
| `src/reporters/<name>/` | Built-in reporters, one folder each, auto-registered by CMake. |
| `bindings/csharp/Fbmdr/` | C# SDK (host API and reporter base classes). |
| `examples/` | C example, configs, out-of-repo C++ plugin, C# plugin and host. |
| `tests/` | Unit, API, integration (Python, stdlib only) and C# tests. |
| `vendor/` | SQLite amalgamation and miniz, pinned (see `SOURCE.txt`). |

## Rules

- The reporter ABI (`fbmdr_reporter.h`) is stable. Only append fields to structs. Never reorder or remove them. Bump `FBMDR_REPORTER_ABI_VERSION` for any incompatible change, and update the C# mirror in `bindings/csharp/Fbmdr/Interop.cs` in the same change.
- No exceptions may cross the C API or the reporter ABI. Catch at the boundary and turn them into a status plus a message.
- The hot path (splitting, mapping, encoding) must not allocate per row. Use the batch arena, reused `Buf`s and the SIMD helpers in `src/core/simd.h`.
- Memory must stay bounded by `runtime.memory_budget_mb`, not by input size. Anything that holds batches or input must work with the chunk token scheme in `src/pipeline.cpp`.
- A new built-in reporter goes in `src/reporters/<name>/` with a `CMakeLists.txt` calling `fbmdr_add_reporter()` and a source ending in `FBMDR_BUILTIN_REPORTER(<name>, Class, caps)`. No other file changes.
- New dependencies: vendor small ones in `vendor/` with a `SOURCE.txt` (URL, version, checksum). Large ones must be optional CMake flags.
- Every behavior change needs a test in `tests/`. Bugs found in review get a regression test.
- Code style: 4-space indent, `snake_case` functions, `CamelCase` types, trailing `_` on members, comments explain why rather than what.
- Git: Conventional Commits (`feat:`, `fix:`, `refactor:`, `chore:`, `test:`, `docs:`). Do not commit or create branches unless asked to.
