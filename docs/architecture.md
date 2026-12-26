# fbmdr Internal Architecture

`fbmdr` is a C++17 (with a C++20 license module) shared library (`libfbmdr`) and static library (`libfbmdr_static`) that streams JSON or NDJSON records through a bounded-memory multi-threaded pipeline into typed columnar batches, then dispatches those batches to one or more reporters.

## High-Level Data Flow

```text
Input (MappedFile / memory buffer / fbmdr_stream)
  |
  v
[Producer (caller thread)]
  - Format detection (auto / json / ndjson)
  - JSON navigation (RecordsPath) + 64-byte SIMD Stage-1 ElementScanner
  - Cuts input into Chunks (chunk_kb), acquires bounded chunk token (Semaphore)
  |
  v
[Worker ThreadPool (runtime.threads)]
  - Takes a reusable RecordMapper (compiled key trie over input.fields)
  - Acquires a pooled Batch with bump Arena
  - Parses each record in one pass; skips non-schema subtrees via SIMD
  - Commits typed column values + per-column validity bitmaps
  |
  v
[Ordered Dispatch (dispatch_mu_)]
  - If preserve_order=true, reorders completed Chunks by sequence number
  - Assigns monotonic batch index and global first_row offset
  - Sets batch reference count = number of active reporters
  - Pushes Batch* to each reporter's bounded Queue
  |
  v
[Reporter Threads (1 dedicated thread per configured reporter)]
  - Calls vtable->write_batch(state, &batch->pub)
  - Reporters may use host->parallel_for() on the core ThreadPool
  - Releases Batch reference when done; last release recycles Batch and frees chunk token
  - For MappedFile inputs, contiguous finished byte ranges >= 8 MiB trigger page release
```

## Core Subsystems

### 1. Context, Configuration, and Schema (`src/fbmdr.cpp`, `src/config.cpp`, `src/schema.cpp`)

- `fbmdr_ctx` owns the parsed `Config`, a `Registry` of reporters, the config file's `base_dir` (for resolving relative plugin paths), the verified `VerifiedLicense`, an atomic cancellation flag, an error string mutex, and a `run_mu` mutex enforcing at most one active report per context. Different contexts are independent.
- `parse_config()` parses the configuration JSON into an internal DOM (`src/json/dom.cpp`), expands `${env:NAME}` and `${env:NAME:-default}` recursively across all strings, validates `runtime`, `input`, and `reporters`, and compiles `input.records` (`RecordsPath`) and `input.fields` (`Schema`).
- On context creation, if the `FBMDR_PLUGIN_PATH` environment variable is set (`:`-separated on POSIX, `;`-separated on Windows), every `.so`/`.dylib`/`.dll` in those directories is loaded into the context's `Registry`.

### 2. SIMD Byte Scanning and Stage-1 JSON Splitting (`src/core/simd.h`, `src/json/stage1.h`, `src/json/splitter.cpp`)

- `src/core/simd.h` selects NEON (`__ARM_NEON`), AVX2 (`__AVX2__`), SSE2 (`__SSE2__`/`_M_X64`), or scalar fallback at compile time. `fbmdr_features()` reports the active backend (`neon`, `avx2`, `sse2`, or `scalar`) plus compiled optional modules (`curl`, `sqlite`, `xlsx`, `duckdb`).
- `navigate()` walks from the JSON root to the array designated by `input.records` without constructing a DOM. Unmatched branches are skipped using `skip_value()`.
- `ElementScanner` processes 64-byte blocks with `stage1::classify()` to compute bitmasks for quotes, backslashes, and structural tokens (`{`, `}`, `[`, `]`, `,`), resolves escaped quotes via `stage1::find_escaped()`, and tracks string state via `stage1::prefix_xor()`. It emits `[begin, end)` element spans incrementally and can pause at any byte boundary for streaming input.

### 3. Single-Pass Trie Record Mapper (`src/json/mapper.h`, `src/json/mapper.cpp`)

- `RecordMapper` compiles all field paths in `Schema` into a static trie of `Node`s keyed by object property name or array index.
- Each worker borrows a `RecordMapper` from the pipeline's mapper pool (`mappers_`).
- For every record, the mapper traverses the JSON once. Keys or array indices not present in the current trie node are skipped directly with SIMD scanning.
- Unescaped JSON strings and raw `json` fields are stored as zero-copy `fbmdr_str` views pointing directly into the input segment (kept alive by the chunk's `std::shared_ptr<void> keep`). Escaped JSON strings are decoded into the batch's bump `Arena` via `json_unescape()`.
- Missing fields receive their configured `default` value if set, otherwise `NULL` (or trigger a row error if `required: true`).

### 4. Columnar Batches and Memory Accounting (`src/batch.h`, `src/batch.cpp`, `src/core/memory.h`, `src/core/mmap.h`)

- `Batch` uses a struct-of-arrays layout (`fbmdr_batch` containing `fbmdr_column` entries):
  - Fixed-width columns (`bool` 1B, `int32`/`float32` 4B, `int64`/`float64`/`timestamp` 8B) and `fbmdr_str` arrays (`string`/`json`, 16B) are allocated from the batch's `Arena`.
  - Each column has a packed LSB-first validity bitmap (`validity[row >> 3] & (1 << (row & 7))`). When `Batch::finish()` runs, columns with no nulls publish `validity = NULL` so reporters can skip null checks.
- `Arena` allocates from large blocks (default 1 MiB) using pointer bumps. On `Arena::reset()`, multiple blocks are consolidated into a single block of their combined size so steady-state execution avoids per-row heap allocations.
- `BatchPool` recycles completed `Batch` objects after their atomic reference count reaches zero.
- `MemTracker` tracks process-wide bytes held by `Arena` and `Buf` allocations to report `fbmdr_stats.peak_memory`.
- `MappedFile` memory-maps input files for `fbmdr_report_file()`. Once all reporters release batches covering a contiguous prefix of at least 8 MiB, `Pipeline::chunk_done()` calls `MappedFile::release()` to drop finished pages from the resident set.

### 5. Bounded-Memory Pipeline and Threading (`src/pipeline.h`, `src/pipeline.cpp`, `src/core/threads.h`)

- **Producer thread (caller thread)**: Detects format (`resolve_format`), splits NDJSON on newline boundaries or scans JSON array windows, and submits `Chunk` objects to `ThreadPool`.
- **Backpressure**: `Pipeline` initializes a `Semaphore` with `tokens = clamp(memory_budget / (chunk_bytes * 3), 2, 4 * threads + 4)`. The producer acquires one token before submitting each chunk and only gets it back in `chunk_done()` after every reporter finishes all batches produced from that chunk.
- **Worker `ThreadPool`**: Size defaults to `runtime.threads` or `ThreadPool::default_threads()`. Workers parse chunks into batches and execute `host->parallel_for()` work submitted by reporters (bound via `thread_local ThreadPool *tl_pool` through `ScopedPool`).
- **Ordered dispatch**: When `runtime.preserve_order` is `true` (default), `complete_chunk()` buffers out-of-order chunks in `ready_` keyed by `chunk->seq` and delivers them sequentially.
- **Reporter threads**: Each configured reporter runs its own `std::thread` popping `Batch*` from its `Queue<Batch *>`. A reporter's `write_batch()` is called by one thread at a time. Reporters that retain batches past `write_batch()` use `host->batch_retain()` and `host->batch_release()`.
- **Shutdown order (`Pipeline::finish`)**:
  1. Wait for all submitted chunks to be parsed and enqueued (`delivered_.wait()`).
  2. Close reporter queues and join all reporter threads.
  3. Call `flush()` and `close()` on each reporter (even on early stop/error, `close()` is called on non-failed reporters so output files remain valid).
  4. Wait for all retained batches and chunks to finish (`inflight_.wait()`).
  5. Call `destroy()` on every reporter instance.

### 6. Reporter ABI, Registry, and Host API (`include/fbmdr_reporter.h`, `src/registry.cpp`, `src/host_api.cpp`)

- Built-in reporters, dynamic plugins, and host-registered reporters all implement `fbmdr_reporter_vtable` (`FBMDR_REPORTER_ABI_VERSION == 1`).
- Built-in reporters live in `src/reporters/<name>/` and register via `fbmdr_add_reporter()` in CMake (`cmake/FbmdrReporter.cmake`), which generates `builtin_reporters.inc` at configure time.
- Dynamic plugins export `fbmdr_plugin_init(const fbmdr_host_api *host, const fbmdr_reporter_vtable *const **out, size_t *count)`. `Registry::load_plugin()` loads shared libraries with `dlopen(..., RTLD_NOW | RTLD_LOCAL)` on POSIX or `LoadLibraryA` on Windows, validates ABI version, `struct_size`, name, and non-null callbacks, and keeps libraries loaded until `fbmdr_ctx_free()`.
- `fbmdr_host_api` provides logging, per-reporter error reporting, batch reference counting, typed dotted-key option getters, native JSON/NDJSON/CSV batch encoders, buffer deallocation, blocking HTTP requests (when `FBMDR_CURL=ON`), and `parallel_for` over the core thread pool.

### 7. Language SDKs (`include/fbmdr.hpp`, `bindings/csharp/Fbmdr/`)

- **C++17 SDK (`include/fbmdr.hpp`)**: Header-only wrapper (`fbmdr::Reporter`, `fbmdr::Init`, `fbmdr::Options`, `fbmdr::BatchView`, `fbmdr::ColumnView`) that catches C++ exceptions at the ABI boundary, translates them to `fbmdr_status` + `host->set_error()`, and exports vtables via `fbmdr::vtable_for<T>()` and `FBMDR_EXPORT_REPORTERS(...)`.
- **C# SDK (`bindings/csharp/Fbmdr/Fbmdr.csproj`)**: Targets `net8.0` with `<IsAotCompatible>true</IsAotCompatible>` and `<AllowUnsafeBlocks>true</AllowUnsafeBlocks>`. Uses `NativeLibrary.SetDllImportResolver` to resolve `libfbmdr` via `FBMDR_LIBRARY`, `runtimes/<rid>/native/`, or default .NET probing. Provides `FbmdrContext` for driving reports and `Reporter` + `ReporterExport` (`[UnmanagedCallersOnly]`) for registering C# reporters at runtime or exporting NativeAOT plugin libraries.

### 8. Licensing, Attestation, and Build Hardening (`src/license/`, `cmake/FbmdrHardening.cmake`, `scripts/`)

- `fbmdr_license` compiles `src/license/license.cpp` and `src/license/ed25519_verify.cpp` as C++20 with `-O3 -fomit-frame-pointer -ffunction-sections -fdata-sections` (and `-fno-semantic-interposition` on Linux).
- Licenses are verified offline against compiled-in Ed25519 public keys (`src/license/pubkeys.generated.h`) and a build-time UTC clock-skew floor (`FBMDR_BUILD_EPOCH`). Every `fbmdr_report_*` and `fbmdr_stream_open` call performs an O(1) cached license check (`CheckCachedLicense`).
- `fbmdr_attest(nonce[32], out_mac[64])` computes a runtime integrity attestation digest binding crypto self-tests, unmasked key material, library version, and caller nonce.
- `cmake/FbmdrHardening.cmake` enables stack protector, stack-clash protection, `_FORTIFY_SOURCE=2`, full RELRO, and non-executable stack on Linux, or `/GS` and Control Flow Guard on MSVC, when `FBMDR_HARDEN=ON`.
- `scripts/sign-manifest.mjs` and `scripts/verify-manifest.mjs` sign and verify release artifact directories as Ed25519 `FBMINT1` JSON manifests (`integrity.json`) with SHA-512 hashes per file.
