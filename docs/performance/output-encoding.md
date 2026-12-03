# Fast output: encoders, files, deflate, databases, HTTP

Once rows are in a batch, each reporter turns them into bytes.
This page lists what each output path does to stay fast.

## Shared encoders (`src/encode/encode.cpp`)

- **JSON.** `JsonEncoder` escapes every column name once into `"name":` and reuses it for every row (`src/encode/encode.cpp:157`).
  String values are copied in runs between bytes that need escaping, found with `find_json_escape` 16-32 bytes at a time.
- **CSV.** A field is quoted only when `find_csv_special` finds the delimiter, the quote or a line break in it (`src/encode/encode.cpp:189`).
- **Numbers and times** use `std::to_chars` and a hand-written ISO 8601 writer; no `printf`, no locale.

## Parallel encoding of one batch (`src/reporters/builtin.h:35`)

`ParallelEncoder` splits a batch into slices of at least 2,048 rows (at most 64 slices) and encodes them on the thread pool with `host->parallel_for`.
Each slice has its own buffer, reused for every batch.
The slices are then written in order with one `writev` call (`src/encode/file_writer.cpp:67`), so they are never joined into one buffer.
`csv` and `json` work this way.

## XLSX: parallel deflate into a streaming ZIP

- Batches of 4,096 rows or more are cut into up to 64 slices; each slice is turned into sheet XML and deflated on its own core (`src/reporters/xlsx/xlsx_reporter.cpp:222`).
- Every slice except the last of an entry ends with a deflate sync flush, so the slices joined in order are one valid deflate stream (pigz style).
- Each slice's CRC-32 is computed on its own and joined with `crc32_combine` (`src/encode/zip_writer.cpp:52`).
  On ARMv8 the CRC uses the hardware `crc32` instructions, 8 bytes per step (`src/encode/zip_writer.cpp:26`).
- Sizes go in a data descriptor after each entry, so the writer never seeks back or buffers an entry.
- Deflate level 1 (the fastest) is the default (`compression` option).
- Strings are inline (no shared strings table), so nothing grows with the row count.

## SQLite (`src/reporters/sqlite/sqlite_reporter.cpp`)

- One transaction per batch (`BEGIN` … `COMMIT`).
- Multi-row `INSERT` statements with up to 500 rows each, prepared once with `SQLITE_PREPARE_PERSISTENT` and reused.
- Strings are bound with `SQLITE_STATIC`, so SQLite reads them straight from the input (`src/reporters/sqlite/sqlite_reporter.cpp:204`).
- Default pragmas favor speed with safety: WAL, `synchronous=NORMAL`, temp tables in memory, 64 MiB cache.
- The vendored SQLite is compiled with `SQLITE_THREADSAFE=2`, `SQLITE_DEFAULT_MEMSTATUS=0` and other options that remove overhead (`CMakeLists.txt:69`).

## DuckDB (`src/reporters/duckdb/duckdb_reporter.cpp`)

The appender receives whole data chunks.
Fixed-width columns, timestamps included (DuckDB also stores microseconds), are copied with `memcpy` from the batch's columns.

## HTTP (`src/reporters/http/http_reporter.cpp`, `src/http_client.cpp`)

- **Coalescing.** When the URL and headers do not depend on the row, rows from consecutive batches fill one request up to `batch.max_rows` / `batch.max_bytes`, so small batches do not make small requests (`append_coalesced`, line 728).
- **Parallel encoding.** Large runs of rows are encoded in parallel slices; whole slices that fit are copied into the request body, and only the slice that crosses a limit is split row by row.
  Many full requests from one batch are encoded and compressed in parallel, in waves of `max(2 × concurrency, 16)` so encoding overlaps with network I/O (`send_chunks`, line 805).
- **Parallel gzip.** Bodies of 256 KiB or more are compressed in up to 16 slices of at least 128 KiB, with sync flushes and a combined CRC, like XLSX (`gzip_buf_parallel`, line 432).
  Deflate state (about 330 KiB each) is pooled and reused (`DeflaterPool`, line 67).
- **Templates pre-rendered.** When a body template's prefix does not change while rows accumulate, it is rendered once at the start of the request and rows are encoded straight after it.
- **One I/O thread with libcurl multi.** `HttpEngine` keeps up to `concurrency` transfers in flight on one thread, reuses easy handles and connections (keep-alive, HTTP/2 multiplexing over TLS), and accepts compressed responses.
  The submit queue is bounded (`max(2 × concurrency, 8)`), so encoding waits when the network is the bottleneck.
- **Retries and rate limit** live on the I/O thread: delayed retries are kept sorted by due time, and a token bucket limits request starts.

## File writes (`src/encode/file_writer.cpp`)

Output goes to a raw file descriptor, not `FILE*` or streams.
Several buffers are written with one `writev` (up to 512 at a time); writes larger than 1 GiB are split.
On Windows `writev` is replaced by one write per buffer.
