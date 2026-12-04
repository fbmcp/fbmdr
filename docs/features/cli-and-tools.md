# Feature: command line tools

The build makes two tools when `FBMDR_BUILD_TOOLS` is on (the default).
Both are thin: `fbmdr-cli` only calls the C API, and `gen-data` does not use the library at all.

## `fbmdr-cli` (`tools/fbmdr-cli/main.cpp`)

Runs one report from a config file.

```sh
fbmdr-cli --config report.json --input data.ndjson          # file, memory mapped
cat data.ndjson | fbmdr-cli --config report.json --stdin     # streaming, 1 MiB reads
fbmdr-cli --config report.json --list-reporters              # reporter types this config can use
```

| Option | Meaning |
|---|---|
| `-c, --config FILE` | The report config (required). |
| `-i, --input FILE` | Input file; uses `fbmdr_report_file`. |
| `--stdin` | Read stdin; uses the stream API. |
| `-p, --plugin FILE` | Load a reporter plugin (repeatable). |
| `--license FILE` | The fbmdr license file. Default: `FBMDR_LICENSE`, `FBMDR_LICENSE_FILE`, then `fbmdr.lic` ([licensing.md](licensing.md)). |
| `--list-reporters` | Print the known reporter types and exit. |
| `-v`, `-vv` | Info or debug logging. |
| `-q, --quiet` | Only errors. |
| `--json-stats` | Print the stats as one JSON line on stdout. |
| `--version` | Print version and features. |

Without `--quiet`, a stats summary goes to stderr: input size, rows, rejected rows, time, MB/s, rows/s, peak memory, and one line per reporter.
Exit codes: 0 on success, 1 when the config or the report fails (the message goes to stderr), 2 for bad arguments.
A real run with its output is on [../data-flow.md](../data-flow.md).

## `gen-data` (`tools/gen-data/main.cpp`)

Writes synthetic test data quickly.

```sh
gen-data --rows 1000000 --format ndjson --out data.ndjson
gen-data --rows 1000 --format json --out data.json      # {"data":{"items":[...]}}
```

Each record looks like:

```json
{"id":1,"user":{"name":"user_1","email":"u1@example.com"},"ts":"2026-01-01T00:00:01Z",
 "amount":12.34,"active":true,"tags":["a","b"],"note":"text with \"quotes\", commas"}
```

`examples/configs/*.json` are configs for this shape (`csv.json`, `json.json`, `xlsx.json`, `sqlite.json`, `duckdb.json`, `fan_out.json`, `plugin.json` and the `http_*.json` files).
The benchmark tool `fbmdr-bench` is described on [../performance/benchmarks.md](../performance/benchmarks.md).
