# CSV Reporter (`csv`)

Built-in RFC 4180 CSV reporter compiled by default (`FBMDR_REPORTER_CSV=ON`). Implementation: [src/reporters/csv/csv_reporter.cpp](../../src/reporters/csv/csv_reporter.cpp) and [src/encode/encode.cpp](../../src/encode/encode.cpp).

## Options

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `path` | string | (required) | Output file path, or `"-"` for `stdout`. |
| `delimiter` | string | `","` | Single-character field delimiter (`"\t"` or `"tab"` for TSV). |
| `quote` | string | `"\""` | Single-character quote character. |
| `header` | boolean | `true` | Write a header row with schema field names. Ignored when `append` is `true`. |
| `null` | string | `""` | Text emitted for NULL values. |
| `newline` | string | `"lf"` | Line ending: `"lf"` (`\n`) or `"crlf"` (`\r\n`). |
| `quote_all` | boolean | `false` | Quote every field regardless of content. |
| `bool_as_int` | boolean | `false` | Write booleans as `1`/`0` instead of `true`/`false`. |
| `append` | boolean | `false` | Append to an existing file without writing a header. |

## Encoding and Safety Behavior

- **Parallel encoding**: `CsvReporter::write()` splits each batch across `host->parallel_for()` using `ParallelEncoder`, encodes each slice into a separate `Buf` with SIMD delimiter/quote scanning (`simd::find_csv_special`), and writes the buffers sequentially via `FileWriter::write_bufs()`.
- **CSV formula-injection protection**: Any text field starting with `=`, `+`, `-`, `@`, `\t`, or `\r` is always prefixed with `'` (`csv_append_field()` in `src/encode/encode.h`) so spreadsheet applications display it as text instead of evaluating a formula. There is no option to disable this behavior.
- **Timestamps**: Formatted as ISO 8601 UTC strings.
- **Stats**: Reports `rows_written` and `bytes_written`.
