# Feature: file and database reporters

Every entry in `reporters` has a `type`, an optional `name` (used in stats and error messages; defaults to the type) and an optional `plugin` (a library to load first).
All reporters of a config get the same rows from one parse of the input.
This page covers the built-in reporters that write files or databases.
The HTTP reporter has its own page, [http-reporter.md](http-reporter.md).

```json
"reporters": [
  { "type": "csv",    "path": "out/report.csv" },
  { "type": "xlsx",   "path": "out/report.xlsx", "sheet": "Errors" },
  { "type": "sqlite", "path": "out/report.db", "table": "events", "mode": "append" }
]
```

Output folders must exist; fbmdr does not create them.

## `csv` (`src/reporters/csv/csv_reporter.cpp`)

RFC 4180 text.

| Key | Default | Meaning |
|---|---|---|
| `path` | required | Output file; `-` is stdout. |
| `delimiter` | `,` | One character; `"\t"` or `"tab"` for TSV. |
| `quote` | `"` | One character. |
| `header` | true | Write the column names first. |
| `null` | `""` | Text for null values. |
| `newline` | `lf` | `lf` or `crlf`. |
| `quote_all` | false | Quote every field. Otherwise a field is quoted only when it holds the delimiter, the quote, or a line break. |
| `bool_as_int` | false | Write `1`/`0` instead of `true`/`false`. |
| `append` | false | Append to an existing file, without a header. |

Timestamps are written as ISO 8601 UTC text, for example `2024-11-29T10:00:00Z`.

A text value or column name that starts with `=`, `+`, `-`, `@`, a tab or a carriage return always gets a `'` in front
(`src/encode/encode.cpp`). Excel and other spreadsheets then show it as text instead of running it as a formula (CSV
injection): `=HYPERLINK("http://x")` is written as `'=HYPERLINK("http://x")`. Numbers are not changed. No option turns
this off. The same applies to CSV sent by the `http` reporter and the C API.

## `json` (`src/reporters/json/json_reporter.cpp`)

| Key | Default | Meaning |
|---|---|---|
| `path` | required | Output file; `-` is stdout. |
| `layout` | `ndjson` | `ndjson` (one object per line; `jsonl` also works) or `array` (`[ {...}, {...} ]`). |

Each row is one object with the columns in schema order.
Nulls are `null`, timestamps are ISO 8601 strings, `json` columns are inserted as raw JSON.

## `xlsx` (`src/reporters/xlsx/xlsx_reporter.cpp`)

An Excel workbook, streamed straight into the ZIP file.

| Key | Default | Meaning |
|---|---|---|
| `path` | required | Output file. |
| `sheet` | `Report` | Sheet name (cleaned to Excel's rules, at most 31 characters). Later sheets get `_2`, `_3`, ... |
| `header` | true | A bold header row. |
| `freeze_header` | true | Keep the header row visible while scrolling. |
| `compression` | 1 | Deflate level 1-9. 1 is the fastest. |
| `max_rows_per_sheet` | 1,048,576 | Rows per sheet, header included (2 to Excel's limit of 1,048,576). |

- Memory stays flat for any row count: strings are written inline (no shared strings table) and nothing is kept per row.
- A new sheet starts when the current one is full, or when its XML passes 3 GiB (`src/reporters/xlsx/xlsx_reporter.cpp:94`).
- Timestamps become real Excel dates (serial numbers with a date style). Booleans become Excel booleans.
- Strings longer than Excel's cell limit are cut at 32,767 bytes, on a UTF-8 boundary.
- Null cells and non-finite numbers are left empty.
- ZIP64 records are added only when the file grows past 4 GiB.

## `sqlite` (`src/reporters/sqlite/sqlite_reporter.cpp`)

SQLite is vendored and always built (unless `-DFBMDR_REPORTER_SQLITE=OFF`).

| Key | Default | Meaning |
|---|---|---|
| `path` | required | Database file; `:memory:` works for tests. |
| `table` | `report` | Table name. |
| `mode` | `append` | `append`, `replace` (drop and create) or `truncate` (delete all rows first). |
| `create` | true | Create the table if it is missing. |
| `timestamp` | `text` | `text` (ISO 8601) or `integer` (microseconds). |
| `rows_per_statement` | up to 500 | Rows per `INSERT`. Limited by SQLite's 32,766 bound parameters per statement. |
| `pragmas` | see below | Object of PRAGMA name → value, applied when the database opens. |

Default pragmas: `journal_mode=WAL`, `synchronous=NORMAL`, `temp_store=MEMORY`, `cache_size=-65536` (64 MiB).
Each batch is written in one transaction; a failed batch is rolled back.
On close the WAL is checkpointed.

## `duckdb` (`src/reporters/duckdb/duckdb_reporter.cpp`)

Built only with `-DFBMDR_DUCKDB=ON`.
CMake then downloads the prebuilt libduckdb release (1.4.2 by default), or uses `FBMDR_DUCKDB_DIR` if it points at a local `duckdb.h` and library.

| Key | Default | Meaning |
|---|---|---|
| `path` | required | Database file; `:memory:` for tests. |
| `table` | `report` | Table name. |
| `mode` | `append` | `append`, `replace` or `truncate`. |
| `create` | true | Create the table if it is missing. |

It uses DuckDB's appender with whole data chunks: fixed-width columns are copied with `memcpy`, and strings are handed over without escaping.

## `null` (`src/reporters/null/null_reporter.cpp`)

Counts rows and throws them away.
It is useful to measure parsing alone and to check an input against the schema without writing anything.

## Turning reporters off

Each built-in reporter has a CMake option `FBMDR_REPORTER_<NAME>` (for example `-DFBMDR_REPORTER_XLSX=OFF`).
`fbmdr_features()` names the SIMD kind and the optional parts that are compiled in (`curl`, `sqlite`, `xlsx`, `duckdb`), for example `neon,curl,sqlite,xlsx` (`src/fbmdr.cpp:186`).
`fbmdr-cli --list-reporters` prints every reporter type a config can use.
