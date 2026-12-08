<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis -->
<!-- SPDX-License-Identifier: MIT -->

# fbmdr

**Fast bare metal data reporter.** A C++17 library with a C11 API.
It reads JSON or NDJSON with a structure you describe, turns it into typed columns, and writes the rows to CSV, JSON, XLSX, SQLite, DuckDB, any HTTP API, or your own reporters in C, C++ or C#.
Memory stays bounded however large the input is, and every core is used.

## Build and test

Requirements: CMake 3.20+, a C++17 compiler, libcurl (for the HTTP reporter). SQLite and miniz are vendored.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /usr/local     # optional
```

| CMake option | Default | Meaning |
|---|---|---|
| `FBMDR_NATIVE` | ON | Optimize for this CPU. Turn off for portable binaries. |
| `FBMDR_CURL` | ON | HTTP reporter and the host HTTP helper. |
| `FBMDR_DUCKDB` | OFF | DuckDB reporter (downloads libduckdb unless `FBMDR_DUCKDB_DIR` is set). |
| `FBMDR_REPORTER_<NAME>` | ON | Turn single built-in reporters off, e.g. `FBMDR_REPORTER_XLSX`. |
| `FBMDR_SANITIZE` / `FBMDR_TSAN` | OFF | ASan + UBSan / ThreadSanitizer builds. |
| `FBMDR_HARDEN` | ON | Exploit mitigations: stack protector, `_FORTIFY_SOURCE`, stack clash probes, full RELRO on Linux, Control Flow Guard on Windows (`cmake/FbmdrHardening.cmake`). Off in sanitizer and fuzzer builds. |
| `FBMDR_BUILD_FUZZERS` | OFF | libFuzzer targets for the config parser and the JSON records input (clang; `fuzz/CMakeLists.txt` says how to run them). |
| `FBMDR_BUILD_TESTS`, `FBMDR_BUILD_BENCH`, `FBMDR_BUILD_TOOLS` | ON | Tests, `fbmdr-bench`, `fbmdr-cli` and `gen-data`. |
| `FBMDR_TEST_DOTNET` | OFF | Also test the C# examples (needs the .NET SDK). |

Reports need an fbmdr license (fbmcp-l, product `fbmdr`): set `FBMDR_LICENSE` to the token, `FBMDR_LICENSE_FILE` to a file, or put `fbmdr.lic` next to the program ([docs/features/licensing.md](docs/features/licensing.md)).
The tests use a real license: set `FBMDR_LICENSE` before configuring.

The build produces `libfbmdr` (shared), `libfbmdr_static` and the tools.

## Run

```json
{
  "input": {
    "records": "$.data.items[*]",
    "fields": [
      { "name": "id",     "type": "int64", "required": true },
      { "name": "user",   "path": "$.user.name" },
      { "name": "ts",     "type": "timestamp" },
      { "name": "amount", "type": "float64", "default": 0 }
    ]
  },
  "reporters": [
    { "type": "csv",    "path": "out/report.csv" },
    { "type": "sqlite", "path": "out/report.db", "mode": "replace" }
  ]
}
```

```sh
fbmdr-cli --config report.json --input data.json
cat data.ndjson | fbmdr-cli --config report.json --stdin
gen-data --rows 1000000 --format json --out data.json     # synthetic input
./build/bench/fbmdr-bench                                  # throughput on this machine
```

From C: `fbmdr_ctx_create_from_config_file()`, then `fbmdr_report_file()`, `fbmdr_report_buffer()` or the `fbmdr_stream_*` calls (`include/fbmdr.h`, `examples/report.c`).
More configs are in `examples/configs/`.

## Documentation

- [docs/architecture.md](docs/architecture.md): fbmdr's modules and how they connect.
- [docs/data-flow.md](docs/data-flow.md): one input followed from bytes to output files.
- Features
  - [docs/features/input-and-schema.md](docs/features/input-and-schema.md): config file, `runtime`, `input`, field types, nulls and row errors.
  - [docs/features/file-reporters.md](docs/features/file-reporters.md): `csv`, `json`, `xlsx`, `sqlite`, `duckdb`, `null`.
  - [docs/features/http-reporter.md](docs/features/http-reporter.md): the `http` reporter.
  - [docs/features/c-api.md](docs/features/c-api.md): the C API, streaming, stats, C# wrapper.
  - [docs/features/custom-reporters.md](docs/features/custom-reporters.md): the reporter ABI, C++ and C# SDKs, plugins.
  - [docs/features/cli-and-tools.md](docs/features/cli-and-tools.md): `fbmdr-cli` and `gen-data`.
  - [docs/features/licensing.md](docs/features/licensing.md): the license every report needs.
- Performance
  - [docs/performance/benchmarks.md](docs/performance/benchmarks.md): `fbmdr-bench`, measured numbers and what they mean.
  - [docs/performance/bounded-memory.md](docs/performance/bounded-memory.md): chunk tokens, mmap page release, pooled arenas, zero copy.
  - [docs/performance/parallel-pipeline.md](docs/performance/parallel-pipeline.md): threads, ordered dispatch, fan-out.
  - [docs/performance/simd-parsing.md](docs/performance/simd-parsing.md): SIMD kernels, stage 1 scanner, one-pass mapping.
  - [docs/performance/output-encoding.md](docs/performance/output-encoding.md): parallel encoders, deflate, SQLite, HTTP.

## License

MIT, see [LICENSE](LICENSE). Vendored code: SQLite (public domain), miniz (MIT).
