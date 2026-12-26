# Reporter Plugins and Language SDKs

Every reporter in `fbmdr`—built-in, dynamically loaded plugin, or host-registered—uses the same C11 ABI defined in [include/fbmdr_reporter.h](../../include/fbmdr_reporter.h).

## C11 Reporter ABI v1 (`fbmdr_reporter.h`)

- `FBMDR_REPORTER_ABI_VERSION` is `1`. The core rejects any vtable whose `abi_version != 1` or whose `struct_size` is smaller than `fbmdr_reporter_vtable` (`FBMDR_ERR_ABI`).
- A reporter implements `fbmdr_reporter_vtable`:
  - `name` — type string matched against `reporters[].type` in configs.
  - `caps` — capability flags (`FBMDR_CAP_THREAD_SAFE`, `FBMDR_CAP_RETAINS_BATCHES`, `FBMDR_CAP_UNORDERED`).
  - `create(init, &state)` -> `write_batch(state, batch)`* -> `flush(state)`? -> `close(state, &stats)` -> `destroy(state)`.
- Plugins do not link against `libfbmdr`. They include `fbmdr_reporter.h` (inline column accessors) and use the `fbmdr_host_api` function table passed at initialization:
  - `log`, `set_error`
  - `batch_retain`, `batch_release`
  - `opt_string`, `opt_int`, `opt_double`, `opt_bool` (support dotted keys such as `"retry.max"`)
  - `encode_batch` (`FBMDR_ENCODING_JSON_ARRAY`, `NDJSON`, `CSV`) and `buffer_free`
  - `http_request` (blocking HTTP helper when `FBMDR_CURL=ON`)
  - `parallel_for` (runs work chunks on the core `ThreadPool`)

## Plugin Discovery and Registration

Dynamic plugins export:

```c
FBMDR_PLUGIN_EXPORT fbmdr_status fbmdr_plugin_init(
    const fbmdr_host_api *host,
    const fbmdr_reporter_vtable *const **out,
    size_t *count);
```

Reporters can be registered in four ways (later registrations with the same `name` replace earlier ones):

1. Environment variable `FBMDR_PLUGIN_PATH` (`:`-separated on POSIX, `;`-separated on Windows) scanned at context creation.
2. Programmatic API: `fbmdr_load_plugin(ctx, path)` or `fbmdr_register_reporter(ctx, vtable)`.
3. Config `runtime.plugin_dirs` array scanned at pipeline start.
4. Per-reporter `reporters[].plugin` path loaded at pipeline start.

## Header-Only C++17 SDK (`include/fbmdr.hpp`)

Provides `fbmdr::Reporter` base class (`open`, `write`, `flush`, `close`), `fbmdr::Init`, `fbmdr::Options`, `fbmdr::BatchView`, `fbmdr::ColumnView`, and `fbmdr::ReporterError`.

- `fbmdr::vtable_for<T>(name, caps, user_data)` generates a static `fbmdr_reporter_vtable` that catches all C++ exceptions (`ReporterError`, `std::bad_alloc`, `std::exception`, `...`) and translates them to `fbmdr_status` + `host->set_error()`.
- `FBMDR_EXPORT_REPORTERS(...)` defines the `extern "C" fbmdr_plugin_init` entry point.
- Exposed as the CMake target `fbmdr::reporter_sdk` (`INTERFACE`). See [examples/reporters/cpp_plugin/stats_reporter.cpp](../../examples/reporters/cpp_plugin/stats_reporter.cpp).

## C# / .NET 8 SDK (`bindings/csharp/Fbmdr/Fbmdr.csproj`)

Targets `net8.0` with `IsAotCompatible=true` and `AllowUnsafeBlocks=true`.

- **Host API (`FbmdrContext`)**:
  - Resolves `libfbmdr` via `FBMDR_LIBRARY`, then `<AppContext.BaseDirectory>/runtimes/<rid>/native/`, then default .NET native library probing.
  - Exposes `FromConfig`, `FromConfigFile`, `SetLicense`, `GetLicenseInfo`, `VerifyLicense`, `RegisterReporter<T>`, `LoadPlugin`, `ReporterTypes`, `ReportFile`, `ReportBuffer`, `ReportStream`, and `Cancel`.
- **Managed and NativeAOT Reporters (`Reporter`, `ReporterContext`, `BatchView`, `ReporterExport`)**:
  - Derive from `Fbmdr.Reporter` and override `Write(BatchView)` (and optionally `Open`, `Flush`, `Close`).
  - Register at runtime with `ctx.RegisterReporter<MyReporter>("name")`, or export a NativeAOT shared library with `[UnmanagedCallersOnly(EntryPoint = "fbmdr_plugin_init")]` calling `ReporterExport.PluginInit(...)`.
  - See [examples/reporters/csharp_host/Program.cs](../../examples/reporters/csharp_host/Program.cs) and [examples/reporters/csharp_plugin/GroupCountReporter.cs](../../examples/reporters/csharp_plugin/GroupCountReporter.cs).
