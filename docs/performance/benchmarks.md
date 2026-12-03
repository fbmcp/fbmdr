# Benchmarks

fbmdr has one benchmark program, `fbmdr-bench` (`bench/bench.cpp`).
It is built when `FBMDR_BUILD_BENCH` is on (the default).

## What it measures

It generates two inputs in memory with the same records: NDJSON, and one JSON document `{"data":{"items":[...]}}`.
Each record has eight mapped fields: an int64, two nested strings, an ISO timestamp, a float, a bool, a JSON array and a string with escaped quotes.
Then it runs six reports with `fbmdr_report_buffer` and prints, for each, input MB/s, rows/s, output MB and peak memory:

| Line | What it shows |
|---|---|
| `ndjson -> null` | Splitting and mapping NDJSON only; the `null` reporter writes nothing. |
| `json -> null` | Navigating to `$.data.items[*]`, splitting the array with the stage 1 scanner, and mapping. |
| `ndjson -> csv` / `json` / `xlsx` | Parsing plus encoding and writing a file. |
| `ndjson -> sqlite` | Parsing plus SQLite inserts, with `synchronous=OFF` and `journal_mode=OFF`. |

The input is already in memory, so disk reads are not measured.
Output files go to a folder you choose, so disk writes are.
"Peak" is `MemTracker`'s peak: bytes in batch arenas and core buffers. It is not the process's resident memory (see [bounded-memory.md](bounded-memory.md)).

## How to run

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release        # FBMDR_NATIVE=ON by default
cmake --build build -j
./build/bench/fbmdr-bench [rows=2000000] [threads=0 (all)] [out_dir=/tmp]
```

Build in Release; a Debug or sanitizer build is many times slower.
Close other heavy programs; the run uses every core.

## Numbers

Measured on 2026-12-03 on an Apple M4 (10 cores), Release, `FBMDR_NATIVE=ON`, 2,000,000 rows (384 MB NDJSON, 386 MB JSON), all threads:

| Report | MB/s | rows/s | peak (MB) |
|---|---|---|---|
| ndjson → null | 3,232 - 3,324 | 16.8 - 17.3 M | 176 - 189 |
| json → null | 1,697 - 3,253 | 8.8 - 16.8 M | 79 |
| ndjson → csv | 1,707 - 1,997 | 8.9 - 10.4 M | 201 |
| ndjson → json | 1,400 | 7.3 M | 190 |
| ndjson → xlsx | 593 | 3.1 M | 237 |
| ndjson → sqlite | 499 | 2.6 M | 189 |

Ranges are two consecutive runs; the first run of a process is often slower (cold page cache and CPU frequency).

## What the numbers mean

- **Parse-only lines** are the ceiling.
  No reporter can be faster than them, because every reporter receives the batches these lines produce.
- **CSV and JSON** lose about half of the parse speed to encoding and writing.
  The encoders run in parallel slices, so they scale with cores ([output-encoding.md](output-encoding.md)).
- **XLSX** is bound by deflate, even at level 1 and split across cores.
- **SQLite** is bound by SQLite itself: inserts into one table run on one thread.
- **Peak memory** stays near 200 MB for a 384 MB input, and does not grow with input size; it follows `memory_budget_mb` (256 by default).

Earlier versions of the README quoted about 5 GB/s for parse-only.
The runs above did not reproduce that, so treat any number as specific to the machine and the day, and measure on your own hardware.

## Other measurements in the tests

The test suite checks correctness, not speed.
`tests/test_core.cpp` compares every SIMD kernel and the stage 1 scanner with a scalar reference, so a faster kernel cannot silently change results.
