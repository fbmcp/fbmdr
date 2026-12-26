# JSON Reporter (`json`)

Built-in JSON/NDJSON reporter compiled by default (`FBMDR_REPORTER_JSON=ON`). Implementation: [src/reporters/json/json_reporter.cpp](../../src/reporters/json/json_reporter.cpp) and [src/encode/encode.cpp](../../src/encode/encode.cpp).

## Options

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `path` | string | (required) | Output file path, or `"-"` for `stdout`. |
| `layout` | string | `"ndjson"` | Output layout: `"ndjson"` (alias `"jsonl"`, one JSON object per line) or `"array"` (a JSON array `[\n{...},\n{...}\n]\n`). |

## Encoding Behavior

- `JsonEncoder` pre-escapes all column key prefixes (`"name":`) once on the first batch.
- `JsonReporter::write()` encodes row slices in parallel using `ParallelEncoder` and writes the resulting buffers in order via `FileWriter::write_bufs()`.
- String values are scanned with `simd::find_json_escape()` to copy unescaped spans directly and escape quotes, backslashes, and control bytes (`< 0x20`).
- `FBMDR_TYPE_JSON` columns are emitted verbatim as raw JSON values; NULL values are emitted as `null`; timestamps are emitted as ISO 8601 UTC strings.
- Reports `rows_written` and `bytes_written`.
