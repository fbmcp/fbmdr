<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis -->
<!-- SPDX-License-Identifier: MIT -->

# fbmdr

**Fast bare metal data reporter.** A C++17 library with a C API.

fbmdr reads JSON or NDJSON with a structure you describe, turns it into typed columns, and reports it to any mix of:

- CSV, JSON / NDJSON, Excel (`.xlsx`)
- SQLite (built in) and DuckDB (optional)
- any HTTP API (method, URL, headers, auth, body, batching, retries: all configurable)
- your own reporters, written in C, C++ or C#, inside this repository or as separate plugin libraries

It is built for large inputs. Memory stays bounded no matter how big the input is, and every core is used.

| Measured on an Apple M4 (10 cores), 2M records, 384 MB of input | Throughput |
|---|---|
| Parse only (NDJSON or JSON array) | ~5 GB/s, ~25M rows/s |
| → CSV | ~2.0 GB/s, ~10M rows/s |
| → NDJSON | ~1.5 GB/s, ~8M rows/s |
| → XLSX | ~0.7 GB/s, ~3.6M rows/s |
| → SQLite | ~0.6 GB/s, ~3M rows/s |

A 1 GB file reported to CSV peaks at about 210 MB resident memory. Run `fbmdr-bench` to measure on your machine.

## Contents

- [Build](#build)
- [Quick start](#quick-start)
- [Configuration](#configuration)
- [Reporters](#reporters)
- [C API](#c-api)
- [Writing your own reporter](#writing-your-own-reporter)
- [How it is fast](#how-it-is-fast)
- [Testing](#testing)

## Build

Requirements: CMake 3.20+, a C++17 compiler, libcurl (for the HTTP reporter; on by default). SQLite and miniz are vendored.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /usr/local     # optional
```

| CMake option | Default | Meaning |
|---|---|---|
| `FBMDR_NATIVE` | ON | Optimize for this CPU (`-mcpu=native` / `-march=native`). Turn off for portable binaries. |
| `FBMDR_CURL` | ON | HTTP reporter and the host HTTP helper. |
| `FBMDR_DUCKDB` | OFF | DuckDB reporter. Downloads libduckdb unless `FBMDR_DUCKDB_DIR` points at one. |
| `FBMDR_REPORTER_<NAME>` | ON | Turn single built-in reporters on or off (e.g. `FBMDR_REPORTER_XLSX`). |
| `FBMDR_SANITIZE` / `FBMDR_TSAN` | OFF | AddressSanitizer + UBSan / ThreadSanitizer builds. |
| `FBMDR_BUILD_TESTS`, `FBMDR_BUILD_BENCH`, `FBMDR_BUILD_TOOLS` | ON | Tests, `fbmdr-bench`, `fbmdr-cli` and `gen-data`. |
| `FBMDR_TEST_DOTNET` | OFF | Build and run the C# examples as a test (needs the .NET SDK). |

The build produces `libfbmdr` (shared, the "core dll"), `libfbmdr_static`, and the tools.

## Quick start

`report.json`:

```json
{
  "input": {
    "records": "$.data.items[*]",
    "fields": [
      { "name": "id",     "type": "int64", "required": true },
      { "name": "user",   "path": "$.user.name" },
      { "name": "ts",     "type": "timestamp" },
      { "name": "amount", "type": "float64", "default": 0 },
      { "name": "tags",   "type": "json" }
    ]
  },
  "reporters": [
    { "type": "csv",    "path": "out/report.csv" },
    { "type": "sqlite", "path": "out/report.db", "mode": "replace" }
  ]
}
```

```sh
fbmdr-cli --config report.json --input data.json      # memory-mapped file
cat data.ndjson | fbmdr-cli --config report.json --stdin
gen-data --rows 1000000 --format json --out data.json   # synthetic test data
```

More configs are in [`examples/configs/`](examples/configs).

## Configuration

A config is a JSON object with three parts: `runtime`, `input` and `reporters`.
Comments (`//`, `/* */`) and trailing commas are allowed.
`${env:NAME}` and `${env:NAME:-default}` are replaced with environment variables in every string, so secrets stay out of config files.

### `runtime`

| Key | Default | Meaning |
|---|---|---|
| `threads` | all cores | Parser threads. |
| `batch_rows` | 65536 | Maximum rows per batch handed to reporters. |
| `chunk_kb` | 4096 | Input bytes per parse task. |
| `memory_budget_mb` | 256 | Bound for data in flight (input pages, batches, output buffers). |
| `preserve_order` | true | Reporters get rows in input order. |
| `on_row_error` | `"skip"` | `skip` drops bad records, `null` keeps them with bad fields set to null, `fail` stops the report. |
| `max_error_logs` | 10 | How many skipped records are logged. All are counted in the stats. |
| `plugin_dirs` | `[]` | Load every plugin library in these folders. |

### `input`

| Key | Meaning |
|---|---|
| `format` | `auto` (default), `json` (one document) or `ndjson` (one document per line). `auto` picks NDJSON when the first line is a complete JSON value. |
| `records` | Where the records are. `$.data.items[*]` means "each element of `data.items`". `$` means the whole document (or each NDJSON line) is one record. If left out: a top-level array gives one record per element, anything else is one record. For NDJSON the path applies to each line. |
| `fields` | The columns. Each has `name`, `type`, optional `path` (default `$.<name>`), `default`, `required`, and `format` for timestamps. |

**Paths** are a JSONPath subset: `$`, `.key`, `['key with spaces']`, `[3]`. Paths are relative to the record. Only `records` may use `[*]`.

**Types** and what they accept:

| Type | Accepts | Stored as |
|---|---|---|
| `bool` | `true`/`false`, numbers, `"true"`/`"yes"`/`"1"` ... | uint8 |
| `int32`, `int64` | integers, integral numbers (`1e3`), numeric strings | int32 / int64 |
| `float32`, `float64` | numbers, numeric strings | float / double |
| `timestamp` | ISO 8601 / RFC 3339 strings, or epoch numbers (`format`: `auto`, `iso8601`, `epoch_s`, `epoch_ms`, `epoch_us`, `epoch_ns`) | int64 microseconds, UTC |
| `string` | strings (unescaped), other values as their raw text | UTF-8 view |
| `json` | any value, kept as raw JSON text | UTF-8 view |

A missing field or a JSON `null` uses `default` when there is one, otherwise the value is null.
`required: true` makes a missing value a row error.

## Reporters

Every entry in `reporters` has a `type`, an optional `name` (used in stats and errors) and an optional `plugin` (a library to load first). All reporters get the same rows; the input is parsed only once.

### `csv`

`path` (required, `-` = stdout), `delimiter` (`,`; `"\t"` for TSV), `quote` (`"`), `header` (true), `null` (`""`), `newline` (`lf` or `crlf`), `quote_all`, `bool_as_int`, `append`.

### `json`

`path` (required), `layout`: `ndjson` (default) or `array`.

### `xlsx`

`path` (required), `sheet` (`Report`), `header` (true, bold), `freeze_header` (true), `compression` (1-9, default 1), `max_rows_per_sheet` (default 1,048,576, Excel's limit).
Rows stream straight into the file, so memory stays flat for any row count. A new sheet starts automatically when one is full.
Timestamps become real Excel dates, booleans become Excel booleans.

### `sqlite`

`path` (required), `table` (`report`), `mode` (`append`, `replace`, `truncate`), `create` (true), `timestamp` (`text` ISO 8601 or `integer` microseconds), `rows_per_statement`, `pragmas` (object, e.g. `{"synchronous": "OFF"}`; defaults: WAL, `synchronous=NORMAL`, 64 MiB cache).

### `duckdb` (build with `-DFBMDR_DUCKDB=ON`)

`path` (required), `table`, `mode`, `create`. Uses the DuckDB appender with whole column chunks.

### `http`

One reporter that adapts to most APIs.

| Key | Meaning |
|---|---|
| `url` | URL template (required). `{{field}}` placeholders are URL-encoded by default. Rows are grouped so that each request goes to one URL. |
| `method` | `POST` by default. |
| `headers` | Object of header templates. |
| `query` | Object of query parameters (encoded and appended). |
| `auth` | `{"type":"bearer","token":".."}`, `{"type":"basic","username":"..","password":".."}`, or `{"type":"api_key","name":"X-Api-Key","value":"..","in":"header"/"query"}`. |
| `body.mode` | `batch` (many rows per request, default) or `per_row`. |
| `body.format` | `json_array` (default), `ndjson`, `csv`, `template`, `none`; with `per_row` also `json` (one object) and `form`. |
| `body.template` | Free body text. `{{rows}}` (the rows as a JSON array), `{{row_count}}`, `{{batch_index}}`, `{{request_index}}`, `{{now}}`, and in `per_row` mode `{{field}}` (inserted as a JSON literal; use `{{field\|raw}}` for plain text). |
| `body.wrap_rows_as` | Shortcut: `"items"` sends `{"items": [...]}`. |
| `batch.max_rows`, `batch.max_bytes` | Request size limits (5000 rows, 16 MiB); a request ends at whichever comes first. |
| `compression` | `none` or `gzip`. |
| `concurrency` | Requests in flight (4). Connections are reused (keep-alive, HTTP/2). |
| `rate_limit.requests_per_sec` | Token bucket rate limit. |
| `retry` | `max` (3), `backoff_ms` (200), `max_backoff_ms`, `on_status` (408, 429, 5xx). Exponential backoff with jitter; `Retry-After` is honored. |
| `success_status` | Status codes that count as success (default: any 2xx). |
| `on_failure` | `fail` (default), `skip`, or `dead_letter` with `dead_letter_path` (failed requests are written there as JSON lines). |
| `timeout_ms`, `verify_tls`, `ca_file`, `proxy`, `http2` | Transport settings. |

Example: [`examples/configs/http_bulk.json`](examples/configs/http_bulk.json) and [`http_per_row.json`](examples/configs/http_per_row.json).

### `null`

Discards rows. Useful for benchmarks and for checking input against the schema.

## C API

All of the API is in [`include/fbmdr.h`](include/fbmdr.h). Every function returns a status, and `fbmdr_last_error()` explains failures.

```c
fbmdr_ctx *ctx;
if (fbmdr_ctx_create_from_config_file("report.json", &ctx) != FBMDR_OK)
    fprintf(stderr, "%s\n", fbmdr_last_error(NULL));

fbmdr_stats st;
fbmdr_report_file(ctx, "data.json", &st);          /* memory mapped */
fbmdr_report_buffer(ctx, buf, len, &st);           /* in-memory */

fbmdr_stream *s;                                    /* pieces of any size */
fbmdr_stream_open(ctx, &s);
fbmdr_stream_feed(s, piece, piece_len);
fbmdr_stream_close(s, &st);

fbmdr_cancel(ctx);                                  /* from any thread */
fbmdr_ctx_free(ctx);
```

A full example is in [`examples/report.c`](examples/report.c).

## Writing your own reporter

There is one contract: the C ABI in [`include/fbmdr_reporter.h`](include/fbmdr_reporter.h).
A reporter is a table of five functions (`create`, `write_batch`, `flush`, `close`, `destroy`).
It receives batches in a columnar layout: per column a values array, a validity bitmap, and UTF-8 string views that point straight into the input.
The built-in reporters use the same interface.

Reporters get a `fbmdr_host_api` table from the core: logging, option getters, the fast JSON/CSV encoders, an HTTP helper and the thread pool.
So a plugin does not link the core, and one plugin binary works with every core of the same ABI version.

There are three ways to add a reporter:

| Way | For | How |
|---|---|---|
| In the repository | Reporters that ship with fbmdr | Add `src/reporters/<name>/` with a `CMakeLists.txt` calling `fbmdr_add_reporter(NAME <name> SOURCES ...)`. End the source with `FBMDR_BUILTIN_REPORTER(<name>, Class, 0)`. Nothing else changes: CMake finds the folder and registers it. |
| Plugin library (C, C++, C#) | Reporters you keep in your own repository | Build a shared library that exports `fbmdr_plugin_init`. Load it with `"plugin": "path"` in the config, `runtime.plugin_dirs`, the `FBMDR_PLUGIN_PATH` variable, `fbmdr-cli --plugin`, or `fbmdr_load_plugin()`. |
| Registered by the application | Apps that embed fbmdr | Call `fbmdr_register_reporter(ctx, &vtable)`. Works from C, C++ and C# (P/Invoke with function pointers). |

### C++

```cpp
#include <fbmdr.hpp>

class CountReporter : public fbmdr::Reporter {
public:
    void open(const fbmdr::Init &init) override { out_ = init.options().required_string("path"); }
    void write(const fbmdr::BatchView &b) override {
        auto id = b.column(0);
        for (uint64_t r = 0; r < b.rows(); ++r) if (!id.is_null(r)) sum_ += id.i64(r);
    }
    void close(fbmdr_reporter_stats &st) override { /* write sum_ to out_ */ }
private:
    std::string out_;
    int64_t     sum_ = 0;
};

FBMDR_EXPORT_REPORTERS(fbmdr::vtable_for<CountReporter>("count"))
```

Out of the repository you only need the installed package:

```cmake
find_package(fbmdr REQUIRED)
add_library(count_reporter MODULE count_reporter.cpp)
target_link_libraries(count_reporter PRIVATE fbmdr::reporter_sdk)   # headers only
```

Full example: [`examples/reporters/cpp_plugin`](examples/reporters/cpp_plugin).
Exceptions are caught by the SDK and reported as errors with their message.

### C#

The SDK is in [`bindings/csharp/Fbmdr`](bindings/csharp/Fbmdr) (.NET 8+). Write a class derived from `Fbmdr.Reporter`:

```csharp
public sealed class SumReporter : Reporter
{
    private double _sum;
    public override void Write(BatchView batch)
    {
        ReadOnlySpan<double> amount = batch.Column(batch.FindColumn("amount")).DoubleValues;   // zero copy
        foreach (double v in amount) _sum += v;
    }
    public override void Close(ref ReporterStats stats) => Context.Log(LogLevel.Info, $"sum = {_sum}");
}
```

Then use it either way:

- **As a plugin**: publish with NativeAOT (`<PublishAot>true</PublishAot>`, `<NativeLib>Shared</NativeLib>`) and export the entry point. The result is a normal native library. See [`examples/reporters/csharp_plugin`](examples/reporters/csharp_plugin).

  ```csharp
  [UnmanagedCallersOnly(EntryPoint = "fbmdr_plugin_init")]
  public static unsafe Status Init(nint host, nint* list, nuint* count) =>
      ReporterExport.PluginInit(host, list, count, ReporterExport.CreateVtable<SumReporter>("cs_sum"));
  ```

- **From a .NET application**: `FbmdrContext` wraps the C API.

  ```csharp
  using var ctx = FbmdrContext.FromConfig(json);
  ctx.RegisterReporter<SumReporter>("cs_sum");
  ReportStats st = ctx.ReportFile("data.ndjson");
  ```

  See [`examples/reporters/csharp_host`](examples/reporters/csharp_host). Set `FBMDR_LIBRARY` to load the core from a custom path.

### Rules every reporter gets

- `write_batch` is called by one thread at a time per reporter instance, in input order (`batch->index`, `batch->first_row`).
- Batch memory is valid only during `write_batch`. Copy what you keep, or use `host->batch_retain` / `batch_release`.
- Return a status and call `host->set_error` with a message. Never let an exception leave the reporter.

## How it is fast

The design borrows the ideas llama.cpp and ggml use for speed and low memory:

| Idea | In fbmdr |
|---|---|
| Memory-mapped input | Files are `mmap`ed with sequential read-ahead. Strings point into the mapping instead of being copied. Finished ranges are dropped from the process, so a 1 GB input does not mean 1 GB of RSS. |
| One preallocated buffer per context | Each batch owns a bump arena that is reset, not freed, between uses. Batches are pooled. No per-row `malloc`. |
| Flat tensor layout | Batches are columnar (Arrow-style values + validity bitmap). Reporters read whole columns; DuckDB gets plain `memcpy`s. |
| Hand-written SIMD kernels | A simdjson-style stage 1 classifies 64 bytes per step with NEON/AVX2 bitmasks (carry-less multiply for "inside string"), so records are split at several GB/s on one core. Output escaping (JSON, CSV, XML) skips clean bytes 16-32 at a time. |
| Thread pool with work splitting | Chunks of records are parsed in parallel. Reporters run on their own threads. CSV/JSON encoding and XLSX deflate are split across cores (pigz-style independent deflate blocks with CRC combine). |
| Backend registry | Reporters are vtables in a registry, like ggml backends. Built-in, plugin and host reporters are the same thing. |
| Bounded memory | A fixed number of in-flight chunk tokens gives back-pressure: the reader waits when reporters are slower. |
| No locale / no allocation number code | Exact fast-path float parsing, `to_chars` shortest output, table-free ISO 8601. |

## Testing

```sh
ctest --test-dir build --output-on-failure
```

| Test | Covers |
|---|---|
| `core` | Numbers, time, SIMD kernels vs scalar, stage 1 vs a scalar reference, arena, thread pool, encoders, CRC combine, parallel deflate. |
| `json` | Paths, config DOM, navigation, the splitter fed in random pieces, the mapper (types, defaults, nulls, errors). |
| `api` | Through the shared library: file, buffer and stream give identical output for JSON and NDJSON; fan-out to five reporters; SQLite content; error policies; config errors; plugins (good, wrong ABI, missing symbol, throwing); cancel. |
| `example_c` | `examples/report.c` builds as strict C11 and runs. |
| `integration` | `fbmdr-cli` end to end: XLSX structure and sheet rollover, stdin streaming, the HTTP reporter against a local server (batching, URL grouping, gzip, auth, retries, failure policies, per-row templates). |
| `dotnet_examples` | With `FBMDR_TEST_DOTNET=ON`: the NativeAOT C# plugin and the C# host. |

The suite also passes under `FBMDR_SANITIZE=ON` and `FBMDR_TSAN=ON`.

## License

MIT, see [LICENSE](LICENSE). Vendored code: SQLite (public domain), miniz (MIT).
