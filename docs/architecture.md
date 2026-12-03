# Architecture of fbmdr

fbmdr is one shared library (`libfbmdr`, the "core") with a C API, plus reporters that plug into it through one C ABI.
This page names every module, what it owns, and how the modules connect.
For the system around fbmdr see [system.md](system.md).

## The big picture

```
 C API (include/fbmdr.h, src/fbmdr.cpp)
   │  config text ──▶ Config (src/config.*, src/schema.*, src/json/dom.*, src/json/path.*)
   │  input bytes ──▶ Pipeline (src/pipeline.*)
   │                    ├─ producer: finds record boundaries     (src/json/splitter.*, src/json/stage1.h)
   │                    ├─ workers:  map records to batches      (src/json/mapper.*, src/batch.*)
   │                    └─ ordered dispatch ─▶ one thread per reporter
   │                                               │ fbmdr_reporter_vtable (include/fbmdr_reporter.h)
   │                                               ▼
   │                         reporters: built-in (src/reporters/*), plugins, host-registered
   │                                               │ fbmdr_host_api (src/host_api.*)
   │                                               ▼
   │                         encoders, file writer, zip writer, HTTP engine, thread pool
   ▼                         (src/encode/*, src/http_client.*, src/core/threads.*)
 Registry (src/registry.*): which reporter types exist
```

## Modules

### Public headers (`include/`)

| File | Role |
|---|---|
| `fbmdr.h` | The C API: contexts, reports (file, buffer, stream), cancel, plugins, logging, stats. Pure C11. |
| `fbmdr_reporter.h` | The reporter ABI. It is the only contract between the core and any reporter: column types, the batch layout, the reporter vtable, the host API table, and the plugin entry point. |
| `fbmdr.hpp` | A header-only C++ SDK on top of the ABI: `fbmdr::Reporter`, `BatchView`, `Options`, `vtable_for<T>()`, `FBMDR_EXPORT_REPORTERS`. The built-in reporters use it too. |

### C API layer (`src/fbmdr.cpp`)

Each exported function runs its body inside `guarded()` (`src/fbmdr.cpp:65`), which turns every C++ exception into a status code and a message for `fbmdr_last_error()`.
A context (`struct fbmdr_ctx`, `src/fbmdr.cpp:29`) holds the parsed config, a reporter registry, the folder of the config file, a cancel flag and the last error.
`run_report()` (`src/fbmdr.cpp:126`) builds one `Pipeline` per report, starts it, feeds it, and calls `finish()`.
A context runs one report at a time; a second concurrent call gets `FBMDR_ERR_INVALID_ARG`.

### Configuration (`src/config.*`, `src/schema.*`, `src/json/dom.*`, `src/json/path.*`)

`parse_config()` (`src/config.cpp:63`) reads the config with a small DOM parser that allows comments and trailing commas (`src/json/dom.cpp`).
It replaces `${env:NAME}` and `${env:NAME:-default}` in every string before anything else reads it (`src/config.cpp:12`).
It produces a `Config` with three parts: `RuntimeConfig`, `InputConfig` (format, records path, `Schema`) and a list of `ReporterSpec`.
Each `ReporterSpec` keeps the whole reporter object, so reporters read their own options; the core does not know reporter options.
`parse_schema()` turns `input.fields` into `FieldSpec`s with a compiled path, a type, a default already converted to that type, `required` and a timestamp format.

### Pipeline (`src/pipeline.*`)

The pipeline moves input to reporters.
It owns the thread pool, the batch pool, the in-flight chunk tokens, the reporter instances and the ordering state.
It has four roles:

1. **Producer** (the caller's thread): decides JSON or NDJSON, finds the records, and cuts the input into chunks.
2. **Workers** (the thread pool): map the records of one chunk into one or more batches.
3. **Ordered dispatch**: hands finished chunks to reporters in input order.
4. **Reporter threads**: one thread per reporter instance calls its `write_batch` for every batch.

[performance/parallel-pipeline.md](performance/parallel-pipeline.md) explains the threads and ordering.
[performance/bounded-memory.md](performance/bounded-memory.md) explains the chunk tokens.

### JSON scanning and mapping (`src/json/`)

| File | Role |
|---|---|
| `stage1.h` | Classifies 64 input bytes at a time into bit masks (quotes, backslashes, structural characters) and computes which bytes are inside strings. |
| `splitter.*` | `navigate()` walks from the document root to the records array. `ElementScanner` splits that array into one span per record, can stop anywhere and resume (needed for streaming). `skip_value()` jumps over a value. |
| `mapper.*` | `RecordMapper` maps one record into one batch row in a single pass, using a trie of all field paths. |
| `path.*` | Parses the JSONPath subset: `$`, `.key`, `['key']`, `[3]`, and `[*]` (records only). |
| `dom.*` | A full DOM, used only for config files and reporter options. Never on the data path. |

### Batches (`src/batch.*`, `src/core/memory.*`)

A `Batch` is a set of rows in columnar layout: per column one values array and one validity bitmap.
Each batch owns a bump `Arena` for its arrays and for decoded strings.
Batches are reference counted and come from a `BatchPool`; when the last reporter releases one, it goes back to the pool and its arena is reset.
The public view of a batch is `fbmdr_batch` in `include/fbmdr_reporter.h:108`.

### Registry and plugins (`src/registry.*`, `cmake/FbmdrReporter.cmake`)

The registry maps a type name (`"csv"`) to a `fbmdr_reporter_vtable`.
It is filled from three sources: built-in reporters (a list CMake generates from `src/reporters/*`), plugin libraries (`dlopen`/`LoadLibrary` and the exported `fbmdr_plugin_init`), and reporters the host registers with `fbmdr_register_reporter()`.
Every vtable is checked for the ABI version, its size and non-NULL functions (`src/registry.cpp:73`).
A later registration with the same name replaces the earlier one.
See [features/custom-reporters.md](features/custom-reporters.md).

### Host API (`src/host_api.*`)

`fbmdr_host_api` is a table of functions the core gives every reporter: logging, `set_error`, `batch_retain`/`batch_release`, option getters, the core's JSON/NDJSON/CSV encoders, a blocking HTTP request, and `parallel_for` on the core's thread pool.
It is why a plugin does not link against the core: it only needs the header and this table.
`ScopedPool` binds the pipeline's thread pool to the reporter thread, so `parallel_for` inside a reporter uses the same workers (`src/host_api.h`).

### Reporters (`src/reporters/<name>/`)

Each built-in reporter is one folder with a `CMakeLists.txt` that calls `fbmdr_add_reporter()` and a source that ends with `FBMDR_BUILTIN_REPORTER(<name>, Class, caps)`.
CMake globs the folders, so adding one needs no other edit (`CMakeLists.txt:115`).
The built-ins are `csv`, `json`, `xlsx`, `sqlite`, `duckdb` (off by default), `http` (needs libcurl) and `null`.
See [features/file-reporters.md](features/file-reporters.md) and [features/http-reporter.md](features/http-reporter.md).

### Output helpers (`src/encode/`, `src/http_client.*`)

| File | Role |
|---|---|
| `encode/encode.*` | Fast JSON, CSV, URL and XML encoders for one value, one row or a range of rows. |
| `encode/template.*` | `{{field}}` templates for URLs, headers and HTTP bodies. |
| `encode/file_writer.*` | Large-block file output, with `writev` for many buffers at once. |
| `encode/zip_writer.*` | A streaming ZIP writer with parallel deflate and CRC-32 combine, used by `xlsx`. |
| `http_client.*` | `HttpEngine`: libcurl multi interface on one I/O thread, retries, rate limit. Used by `http` and by `host->http_request`. |

### Core utilities (`src/core/`)

| File | Role |
|---|---|
| `simd.h` | Byte search kernels for NEON, AVX2, SSE2 and scalar. |
| `memory.*` | `Buf` (growable buffer), `Arena` (bump allocator), `MemTracker` (peak memory for stats). |
| `threads.*` | `ThreadPool` with `parallel_for`, `Semaphore`, `Queue`, `WaitGroup`. |
| `mmap.*` | `MappedFile`: read-only memory map with read-ahead hints and page release. |
| `numbers.*` | Number and ISO 8601 parsing and formatting without locale or allocation. |
| `log.*` | Process-wide log callback and level. |

### Bindings, tools, tests

| Path | Role |
|---|---|
| `bindings/csharp/Fbmdr/` | C# SDK (.NET 8): `FbmdrContext` wraps the C API; `Reporter`, `BatchView` and `ReporterExport` let C# code be a reporter. `Interop.cs` mirrors the ABI structs. |
| `tools/fbmdr-cli/` | Command line front end. See [features/cli-and-tools.md](features/cli-and-tools.md). |
| `tools/gen-data/` | Synthetic JSON/NDJSON generator. |
| `bench/` | `fbmdr-bench`. See [performance/benchmarks.md](performance/benchmarks.md). |
| `tests/` | C++ unit tests (`core`, `json`), API tests through the shared library (`api`), the C example (`example_c`), Python end-to-end tests of `fbmdr-cli` and the HTTP reporter (`integration`), and the C# examples (`dotnet_examples`, with `-DFBMDR_TEST_DOTNET=ON`). |
| `vendor/` | SQLite amalgamation and miniz, pinned (see each `SOURCE.txt`). |

## Build products

`CMakeLists.txt` compiles the core, the vendored code and the enabled reporters once as object files and links them into:

- `libfbmdr` (shared): the library applications and fbmcp-w load.
- `libfbmdr_static`: used by the tests, which need the internals.
- `fbmdr::reporter_sdk`: an interface target with only the headers, for out-of-tree plugins.
- `fbmdr-cli`, `gen-data`, `fbmdr-bench`.
