# HTTP Reporter (`http`)

Built-in HTTP reporter compiled when `FBMDR_CURL=ON` (default) and `FBMDR_REPORTER_HTTP=ON`. Implementation: [src/reporters/http/http_reporter.cpp](../../src/reporters/http/http_reporter.cpp), [src/http_client.cpp](../../src/http_client.cpp), [src/encode/template.cpp](../../src/encode/template.cpp).

## Options

### Request Target, Query, Headers, and Authentication

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `url` | string | (required) | URL template (default escape mode: URL percent-encoding). |
| `method` | string | `"POST"` | HTTP method (`POST`, `PUT`, `PATCH`, etc.). |
| `query` | object | `{}` | Map of query parameter name -> template value (URL-encoded and appended to `url`). |
| `headers` | object | `{}` | Map of header name -> template value (default escape mode: raw). |
| `auth` | object | none | Supports `{"type":"bearer","token":"..."}`, `{"type":"basic","username":"...","password":"..."}`, `{"type":"api_key","name":"X-API-Key","value":"...","in":"header\|query"}`, or `{"type":"none"}`. |

### Body Formatting and Templates

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `body.mode` | string | `"batch"` | `"batch"` (multiple rows per request) or `"per_row"` (one request per row). |
| `body.format` | string | auto | `"json_array"` (default in `batch`), `"ndjson"`, `"csv"`, `"json"` (default in `per_row`), `"form"` (`per_row` only), `"template"`, or `"none"`. |
| `body.template` | string | `""` | Body template when `body.format` is `"template"` (default escape mode: JSON). |
| `body.wrap_rows_as` | string | `""` | Shorthand for `body.format: "template"` with `body.template: {"<name>":{{rows}}}`. |
| `body.csv_header` | boolean | `true` | Include a CSV header line in each `csv` request body. |

Supported template placeholders (`src/encode/template.h`):

- `{{field}}`, `{{field|json}}`, `{{field|url}}`, `{{field|raw}}` — value of a schema field for the current row
- `{{rows}}` — encoded rows array/payload in batch mode
- `{{row_count}}` — number of rows in the request
- `{{batch_index}}` — 0-based batch sequence number
- `{{request_index}}` — monotonic request counter
- `{{now}}` — current UTC timestamp in ISO 8601 format

If `Content-Type` is not set explicitly in `headers` and `body.format != "none"`, it defaults to `application/json` (`json_array`, `json`, `template`), `application/x-ndjson` (`ndjson`), `text/csv` (`csv`), or `application/x-www-form-urlencoded` (`form`).

### Batching, Compression, Concurrency, and Reliability

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `batch.max_rows` | integer | `5000` | Maximum rows per HTTP request (minimum `1`). |
| `batch.max_bytes` | integer | `16777216` (16 MiB) | Maximum uncompressed body bytes per request (minimum `1024`). |
| `compression` | string | `"none"` | `"none"` or `"gzip"` (adds `Content-Encoding: gzip`). Buffers >= 256 KiB compress in parallel slices via `host->parallel_for()` with combined CRC32. |
| `compression_level` | integer | `1` | Deflate level `1..9`. |
| `concurrency` | integer | `4` | Maximum concurrent in-flight requests on `libcurl`'s multi handle. |
| `rate_limit.requests_per_sec` | number | `0` | Token-bucket rate limit (`0` = unlimited). |
| `retry.max` | integer | `3` | Maximum retry attempts per request. |
| `retry.backoff_ms` | integer | `200` | Initial exponential backoff in milliseconds. |
| `retry.max_backoff_ms` | integer | `30000` | Maximum backoff cap in milliseconds. Respects HTTP `Retry-After` headers. |
| `retry.on_status` | integer[] | `[408, 429, 500, 502, 503, 504]` | HTTP status codes eligible for retry. Transport errors are also retried. |
| `success_status` | integer[] | `[]` | Explicit list of HTTP status codes treated as success; empty accepts any `2xx`. |
| `timeout_ms` | integer | `60000` | Per-request timeout in milliseconds (`HttpReporter` default `60000`). |
| `on_failure` | string | `"fail"` | `"fail"` (abort report with `FBMDR_ERR_HTTP`), `"skip"` (count failure and continue), or `"dead_letter"` (append failed requests as NDJSON to `dead_letter_path`). |
| `dead_letter_path` | string | (required if `dead_letter`) | Append-only NDJSON file path for failed requests. |
| `http2` | boolean | `true` | Enable HTTP/2 multiplexing on reused connections. |
| `verify_tls` | boolean | `true` | Verify TLS certificates. |
| `ca_file` | string | `""` | Custom CA certificate bundle path. |
| `proxy` | string | `""` | Proxy URL passed to `libcurl`. |

## Row Grouping and Coalescing

- When `url` or `headers` templates reference row fields in `batch` mode, rows within a batch are grouped by their rendered URL + headers key (preserving first-seen order) and split into `max_rows` / `max_bytes` chunks.
- When `url` and `headers` do not depend on row fields, small batches are coalesced across `write()` calls up to `batch.max_rows` or `batch.max_bytes` before submission, and flushed on `flush()` / `close()`.
- Reports `rows_written`, `bytes_written`, `requests`, and `failures`.
