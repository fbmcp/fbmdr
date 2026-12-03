# The parallel pipeline

fbmdr uses every core for parsing and lets each reporter run at its own pace, while reporters still see rows in input order.
The code is `src/pipeline.cpp`; the thread primitives are in `src/core/threads.*`.

## Threads

```
caller thread        producer: format, record boundaries, chunks  ──┐ takes a token per chunk
                                                                     ▼
thread pool (N)      parse_chunk(): records ─▶ batches          (one task per chunk)
                                                                     │
                     complete_chunk(): reorder by sequence number    │
                                                                     ▼
reporter threads     one per reporter: write_batch(batch)  ◀── same batch pointer for all
                     └─ may call host->parallel_for on the same pool
```

- **Producer.** The thread that called `fbmdr_report_*` or `fbmdr_stream_feed` finds record boundaries and cuts chunks.
  For NDJSON this is only a `memchr` for the newline near each chunk end (`src/pipeline.cpp:399`), so the producer is never the bottleneck.
  For a JSON array, the stage 1 scanner splits the array into record spans one `chunk_kb` window at a time, so workers start before the whole array is scanned (`src/pipeline.cpp:476`).
- **Workers.** `runtime.threads` workers (default: all cores) each map one chunk into batches.
  Each worker takes a `RecordMapper` from a pool, so the compiled key trie is built once per worker, not per chunk (`src/pipeline.cpp:153`).
- **Reporter threads.** One per reporter instance (`src/pipeline.cpp:131`).
  A slow reporter (SQLite, a remote API) does not stop a fast one (CSV) from writing; both are limited only by the shared chunk tokens ([bounded-memory.md](bounded-memory.md)).

## Order

Workers finish chunks in any order.
Each chunk has a sequence number; `complete_chunk()` stores finished chunks in a map and delivers all chunks that are next in line (`src/pipeline.cpp:289`).
`deliver()` then numbers the batches (`index`, `first_row`) and pushes each batch to every reporter's queue.
So every reporter sees exactly the input order, and `first_row` is the global row number.

With `preserve_order: false` chunks are delivered as soon as they are parsed.
That avoids waiting behind one slow chunk, at the cost of row order.

## Fan-out without copies

A batch is created once and shared by all reporters.
Its reference count starts at the number of reporters; each reporter releases it after `write_batch` (`src/pipeline.cpp:336`).
The last release returns it to the pool and drops one reference on its chunk.
So adding a reporter costs its own work, not another parse or another copy of the data.

## Parallel work inside reporters

A reporter thread binds the pipeline's thread pool (`ScopedPool`, `src/host_api.h`).
`host->parallel_for(n, fn, ctx)` splits `[0, n)` over the pool and waits.
The calling thread works on the job too, so it cannot deadlock waiting for busy workers (`src/core/threads.cpp:80`).
The built-in reporters use it to encode and compress one batch on many cores; see [output-encoding.md](output-encoding.md).

## Shutdown

`finish()` (`src/pipeline.cpp:635`) waits in a fixed order: all chunks delivered, reporter queues drained and threads joined, `flush` and `close` on each reporter, then every batch released.
The dispatching worker keeps a reference on the chunks it delivers until it leaves the dispatch loop, so the pipeline cannot be destroyed under it.
Errors and cancellation set one stop flag that workers, the producer and reporter threads check; the first error wins.
Changes to this code should be tested with ThreadSanitizer (`-DFBMDR_TSAN=ON`) and AddressSanitizer/UBSan (`-DFBMDR_SANITIZE=ON`) builds.
