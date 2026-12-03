# Data flow: one input, end to end

This page follows three NDJSON lines through fbmdr, from the bytes that come in to the files that go out.
The input has the shape fbmcp-w writes (see [system.md](system.md)); fbmdr does not care, any JSON works.

## The example

`report.json`:

```json
{
  "runtime": { "on_row_error": "skip" },
  "input": {
    "format": "ndjson",
    "fields": [
      { "name": "run_id",   "path": "$.run.id",         "type": "string" },
      { "name": "file",     "path": "$.source.path",    "type": "string" },
      { "name": "line",     "path": "$.line",           "type": "int64" },
      { "name": "event_ts", "path": "$.ts",             "type": "int64" },
      { "name": "when",     "path": "$.ts",             "type": "timestamp", "format": "epoch_ns" },
      { "name": "level",    "path": "$.attrs['level']", "type": "string" },
      { "name": "msg",      "path": "$.attrs['msg']",   "type": "string" }
    ]
  },
  "reporters": [
    { "type": "csv",  "path": "-" },
    { "type": "json", "path": "out.ndjson" }
  ]
}
```

`in.ndjson` (three lines):

```
{"ts":1732874400000000000,"has_time":true,"line":42,"raw":"... timeout \"usb\"","run":{"id":"r-7"},"source":{"archive":"setup.zip","path":"logs/app.log"},"attrs":{"level":"ERROR","msg":"timeout \"usb\""}}
{"ts":1732874401000000000,"line":43,"run":{"id":"r-7"},"source":{"path":"logs/app.log"},"attrs":{"level":"WARN"}}
{"ts":"oops","line":44}
```

Run:

```sh
fbmdr-cli --config report.json --input in.ndjson --json-stats
```

Output (this is a real run):

```
run_id,file,line,event_ts,when,level,msg
fbmdr[warn]: skipping record at byte 352: field 'event_ts' (int64): not an integer
r-7,logs/app.log,42,1732874400000000000,2024-11-29T10:00:00Z,ERROR,"timeout ""usb"""
r-7,logs/app.log,43,1732874401000000000,2024-11-29T10:00:01Z,WARN,
{"bytes_in":376,"records_in":3,"rows_out":2,"rows_rejected":1,"batches":1, ... }
```

`out.ndjson`:

```
{"run_id":"r-7","file":"logs/app.log","line":42,"event_ts":1732874400000000000,"when":"2024-11-29T10:00:00Z","level":"ERROR","msg":"timeout \"usb\""}
{"run_id":"r-7","file":"logs/app.log","line":43,"event_ts":1732874401000000000,"when":"2024-11-29T10:00:01Z","level":"WARN","msg":null}
```

## The stages

```
config text ─▶ 1 Config ─▶ 2 Pipeline + reporters start
input file  ─▶ 3 mmap ─▶ 4 format ─▶ 5 chunks ─▶ 6 map to batch ─▶ 7 ordered dispatch ─▶ 8 reporters ─▶ 9 finish + stats
```

### 1. Config

`fbmdr_ctx_create_from_config_file()` reads the file and calls `parse_config()` (`src/config.cpp:63`).
Environment references are replaced first.
`parse_schema()` compiles each field path: `$.attrs['level']` becomes the steps `attrs` → `level`.
No field sets `default`, so a missing value will be null.
The runtime keeps its defaults except `on_row_error` (see [features/input-and-schema.md](features/input-and-schema.md)).

### 2. Pipeline and reporters start

`fbmdr_report_file()` builds a `Pipeline` (`src/pipeline.cpp:51`).
It sizes the thread pool (all cores) and the number of in-flight chunk tokens from `memory_budget_mb` and `chunk_kb`.
`Pipeline::start()` (`src/pipeline.cpp:92`) looks up `csv` and `json` in the registry and calls each vtable's `create()` with the reporter's own options and the schema (seven `fbmdr_field`s).
The CSV reporter opens stdout and writes the header line right away.
The JSON reporter opens `out.ndjson`.
Then one thread starts per reporter, each waiting on its own queue.

### 3. Memory map

`MappedFile::open()` maps the file read-only and tells the kernel it will be read in order (`src/core/mmap.cpp:89`).
No byte is copied: every later stage points into this mapping.

### 4. Format

`resolve_format()` (`src/pipeline.cpp:376`) returns NDJSON because the config says so.
With `"format": "auto"` it would also pick NDJSON here, because the first line is one complete JSON value and more lines follow.

### 5. Chunks

`produce_ndjson()` (`src/pipeline.cpp:399`) cuts the input into chunks of about `chunk_kb` bytes, always ending at a newline.
This input is 376 bytes, so it is one chunk.
Before the chunk goes to a worker, `submit()` takes one in-flight token; if none is free, the producer waits.

### 6. Map records into a batch

A worker runs `parse_chunk()` (`src/pipeline.cpp:213`).
It takes a `RecordMapper` from a pool and a `Batch` sized from the average line length.
For every line it trims whitespace and calls `RecordMapper::map()` (`src/json/mapper.cpp:408`):

- **Line 1.** The mapper walks the object once.
  `has_time` and `raw` lead to no field, so they are skipped with SIMD scanning.
  `ts` leads to a trie node with two fields, so the one number is converted twice: `event_ts` stores the int64 as is, `when` divides by 1000 and stores microseconds.
  `run.id`, `source.path`, `attrs.level` are strings without backslashes, so the batch stores a pointer into the mapped file and a length; nothing is copied.
  `attrs.msg` contains `\"`, so it is unescaped into the batch's arena.
- **Line 2.** `attrs.msg` is missing.
  The field has no default, so its validity bit is cleared and its slot is zeroed.
- **Line 3.** `"oops"` is a string, not an integer, so `event_ts` reports a type error.
  With `on_row_error: skip` the row is not committed, `rows_rejected` goes up, and a warning with the byte offset is logged (`src/pipeline.cpp:190`).

The batch now holds two rows: seven values arrays, plus one validity bitmap that only `msg` keeps because only it has a null (`src/batch.cpp:37`).

### 7. Ordered dispatch

`complete_chunk()` (`src/pipeline.cpp:289`) puts the chunk in a map keyed by its sequence number and delivers every chunk that is next in order.
`deliver()` stamps each batch with its `index` and `first_row`, sets its reference count to the number of reporters (two), and pushes the same batch pointer onto both reporter queues.
The batch is shared; it is never copied per reporter.

### 8. Reporters write

Each reporter thread pops the batch and calls `write_batch()`.

- `csv` encodes the rows with `csv_encode_rows()` and writes them with one `writev`.
  `msg` holds a quote, so the field is quoted and the quote doubled; the null `msg` becomes the empty `null` text.
- `json` encodes one object per row with pre-escaped keys; the timestamp is written as ISO 8601 text and the null as `null`.

Each reporter then releases the batch.
When the second release comes, the batch returns to the pool, the chunk's token is freed, and (for large files) the mapped pages of that chunk are released.

### 9. Finish

`Pipeline::finish()` (`src/pipeline.cpp:635`) waits until every chunk is delivered, closes the queues, joins the reporter threads, then calls `flush()` and `close()` on each reporter.
`close()` fills `fbmdr_reporter_stats` (rows and bytes written).
The C API adds elapsed time and peak memory and returns `FBMDR_OK`, because skipped rows are not an error.

## Other entry points

| Entry point | What changes |
|---|---|
| `fbmdr_report_buffer()` | Stage 3 is skipped; the caller's buffer is used in place. |
| `fbmdr_stream_feed()` | Bytes are appended to a staging buffer. Whenever at least `chunk_kb` bytes are staged, the complete part (up to the last newline, or up to the last complete array element for JSON) becomes a segment that chunks point into; the incomplete tail stays for the next call (`src/pipeline.cpp:528`). |
| A JSON document with `records` | Stage 5 first walks to the records array with `navigate()`, then `ElementScanner` splits it into one span per element; chunks hold lists of spans instead of byte ranges (`src/pipeline.cpp:446`). |
