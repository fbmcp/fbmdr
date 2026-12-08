# Feature: the HTTP reporter

The `http` reporter sends rows to any HTTP API.
Method, URL, headers, query, auth, body shape, batching, compression, concurrency, rate limit, retries and the meaning of success are all configurable, so one reporter fits most APIs.
It is built when libcurl is found and `FBMDR_CURL` is on (the default).
Source: `src/reporters/http/http_reporter.cpp` and `src/http_client.cpp`.

## Example: rows to fbmcp-c

fbmcp-c's `/ingest/rows` and `/ingest/summaries` expect `{"request": n, "rows": [...]}`.
This reporter produces exactly that:

```json
{
  "type": "http",
  "url": "https://fbmcp-c.example:5443/ingest/summaries",
  "auth": { "type": "bearer", "token": "${env:API_TOKEN:-dev-token}" },
  "body": { "format": "template", "template": "{\"request\": {{request_index}}, \"rows\": {{rows}}}" },
  "batch": { "max_rows": 1000 }
}
```

With the three-line input from [../data-flow.md](../data-flow.md) and the fields `run_id`, `level` and `line`, the server received this one request (a real run against `tests/http_server.py`):

```
POST /ingest/rows
authorization: Bearer dev-token
content-type: application/json

{"request": 0, "rows": [{"run_id":"r-7","level":"ERROR","line":42},{"run_id":"r-7","level":"WARN","line":43},{"run_id":null,"level":null,"line":44}]}
```

More examples: `examples/configs/http_bulk.json`, `http_per_row.json`, `http_form.json`.

## Options

| Key | Default | Meaning |
|---|---|---|
| `url` | required | URL template. `{{field}}` placeholders are URL-encoded. |
| `method` | `POST` | Any method; `HEAD` sends no body. |
| `headers` | none | Object of header templates (inserted as plain text). |
| `query` | none | Object of query parameters, URL-encoded and appended to the URL. |
| `auth` | none | `{"type":"bearer","token":".."}`, `{"type":"basic","username":"..","password":".."}`, or `{"type":"api_key","name":"X-API-Key","value":"..","in":"header"\|"query"}`. |
| `body.mode` | `batch` | `batch` (many rows per request) or `per_row` (one request per row). |
| `body.format` | `json_array` (`json` in `per_row`) | `json_array`, `ndjson`, `csv`, `template`, `none`; in `per_row` mode also `json` (one object) and `form` (URL-encoded fields, nulls left out). |
| `body.template` | none | Body text with placeholders (see below). Setting it alone implies `format: template`. |
| `body.wrap_rows_as` | none | Shortcut: `"items"` sends `{"items": [...]}`. |
| `body.csv_header` | true | Header line in `csv` bodies. |
| `batch.max_rows` | 5000 | Rows per request. |
| `batch.max_bytes` | 16 MiB | Body bytes per request (at least 1024). A request ends at whichever limit comes first. |
| `compression` | `none` | `gzip` compresses the body and sets `Content-Encoding: gzip`. |
| `compression_level` | 1 | Gzip level 1-9. |
| `concurrency` | 4 | Requests in flight. |
| `rate_limit.requests_per_sec` | unlimited | Token bucket on request starts. |
| `retry.max` | 3 | Retries after the first attempt. |
| `retry.backoff_ms` | 200 | First backoff; it doubles each retry. |
| `retry.max_backoff_ms` | 30000 | Backoff cap. |
| `retry.on_status` | 408, 429, 500, 502, 503, 504 | Status codes that are retried. Transport errors are retried too. |
| `success_status` | any 2xx | Status codes that count as success. |
| `timeout_ms` | 60000 | Per request. |
| `on_failure` | `fail` | After the last retry: `fail` ends the report with `FBMDR_ERR_HTTP`, `skip` counts the rows as failures and goes on, `dead_letter` also writes the request to `dead_letter_path`. |
| `dead_letter_path` | required with `dead_letter` | Appends one JSON line per failed request: `{"url","status","rows","body"}` (the body is `"<gzip>"` when compressed). |
| `verify_tls`, `ca_file`, `proxy`, `http2` | true, none, none, true | Transport settings. |
| (protocols) | http, https | Fixed. libcurl is limited to HTTP and HTTPS, also after a redirect, so a `url` like `file://` or `gopher://` is refused (`src/http_client.cpp`). |

`Content-Type` is set from the body format (`application/json`, `application/x-ndjson`, `text/csv`, `application/x-www-form-urlencoded`) unless a header sets it.
A retry waits a random 50-100% of the backoff (jitter), and at least as long as the server's `Retry-After` (`src/http_client.cpp:202`).

## Templates (`src/encode/template.h`)

| Placeholder | Value |
|---|---|
| `{{field}}` | The row's value of a schema field. In the URL it is URL-encoded, in a header plain text, in a body a JSON literal. |
| `{{field\|json}}`, `{{field\|url}}`, `{{field\|raw}}` | Force one encoding. |
| `{{rows}}` | The request's rows as a JSON array. |
| `{{row_count}}` | Rows in the request. |
| `{{batch_index}}` | Index of the batch the rows came from. |
| `{{request_index}}` | Running request counter of this reporter, from 0. |
| `{{now}}` | Current UTC time, ISO 8601. |

An unknown placeholder is a config error.
In `batch` mode the body template may not use row fields; use `{{rows}}` or `per_row` mode.

## Requests per URL

When the URL or a header uses a row field, rows are grouped by their rendered URL and headers, keeping first-seen order, so each request goes to exactly one URL.
Example: `"url": "https://api.example.com/v1/{{tenant}}/events"` sends one request per tenant per batch.
When nothing depends on the row, rows from consecutive batches are coalesced into full requests (`max_rows`/`max_bytes`), and the last partial request is sent at `flush`.

## Stats

`requests` counts finished requests (after retries).
`rows_written` counts rows of successful requests, `failures` rows of failed ones, and `bytes_written` the body bytes sent (after compression).

The host API also offers a single blocking request to any reporter: `host->http_request` (see [custom-reporters.md](custom-reporters.md)).
How the reporter stays fast is on [../performance/output-encoding.md](../performance/output-encoding.md).
