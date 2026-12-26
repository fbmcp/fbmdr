# Excel Reporter (`xlsx`)

Built-in streaming `.xlsx` (OOXML SpreadsheetML) reporter compiled by default (`FBMDR_REPORTER_XLSX=ON`) using vendored `miniz` (`vendor/miniz/`). Implementation: [src/reporters/xlsx/xlsx_reporter.cpp](../../src/reporters/xlsx/xlsx_reporter.cpp) and [src/encode/zip_writer.cpp](../../src/encode/zip_writer.cpp).

## Options

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `path` | string | (required) | Output `.xlsx` file path. |
| `sheet` | string | `"Report"` | Base worksheet name (sanitized to remove `[]:*?/\\` and truncated to 31 characters). Additional sheets are suffixed `_2`, `_3`, etc. |
| `header` | boolean | `true` | Write a bold header row at row 1 of every sheet. |
| `freeze_header` | boolean | `true` | Freeze row 1 (`topLeftCell="A2"`) when `header` is `true`. |
| `compression` | integer | `1` | Deflate compression level `1..9`. |
| `max_rows_per_sheet` | integer | `1048576` | Maximum rows per sheet (`2..1048576`, header row included). |

## Streaming and Compression Architecture

- **Flat memory**: Worksheet XML is streamed directly into the ZIP archive with inline strings (`t="inlineStr"`) rather than a global shared strings table, keeping memory constant regardless of row count.
- **Parallel XML encoding and deflation**: For batches of 4,096 or more rows, `XlsxReporter::write_rows()` splits the batch into up to 64 slices, encodes XML and compresses each slice with `Deflater` + `crc32_update` in parallel via `host->parallel_for()`, and writes the compressed streams sequentially into `ZipWriter`.
- **Automatic sheet rollover**: Starts a new worksheet automatically when `sheet_rows` reaches `max_rows_per_sheet` or uncompressed worksheet XML exceeds 3 GiB.
- **Cell formatting**:
  - `string` and `json`: Truncated to 32,767 bytes on a valid UTF-8 boundary, XML-escaped (dropping invalid XML 1.0 control bytes), with `xml:space="preserve"` when leading/trailing spaces or leading newlines are present.
  - `bool`: Written as boolean cell `t="b"` (`0` or `1`).
  - `timestamp`: Converted to Excel serial date numbers (`excel_serial_from_us`) with style `s="1"` (`yyyy-mm-dd hh:mm:ss`).
  - `int32`, `int64`, `float32`, `float64`: Written as numeric cells (non-finite floats are omitted).
  - NULL values: Cell element is omitted.
- On `close()`, writes `[Content_Types].xml`, `_rels/.rels`, `xl/workbook.xml`, `xl/_rels/workbook.xml.rels`, and `xl/styles.xml`, then finalizes the ZIP central directory.
- Reports `rows_written` and `bytes_written`.
