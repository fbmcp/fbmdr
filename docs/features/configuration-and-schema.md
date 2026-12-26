# Configuration and Schema

`fbmdr` takes a single JSON object configuration containing `runtime` (optional), `input` (required), and `reporters` (required, non-empty array). Implementation: [src/config.cpp](../../src/config.cpp), [src/schema.cpp](../../src/schema.cpp), [src/json/path.h](../../src/json/path.h).

## Environment Variable Substitution

Before `runtime`, `input`, and `reporters` are parsed, `substitute_env()` walks every string in the JSON tree and expands:

- `${env:NAME}` — replaced with `getenv("NAME")` if set and non-empty; otherwise replaced with an empty string and logs a warning.
- `${env:NAME:-default}` — replaced with `getenv("NAME")` if set and non-empty; otherwise replaced with `default`.

## `runtime` Object

All fields are optional:

| Key | Type | Default | Constraints / Notes |
| --- | --- | --- | --- |
| `threads` | number | `0` | `0` uses `ThreadPool::default_threads()` (all cores). |
| `batch_rows` | number | `65536` | Clamped to `[1, 16777216]`; `0` resets to `65536`. |
| `chunk_kb` | number | `16384` (16 MiB) | Converted to bytes; minimum `4096` bytes. |
| `memory_budget_mb` | number | `256` | Converted to bytes; minimum `8` MiB. Bounds in-flight chunk tokens. |
| `preserve_order` | boolean | `true` | Reorders completed chunks by input sequence before dispatching to reporters. |
| `on_row_error` | string | `"skip"` | One of `"skip"`, `"null"`, or `"fail"`. |
| `max_error_logs` | number | `10` | Maximum per-row warning messages logged when skipping malformed/invalid rows. |
| `plugin_dirs` | string[] | `[]` | Directories scanned for `.so`/`.dylib`/`.dll` reporter plugins at pipeline start (resolved relative to config file directory). |

## `input` Object

| Key | Type | Default | Notes |
| --- | --- | --- | --- |
| `format` | string | `"auto"` | `"auto"`, `"json"`, or `"ndjson"` (aliases: `"jsonl"`, `"jsonlines"`). In `auto` mode, if the first non-empty line is a single complete JSON value followed by a newline, input is treated as NDJSON; otherwise JSON. |
| `records` | string | `""` (`auto`) | JSONPath locating the records array (e.g., `"$.data.items[*]"`). Empty string or `"auto"` auto-detects top-level arrays vs. single documents. |
| `fields` | object[] | (required) | Non-empty array of output column definitions. |

### JSONPath Subset

Supported syntax in `input.records` and `input.fields[].path` (`src/json/path.h`):

- Optional leading `$`
- Object keys: `.key`, `['key']`, `["key"]`
- Array element index: `[n]`
- Array wildcard: `[*]` (allowed only in `input.records`, rejected in `input.fields[].path`)

### Field Definitions (`input.fields[]`)

| Key | Type | Default | Notes |
| --- | --- | --- | --- |
| `name` | string | (required) | Unique column name. |
| `type` | string | `"string"` | Column type (see table below). |
| `path` | string | `"$." + name` | JSONPath relative to each record. |
| `required` | boolean | `false` | If `true`, missing or null values trigger a row error. |
| `format` | string | `"auto"` | Timestamp parser format: `"auto"`, `"iso8601"` / `"rfc3339"`, `"epoch_s"` / `"unix"`, `"epoch_ms"`, `"epoch_us"`, `"epoch_ns"`. |
| `default` | any | `null` | Value used when a field is missing or null; validated and converted to the field's declared type at config load time. |

### Supported Column Types

| Canonical Type (`fbmdr_type`) | Accepted Config Names | In-Memory Layout |
| --- | --- | --- |
| `FBMDR_TYPE_BOOL` | `bool`, `boolean` | `uint8_t` (`0` or `1`) |
| `FBMDR_TYPE_INT32` | `int32` | `int32_t` |
| `FBMDR_TYPE_INT64` | `int`, `int64`, `integer` | `int64_t` |
| `FBMDR_TYPE_FLOAT32` | `float32` | `float` |
| `FBMDR_TYPE_FLOAT64` | `float`, `float64`, `double`, `number` | `double` |
| `FBMDR_TYPE_TIMESTAMP` | `timestamp`, `datetime` | `int64_t` (UTC microseconds since 1970-01-01T00:00:00Z) |
| `FBMDR_TYPE_STRING` | `string`, `text` | `fbmdr_str` (UTF-8 pointer + length, not NUL-terminated) |
| `FBMDR_TYPE_JSON` | `json` | `fbmdr_str` (raw JSON text slice) |

## `reporters` Array

Each element is a JSON object with:

- `type` (required string): Registered reporter name (built-in, plugin, or host-registered).
- `name` (optional string): Label reported in `fbmdr_stats.reporters[].type` and error messages; defaults to `type`.
- `plugin` (optional string): Path to a shared library plugin to load before resolving `type` (resolved relative to the config file directory).
- Any additional keys are passed to the reporter via `fbmdr_reporter_init.options` and `options_json`.
