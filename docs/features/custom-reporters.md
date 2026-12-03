# Feature: writing your own reporter

Every reporter, built-in or not, uses one contract: the C ABI in `include/fbmdr_reporter.h`.
A reporter can be written in C, C++ or C# and added in three ways.

## The contract

A reporter is a vtable of five functions plus a name (`include/fbmdr_reporter.h:264`):

```c
fbmdr_status (*create)(const fbmdr_reporter_init *init, void **state);
fbmdr_status (*write_batch)(void *state, const fbmdr_batch *batch);
fbmdr_status (*flush)(void *state);
fbmdr_status (*close)(void *state, fbmdr_reporter_stats *stats);
void         (*destroy)(void *state);
```

The call order is `create`, `write_batch` any number of times, `flush`, `close`, `destroy`.
`destroy` is called even when `create` or `close` failed, as long as a state was set.

`create` gets `fbmdr_reporter_init`: the reporter's own config object (as JSON text and as a handle for the option getters), the schema (`fields`), the core's thread count, and the host API table.

A batch is columnar.
For every column there is a values array in the type's C layout and a validity bitmap (bit `i` is 1 when row `i` has a value; `NULL` means no nulls).
`STRING` and `JSON` values are `fbmdr_str` views that point into the input or into the batch's arena.
The header has inline helpers that need no linking: `fbmdr_column_is_null`, `fbmdr_column_int64`, `fbmdr_column_str`, ...

## Rules every reporter gets

- `write_batch` runs on one thread at a time per reporter instance, in input order (`batch->index`, `batch->first_row`).
- Batch memory is valid only during `write_batch`. Copy what you keep, or call `host->batch_retain` and later `host->batch_release`.
- On failure, call `host->set_error(host_ctx, msg)` and return a non-OK status. Never let an exception leave the reporter.
- The capability flags in the header (`FBMDR_CAP_THREAD_SAFE`, `FBMDR_CAP_UNORDERED`, `FBMDR_CAP_RETAINS_BATCHES`) are declared, but the current pipeline does not read them: every reporter gets the rules above.

## The host API

The core passes `fbmdr_host_api` (`include/fbmdr_reporter.h:192`) to every reporter.
It holds logging, `set_error`, batch retain/release, option getters (`opt_string`, `opt_int`, `opt_double`, `opt_bool`, with dotted keys such as `"retry.max"`), `encode_batch` (the core's JSON array, NDJSON and CSV encoders), a blocking `http_request`, and `parallel_for` on the core's thread pool.
Because of this table a plugin does not link the core, and one plugin binary works with every core of the same ABI version.

## ABI versioning

`FBMDR_REPORTER_ABI_VERSION` is 1.
The registry refuses a vtable whose `abi_version` differs, whose `struct_size` is too small, or that has a NULL function (`src/registry.cpp:73`).
Compatible additions are appended to the end of structs and detected with `struct_size`.
The C# structs in `bindings/csharp/Fbmdr/Interop.cs` mirror the ABI and must change with it.

## C++

The header-only SDK `include/fbmdr.hpp` turns a class into a vtable and catches exceptions at the boundary:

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

A `ReporterError` keeps its status; other exceptions become `FBMDR_ERR_REPORTER` with their message.
Outside this repository, link only the headers:

```cmake
find_package(fbmdr REQUIRED)
add_library(count_reporter MODULE count_reporter.cpp)
target_link_libraries(count_reporter PRIVATE fbmdr::reporter_sdk)
```

Full example: `examples/reporters/cpp_plugin`.

## C#

Derive from `Fbmdr.Reporter` (`bindings/csharp/Fbmdr/Reporter.cs`); column data is read as spans without copying:

```csharp
public sealed class SumReporter : Reporter
{
    private double _sum;
    public override void Write(BatchView batch)
    {
        foreach (double v in batch.Column(batch.FindColumn("amount")).DoubleValues) _sum += v;
    }
    public override void Close(ref ReporterStats stats) => Context.Log(LogLevel.Info, $"sum = {_sum}");
}
```

- **As a plugin**: publish with NativeAOT as a shared library and export the entry point (`examples/reporters/csharp_plugin`):

  ```csharp
  [UnmanagedCallersOnly(EntryPoint = "fbmdr_plugin_init")]
  public static unsafe Status Init(nint host, nint* list, nuint* count) =>
      ReporterExport.PluginInit(host, list, count, ReporterExport.CreateVtable<SumReporter>("cs_sum"));
  ```

- **Inside a .NET application**: `ctx.RegisterReporter<SumReporter>("cs_sum")` on an `FbmdrContext` (`examples/reporters/csharp_host`).

## Three ways to add a reporter

| Way | How |
|---|---|
| Built into fbmdr | Add `src/reporters/<name>/` with a `CMakeLists.txt` calling `fbmdr_add_reporter(NAME <name> SOURCES ...)` and a source ending in `FBMDR_BUILTIN_REPORTER(<name>, Class, 0)`. CMake finds the folder and generates the registration list (`cmake/FbmdrReporter.cmake`). The option `FBMDR_REPORTER_<NAME>` turns it off. |
| Plugin library | A shared library exporting `fbmdr_plugin_init`, which returns an array of vtables. Load it with `"plugin": "path"` on a reporter entry, `runtime.plugin_dirs`, the `FBMDR_PLUGIN_PATH` variable (`:`-separated, `;` on Windows), `fbmdr-cli --plugin`, or `fbmdr_load_plugin()`. A library loads once per context and stays loaded until the context is freed. |
| Registered by the application | `fbmdr_register_reporter(ctx, &vtable)`. The vtable must outlive the context. Registration may happen after the context is created, because reporter types are looked up when a report starts. |

A later registration with the same name replaces an earlier one, so a plugin can override a built-in.
The `api` test checks good plugins, a wrong ABI version, a missing entry point and a throwing reporter (`tests/test_api.cpp`, `tests/plugins/`).
