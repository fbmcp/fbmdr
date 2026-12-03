# Feature: configuration, input and schema

One JSON config tells fbmdr how to run, where the records are, which values become which typed columns, and where the rows go.
This page covers `runtime` and `input`.
Reporters are on [file-reporters.md](file-reporters.md) and [http-reporter.md](http-reporter.md).

## Config file rules

- The config is one JSON object with `runtime` (optional), `input` (required) and `reporters` (required, not empty).
- `//` and `/* */` comments and trailing commas are allowed (`src/json/dom.cpp`).
- `${env:NAME}` and `${env:NAME:-default}` are replaced with environment variables in every string of the config, reporter options included (`src/config.cpp:12`).
  An unset variable without a default becomes empty text and logs a warning.
  This keeps tokens and passwords out of config files.
- Relative paths for plugins and `plugin_dirs` are resolved against the config file's folder.
  Reporter output paths are opened as given, so they are relative to the process's current folder.

## `runtime`

Defaults are in `src/config.h:17`; limits are applied in `src/config.cpp:88`.

| Key | Default | Meaning |
|---|---|---|
| `threads` | all cores | Parser threads in the pool. |
| `batch_rows` | 65536 | Most rows in one batch (capped at 16,777,216). |
| `chunk_kb` | 16384 (16 MiB) | Input bytes per parse task (at least 4 KiB). |
| `memory_budget_mb` | 256 | Bound for data in flight (at least 8). It sets how many chunks may be in flight; see [../performance/bounded-memory.md](../performance/bounded-memory.md). |
| `preserve_order` | true | Reporters get rows in input order. `false` delivers chunks as soon as they are parsed. |
| `on_row_error` | `skip` | What a bad record does: `skip` drops it, `null` keeps it with the bad fields set to null, `fail` stops the report. |
| `max_error_logs` | 10 | How many skipped records are logged. All of them are counted in `rows_rejected`. |
| `plugin_dirs` | `[]` | Load every `.so`, `.dylib` or `.dll` in these folders. |

## `input`

| Key | Meaning |
|---|---|
| `format` | `auto` (default), `json` (one document), or `ndjson` (one document per line; `jsonl` and `jsonlines` mean the same). |
| `records` | Where the records are. See below. |
| `fields` | The columns, in order. Required and not empty. |

**`format: auto`** picks NDJSON when the first non-empty line is exactly one complete JSON value and more data follows it (`src/pipeline.cpp:376`).
Otherwise the input is one JSON document.

**`records`** has three forms (`src/json/splitter.cpp:93`):

| Value | Records |
|---|---|
| left out or `"auto"` | A top-level array gives one record per element; anything else is one record. |
| `"$"` | The whole document (or each NDJSON line) is one record. |
| `"$.data.items[*]"` | Each element of `data.items`. The path must end with `[*]`, and only there. |

For NDJSON the same rule applies to each line, so a line that holds an array gives one record per element.
If the path is not in the input, fbmdr logs a warning and reports no rows.

## Fields

Each entry of `fields` has:

| Key | Default | Meaning |
|---|---|---|
| `name` | required | Column name. Must be unique. |
| `type` | `string` | One of the types below. |
| `path` | `$.<name>` | Where the value is, relative to the record. `$`, `.key`, `['key with spaces']`, `[3]`. No `[*]`. |
| `default` | none | Value used when the field is missing or JSON `null`. Converted to the field type when the config loads. |
| `required` | false | A missing value is a row error. |
| `format` | `auto` | Timestamps only: `auto`, `iso8601` (or `rfc3339`), `epoch_s` (or `unix`), `epoch_ms`, `epoch_us`, `epoch_ns`. |

Two fields may use the same path; the value is read once and converted for each (see [../data-flow.md](../data-flow.md)).

## Types

The type names and their aliases are in `src/schema.cpp:43`.
The in-memory layout is fixed by the ABI (`include/fbmdr_reporter.h:64`).

| Type (aliases) | Accepts | Stored as |
|---|---|---|
| `bool` (`boolean`) | `true`/`false`, numbers (0 is false), strings `true`/`false`/`yes`/`no`/`y`/`n`/`1`/`0` (any case) | uint8 |
| `int32` | integers, integral numbers (`1e3`, `12.0`), numeric strings; checked against the int32 range | int32 |
| `int64` (`int`, `integer`) | as `int32` | int64 |
| `float32` | numbers, numeric strings | float |
| `float64` (`float`, `double`, `number`) | numbers, numeric strings | double |
| `timestamp` (`datetime`) | ISO 8601 / RFC 3339 text (`YYYY-MM-DD`, `YYYY-MM-DDTHH:MM[:SS[.ffffff]][Z\|±HH:MM]`, space instead of `T` is fine) or epoch numbers | int64 microseconds, UTC |
| `string` (`text`) | strings (unescaped); numbers and literals as their raw text; objects and arrays as raw JSON | UTF-8 view |
| `json` | any value, kept as raw JSON text (strings keep their quotes) | UTF-8 view |

A timestamp with `format: auto` takes ISO text, or a number whose unit is guessed from its size: below 1e11 seconds, below 1e14 milliseconds, below 1e17 microseconds, otherwise nanoseconds (`src/json/mapper.cpp:178`).
An `epoch_us` integer is kept exact; other epoch values go through a double.

## Missing values, nulls and row errors

The mapper decides each field of a row in this order (`src/json/mapper.cpp:429`):

1. A value was found and converted: the field is valid.
2. Missing or JSON `null`, and a `default` exists: the default is stored and the field is valid.
3. Missing, `required: true`, and the policy is not `null`: the row is a row error.
4. Otherwise the field is null: its validity bit is cleared and its slot is zeroed.

A value that does not fit its type (for example `"oops"` for an `int64`) is a row error.
With `on_row_error: null` it makes only that field null and the row is kept.
Malformed JSON in a record is a parse error; `skip` and `null` drop the record, `fail` stops with `FBMDR_ERR_PARSE`.
Every dropped record adds 1 to `rows_rejected`, and the first `max_error_logs` are logged with their byte offset.
