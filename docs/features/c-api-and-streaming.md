# Public C11 API and Streaming

`include/fbmdr.h` defines the pure C11 public API of `libfbmdr` (implementation in [src/fbmdr.cpp](../../src/fbmdr.cpp)). Every function catches internal C++ exceptions and returns an `fbmdr_status` code.

## Context Lifecycle

- `fbmdr_ctx_create_from_config(const char *json, size_t len, fbmdr_ctx **out)` — Parses an in-memory JSON config, initializes the reporter registry (including built-ins and `FBMDR_PLUGIN_PATH`), and resolves/verifies the `fbmdr` license.
- `fbmdr_ctx_create_from_config_file(const char *path, fbmdr_ctx **out)` — Reads `path` and sets `base_dir` to its parent directory for resolving relative plugin paths.
- `fbmdr_ctx_free(fbmdr_ctx *ctx)` — Releases the context and unloads any dynamic plugins loaded into it.

A context runs at most one report at a time (enforced via `run_mu`). Calling a report or stream function while another report is active on the same context returns `FBMDR_ERR_INVALID_ARG`. Separate contexts are independent.

## Reporting Modes

### 1. Memory-Mapped File (`fbmdr_report_file`)

```c
fbmdr_status fbmdr_report_file(fbmdr_ctx *ctx, const char *path, fbmdr_stats *stats);
```

Opens `path` with `MappedFile` (read-only memory map). Memory usage stays bounded by `runtime.memory_budget_mb` rather than file size; as contiguous 8 MiB prefixes finish all reporters, `MappedFile::release()` drops those pages from the resident set.

### 2. In-Memory Buffer (`fbmdr_report_buffer`)

```c
fbmdr_status fbmdr_report_buffer(fbmdr_ctx *ctx, const void *data, size_t len, fbmdr_stats *stats);
```

Processes `[data, data + len)` directly without copying. The buffer must remain valid until the call returns.

### 3. Streaming (`fbmdr_stream_open` / `fbmdr_stream_feed` / `fbmdr_stream_close`)

```c
fbmdr_status fbmdr_stream_open(fbmdr_ctx *ctx, fbmdr_stream **out);
fbmdr_status fbmdr_stream_feed(fbmdr_stream *s, const void *data, size_t len);
fbmdr_status fbmdr_stream_close(fbmdr_stream *s, fbmdr_stats *stats);
```

Feeds arbitrary byte chunks (records may split across `feed` calls). Input bytes are appended to an internal staging buffer (`staging_`), so the caller can reuse its buffer immediately after `fbmdr_stream_feed` returns. `fbmdr_stream_close` flushes the tail, drains all reporters, fills `stats` (if non-NULL), and frees `s`.

## Cancellation

```c
void fbmdr_cancel(fbmdr_ctx *ctx);
```

Thread-safe. Sets the context's atomic cancellation flag so the active report stops and returns `FBMDR_ERR_CANCELLED`.

## Errors, Logging, and Metadata

- `fbmdr_last_error(const fbmdr_ctx *ctx)` — Returns the last error string for `ctx`, or for the calling thread when `ctx == NULL` (used when context creation fails). Never returns `NULL`.
- `fbmdr_status_str(fbmdr_status st)` — Human-readable name for any `fbmdr_status`.
- `fbmdr_set_log_callback(fbmdr_log_fn fn, void *user)` — Process-wide log handler (`NULL` restores stderr default).
- `fbmdr_set_log_level(fbmdr_log_level min_level)` — Sets minimum log level (`FBMDR_LOG_DEBUG`, `INFO`, `WARN`, `ERROR`).
- `fbmdr_version()` — Returns `"4.1.0"`.
- `fbmdr_features()` — Returns a comma-separated string of compiled-in features (e.g., `"neon,curl,sqlite,xlsx"`).
- `fbmdr_host()` — Returns the `fbmdr_host_api` function table for host-registered reporters.

## Statistics (`fbmdr_stats`)

Populated when `stats != NULL`:

- `bytes_in`, `records_in`, `rows_out`, `rows_rejected`, `batches`
- `elapsed_ns` (monotonic `steady_clock` duration)
- `peak_memory` (peak bytes held by `Arena` and `Buf` allocations)
- `num_reporters` and `reporters[0..15]` (`type` label + `fbmdr_reporter_stats`: `rows_written`, `bytes_written`, `requests`, `failures`)
