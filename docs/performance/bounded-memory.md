# Bounded memory

fbmdr's memory use follows `runtime.memory_budget_mb`, not the size of the input.
A 10 GB file and a 10 MB file need about the same memory.
Five mechanisms make that true.

## 1. In-flight chunk tokens (back-pressure)

The producer cuts the input into chunks of `chunk_kb`.
Before a chunk goes to a worker, `submit()` takes a token from a counting semaphore (`src/pipeline.cpp:172`).
The token comes back only when every reporter has released every batch of that chunk (`chunk_done()`, `src/pipeline.cpp:349`).
When no token is free, the producer waits, and with it `fbmdr_stream_feed` or the file scan.
So a slow reporter slows the reader instead of letting batches pile up.

The number of tokens is set once per report (`src/pipeline.cpp:58`):

```
per_chunk = 3 × chunk_bytes          (input pages + batch + encoded output)
tokens    = memory_budget / per_chunk, clamped to [2, 4 × threads + 4]
```

With the defaults (256 MiB budget, 16 MiB chunks) that is 5 chunks in flight.
The reporter queues themselves are unbounded (`src/core/threads.h:77`) because the tokens already bound what can be in them.

## 2. Memory-mapped input with page release

`fbmdr_report_file` maps the file read-only with `MADV_SEQUENTIAL` and asks for read-ahead of the first 64 MiB (`src/core/mmap.cpp:89`).
Records and strings are read in place, never copied.
Mapped pages still count as resident memory once touched, so the pipeline gives them back:
when chunks finish, their byte ranges are merged into one "done up to here" offset, and every 8 MiB of progress the pages before it are dropped with `MADV_DONTNEED` and replaced by a fresh mapping of the same bytes (`src/pipeline.cpp:351`, `src/core/mmap.cpp:100`).
Small gaps (up to 4 KiB) between JSON records count as done.
On Windows `release()` does nothing yet (`src/core/mmap.cpp:62`), so resident memory there can grow with the file.

## 3. Pooled batches with bump arenas

A batch owns an `Arena` that starts at 1 MiB and grows by doubling blocks (`src/core/memory.cpp:44`).
Column arrays and unescaped strings come from it with a pointer bump; there is no `malloc` per row.
When the last reporter releases a batch, it returns to the `BatchPool` and its arena is reset, not freed.
If the arena had grown to several blocks, the reset merges them into one block of the total size, so the next use needs one allocation (`src/core/memory.cpp:70`).
In steady state the batches of the first chunks are reused for the rest of the input.

Batch capacity is guessed from the average record size, measured on the first 256 KiB of NDJSON and then kept as a running average (`src/pipeline.cpp:183`).
A good guess avoids both wasted preallocated rows and extra batches.

## 4. Zero-copy strings

A string without backslashes is stored as a pointer and length into the input (`src/json/mapper.cpp:166`).
Only strings with escapes are decoded, into the batch arena, and decoding never grows the text.
Raw `json` values are always views.
Reporters hand these views to their output without copying (for example SQLite binds them with `SQLITE_STATIC`).

## 5. Streaming outputs

Output reporters do not keep rows:

- `csv` and `json` write each batch and reuse their encode buffers.
- `xlsx` writes inline strings and streams deflated XML into the ZIP; sizes go in a data descriptor after the data, so nothing is buffered per entry.
- `http` holds at most one pending request body, a bounded queue of `max(2 × concurrency, 8)` requests (`src/http_client.cpp:350`), and encodes many chunks in waves of `max(2 × concurrency, 16)`.

## Streaming input

`fbmdr_stream_feed` copies each piece into a staging buffer.
When enough is staged, the complete part becomes a shared segment that chunks point into, and only the incomplete tail is copied into a new staging buffer (`src/pipeline.cpp:528`).
Segments are freed when their last chunk is done, so the same token limit bounds them.
One record larger than `chunk_kb` is still handled: the staging buffer grows until the record is complete.

## Measuring it

`fbmdr_stats.peak_memory` comes from `MemTracker` (`src/core/memory.cpp:13`).
It counts bytes held by `Buf`s and `Arena`s only: not mapped input pages, not memory inside SQLite, DuckDB or libcurl.
It is a process-wide counter reset at the start of each report, so two reports running at the same time in one process see each other's memory.
Use it to compare runs; use the OS (for example `/usr/bin/time -l`) for resident memory.
