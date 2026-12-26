# SQLite Reporter (`sqlite`)

Built-in SQLite3 reporter compiled by default (`FBMDR_REPORTER_SQLITE=ON`) using the vendored SQLite amalgamation in `vendor/sqlite3/`. Implementation: [src/reporters/sqlite/sqlite_reporter.cpp](../../src/reporters/sqlite/sqlite_reporter.cpp).

## Options

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `path` | string | (required) | SQLite database file path, or `":memory:"`. |
| `table` | string | `"report"` | Target table name (quoted as an SQL identifier). |
| `mode` | string | `"append"` | `"append"` (insert into existing table), `"replace"` (`DROP TABLE IF EXISTS` + create), or `"truncate"` (`DELETE FROM` after create). |
| `create` | boolean | `true` | Execute `CREATE TABLE IF NOT EXISTS` using schema column types. |
| `timestamp` | string | `"text"` | `"text"` (ISO 8601 UTC string in a `TEXT` column) or `"integer"` (UTC microseconds in an `INTEGER` column). |
| `rows_per_statement` | integer | `0` (auto) | Rows per multi-row `INSERT` statement. When `<= 0`, uses `min(32766 / num_fields, 500)`. |
| `pragmas` | object | see below | Map of `PRAGMA name -> value` applied on open, overriding or extending defaults. |

Default PRAGMAs applied before user overrides:

- `journal_mode = WAL`
- `synchronous = NORMAL`
- `temp_store = MEMORY`
- `cache_size = -65536` (64 MiB)

## Column Type Mapping

- `bool`, `int32`, `int64` -> `INTEGER`
- `float32`, `float64` -> `REAL`
- `timestamp` -> `TEXT` (when `timestamp: "text"`) or `INTEGER` (when `timestamp: "integer"`)
- `string`, `json` -> `TEXT`

## Execution Details

- Opens the database with `SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX` (each reporter runs on its own single thread).
- Wraps each batch in a `BEGIN` / `COMMIT` transaction (with `ROLLBACK` on error).
- Caches up to two persistent prepared statements (`SQLITE_PREPARE_PERSISTENT`): one for full `rows_per_statement` chunks and one for a batch's tail chunk.
- Binds `string` and `json` columns with `sqlite3_bind_text64(..., SQLITE_STATIC, SQLITE_UTF8)` for zero-copy insertion.
- On `close()`, runs `PRAGMA wal_checkpoint(TRUNCATE)` and closes the database with `sqlite3_close_v2()`.
- Reports `rows_written`.
