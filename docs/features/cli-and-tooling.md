# CLI, Data Generator, Benchmarks, and Fuzzers

`fbmdr` includes two CLI tools (`FBMDR_BUILD_TOOLS=ON`), a benchmark runner (`FBMDR_BUILD_BENCH=ON`), and two libFuzzer targets (`FBMDR_BUILD_FUZZERS=OFF`).

## `fbmdr-cli` (`tools/fbmdr-cli/main.cpp`)

Runs a report from a JSON config file against a memory-mapped file or streamed `stdin`.

```text
usage: fbmdr-cli --config FILE (--input FILE | --stdin) [options]
```

Flags:

- `-c`, `--config FILE` — JSON report configuration (required)
- `-i`, `--input FILE` — memory-mapped input file (JSON or NDJSON)
- `--stdin` — stream input from `stdin` in 1 MiB chunks (`fbmdr_stream_open`/`feed`/`close`)
- `-p`, `--plugin FILE` — load a reporter plugin library (repeatable)
- `--license FILE` — explicit `fbmdr` license file path
- `--list-reporters` — print registered reporter names and exit
- `-v`, `--verbose` / `-vv` — set log level to `INFO` / `DEBUG`
- `-q`, `--quiet` — log errors only and suppress stderr stats summary
- `--json-stats` — print run statistics as a JSON object on `stdout`
- `--version` — print `fbmdr <version> (<features>)`
- `-h`, `--help` — print usage

Exit codes: `0` on success, `1` on runtime/config/license error, `2` on CLI argument error.

## `gen-data` (`tools/gen-data/main.cpp`)

Generates synthetic NDJSON or nested JSON (`{"meta":{"generator":"gen-data"},"data":{"items":[...]}}`) test records containing `id`, `user.name`, `user.email`, `ts`, `amount`, `active`, `tags`, and `note`.

```bash
gen-data [--rows N] [--format ndjson|json] [--out FILE]
```

Defaults: `--rows 1000`, `--format ndjson`, `--out -` (`stdout`).

## `fbmdr-bench` (`bench/bench.cpp`)

Linked against `fbmdr` when `FBMDR_BUILD_BENCH=ON`. Measures throughput (MB/s and rows/s) across reporters and pipeline configurations.

## libFuzzer Targets (`fuzz/CMakeLists.txt`)

Built with Clang when `FBMDR_BUILD_FUZZERS=ON`:

- `fbmdr_config_fuzzer` (`fuzz/config_fuzzer.cc`) — fuzzes JSON configuration and schema parsing (`parse_config`).
- `fbmdr_records_fuzzer` (`fuzz/records_fuzzer.cc`) — fuzzes record splitting, navigation, and `RecordMapper` execution.

On Linux, uses `-fsanitize=fuzzer-no-link` / `-fsanitize=fuzzer`; on macOS AppleClang, links Homebrew LLVM's `libclang_rt.fuzzer_osx.a` with `-fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp`.
