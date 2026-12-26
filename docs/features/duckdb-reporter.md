# DuckDB Reporter (`duckdb`)

Optional built-in DuckDB reporter, disabled by default (`FBMDR_DUCKDB=OFF`). Implementation: [src/reporters/duckdb/duckdb_reporter.cpp](../../src/reporters/duckdb/duckdb_reporter.cpp) and [src/reporters/duckdb/CMakeLists.txt](../../src/reporters/duckdb/CMakeLists.txt).

## Enabling at Build Time

```bash
# Auto-download official prebuilt libduckdb (v1.4.2 by default)
cmake -B build -DFBMDR_DUCKDB=ON

# Or point to a local directory containing duckdb.h and libduckdb
cmake -B build -DFBMDR_DUCKDB=ON -DFBMDR_DUCKDB_DIR=/path/to/duckdb
```

When enabled, `fbmdr_features()` includes `duckdb`.

## Options

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `path` | string | (required) | DuckDB database file path, or `":memory:"`. |
| `table` | string | `"report"` | Target table name (quoted as an SQL identifier). |
| `mode` | string | `"append"` | `"append"`, `"replace"` (`DROP TABLE IF EXISTS` + create), or `"truncate"` (`DELETE FROM` after create). |
| `create` | boolean | `true` | Execute `CREATE TABLE IF NOT EXISTS` from schema fields. |

## Column Type Mapping and Appender Behavior

| `fbmdr_type` | DuckDB SQL / Logical Type | Transfer Method |
| --- | --- | --- |
| `BOOL` | `BOOLEAN` / `DUCKDB_TYPE_BOOLEAN` | Direct `memcpy` |
| `INT32` | `INTEGER` / `DUCKDB_TYPE_INTEGER` | Direct `memcpy` |
| `INT64` | `BIGINT` / `DUCKDB_TYPE_BIGINT` | Direct `memcpy` |
| `FLOAT32` | `FLOAT` / `DUCKDB_TYPE_FLOAT` | Direct `memcpy` |
| `FLOAT64` | `DOUBLE` / `DUCKDB_TYPE_DOUBLE` | Direct `memcpy` |
| `TIMESTAMP` | `TIMESTAMP` / `DUCKDB_TYPE_TIMESTAMP` | Direct `memcpy` (both store UTC microseconds) |
| `STRING`, `JSON` | `VARCHAR` / `DUCKDB_TYPE_VARCHAR` | `duckdb_vector_assign_string_element_len()` |

- Writes batches in chunks of `duckdb_vector_size()` via `duckdb_appender_create()` and `duckdb_append_data_chunk()`.
- Copies NULL bits from `fbmdr_column.validity` into DuckDB vector validity masks when `col.validity != NULL`.
- `flush()` calls `duckdb_appender_flush()`. `close()` closes and destroys the appender, logical types, connection, and database, and reports `rows_written`.
