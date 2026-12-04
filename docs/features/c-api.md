# Feature: the C API

The whole API is in `include/fbmdr.h`.
It is pure C11, every function returns an `fbmdr_status`, and no C++ exception crosses it (`src/fbmdr.cpp:65`).

## Lifecycle

```c
#include <fbmdr.h>

fbmdr_ctx *ctx;
if (fbmdr_ctx_create_from_config_file("report.json", &ctx) != FBMDR_OK) {
    fprintf(stderr, "%s\n", fbmdr_last_error(NULL));   /* no context yet: per-thread message */
    return 1;
}

fbmdr_stats st;
if (fbmdr_report_file(ctx, "data.ndjson", &st) != FBMDR_OK)
    fprintf(stderr, "%s\n", fbmdr_last_error(ctx));
printf("%llu rows, %llu rejected\n", (unsigned long long)st.rows_out, (unsigned long long)st.rows_rejected);

fbmdr_ctx_free(ctx);
```

A complete program is `examples/report.c`; the `example_c` test builds it as strict C11.

## Three ways to feed input

| Call | Input | Notes |
|---|---|---|
| `fbmdr_report_file(ctx, path, &st)` | A file | Memory mapped; memory use follows `memory_budget_mb`, not the file size. |
| `fbmdr_report_buffer(ctx, data, len, &st)` | Bytes in memory | The buffer must stay valid during the call; it is read in place. |
| `fbmdr_stream_open` / `fbmdr_stream_feed` / `fbmdr_stream_close` | Pieces of any size | Records may be split across pieces. Data is copied, so the caller can reuse its buffer. `feed` blocks when the pipeline is full. |

```c
fbmdr_stream *s;
fbmdr_stream_open(ctx, &s);
while ((n = read_some(buf, sizeof buf)) > 0)
    if (fbmdr_stream_feed(s, buf, n) != FBMDR_OK) break;   /* stops early on error or cancel */
fbmdr_stream_close(s, &st);                                 /* always call: it frees s */
```

fbmcp-w uses the stream API through the C# `FbmdrContext.ReportStream(Stream)`, which feeds 1 MiB pieces.

## Rules

- A context runs one report at a time. A second report on the same context, while one runs, fails with `FBMDR_ERR_INVALID_ARG`.
  Different contexts are independent and can run in parallel.
- `fbmdr_cancel(ctx)` is safe from any thread; the running report returns `FBMDR_ERR_CANCELLED`.
  Reporters are still closed, so output files stay valid.
- `fbmdr_last_error(ctx)` is valid until the next call on that context. With `NULL` it returns the calling thread's last error (used when creating a context fails).
- Logging is process-wide: `fbmdr_set_log_callback(fn, user)` and `fbmdr_set_log_level(level)`. The default writes warnings and errors to stderr.

## Stats

`fbmdr_stats` (`include/fbmdr.h:54`) reports:

| Field | Meaning |
|---|---|
| `bytes_in`, `records_in` | Input consumed and records found. |
| `rows_out` | Rows handed to reporters. |
| `rows_rejected` | Records dropped by `on_row_error`. |
| `batches`, `elapsed_ns` | Batches delivered and wall time. |
| `peak_memory` | Peak bytes held by batch arenas and buffers (see [../performance/bounded-memory.md](../performance/bounded-memory.md)). |
| `reporters[i]` | Per reporter (up to 16): its `name` and `rows_written`, `bytes_written`, `requests`, `failures`. |

## Status codes

`FBMDR_OK`, `INVALID_ARG`, `CONFIG`, `IO`, `PARSE`, `TYPE`, `NO_MEMORY`, `NOT_FOUND`, `ABI`, `REPORTER`, `HTTP`, `CANCELLED`, `UNSUPPORTED`, `INTERNAL`, `LICENSE_MISSING`, `LICENSE_INVALID`, `LICENSE_EXPIRED` (`include/fbmdr_reporter.h:45`).
`fbmdr_status_str()` gives a short text for each.

## Other calls

| Call | Purpose |
|---|---|
| `fbmdr_version()`, `fbmdr_features()` | Version text and compiled-in features (`neon,curl,sqlite,xlsx`, ...). |
| `fbmdr_register_reporter(ctx, &vtable)` | Add a reporter implemented by the application. |
| `fbmdr_load_plugin(ctx, path)` | Load a plugin library and register its reporters. |
| `fbmdr_reporter_count`, `fbmdr_reporter_name` | List the reporter types the context knows. |
| `fbmdr_host()` | The host API table, so application reporters can use the core's encoders. |
| `fbmdr_ctx_set_license`, `fbmdr_ctx_license_info`, `fbmdr_verify_license` | Set or inspect the license every report needs ([licensing.md](licensing.md)). |

Reporter registration is covered in [custom-reporters.md](custom-reporters.md).

## From C#

`bindings/csharp/Fbmdr` (.NET 8) wraps the API:

```csharp
using var ctx = FbmdrContext.FromConfig(json);
ReportStats st = ctx.ReportFile("data.ndjson");   // also ReportBuffer(span) and ReportStream(stream)
```

Errors become `FbmdrException` with the status.
Set `FBMDR_LIBRARY` to load the native library from a custom path. Otherwise the binding looks in `runtimes/<rid>/native/` next to the program, then uses .NET's default search (the program's folder, system paths).
