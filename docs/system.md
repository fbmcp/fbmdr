# The fbmcp system and where fbmdr fits

fbmcp finds events in log files that sit inside archives on many machines, and shows them to people.
It is seven repositories, all siblings in one folder.

## The seven repositories

| Repository | What it does | Built with |
|---|---|---|
| fbme | Fast bare metal extractor. Pulls the files you ask for out of ZIP, CAB and nested ZIP/CAB archives. It reports byte locations, hands bytes to a callback, or writes files to a folder. | C++20 library with a C API |
| fbmp | Fast bare metal parser. Reads log files (lines, pattern, jsonl, syslog, logfmt, csv) into one record shape: a timestamp plus key/value attributes. Filters records with combinable predicates. | C++20 library with a C API |
| **fbmdr** | Fast bare metal data reporter (this repository). Reads JSON or NDJSON, maps it to typed columns, and writes the rows to CSV, JSON, XLSX, SQLite, DuckDB, any HTTP API, or custom reporters. | C++17 library with a C11 API |
| fbmcp-w | The agent. A .NET 10 program that runs workflows: fbme extracts, fbmp parses and filters, fbmdr reports. It keeps a signed audit trail and, in `serve` mode, takes work from fbmcp-c. | C# (.NET 10), P/Invoke into the three libraries |
| fbmcp-c | The server. Hands out work, stores workflow configs, run events, matched rows and summaries, and a copy of every agent's audit trail. Serves the portal's API. | ASP.NET Core (.NET 10), PostgreSQL, Keycloak |
| daph | The portal. Charts of the matched rows, the runs, and the settings. | Angular single-page app |
| fbmcp-ai | AI access. Its MCP server, fbmcp-query, answers questions such as "errors per terminal last week" from fbmcp-c's data. Read-only, keeps no data. | ASP.NET Core (.NET 10), C# MCP SDK |

## How they talk

```
  fbme ──┐   C APIs, same process (P/Invoke)
  fbmp ──┼──────────────── fbmcp-w (agent, one per machine)
  fbmdr ─┘                    │
                              │ HTTPS, agent token
                              │   agent API: config sync, work, leases, run events, audit
                              │   ingest API: /ingest/segments, /ingest/rows, /ingest/summaries
                              ▼
                           fbmcp-c ──── PostgreSQL
                              ▲
                              │ HTTPS, user token: operator API /api/v1/..., Server-Sent Events
                    ┌─────────┴─────────┐
            daph (browser)      fbmcp-query (fbmcp-ai, read-only) ◄── MCP ── AI assistants
```

- fbmcp-query, the MCP server in fbmcp-ai, only reads fbmcp-c's operator API. It keeps no data, never talks to agents, and calls fbmcp-c as the signed-in user: Keycloak exchanges the user's token for one meant for fbmcp-c, so fbmcp-c still decides what each user may read. See [fbmcp-query](../../fbmcp-ai/mcp/fbmcp-query). It does not use fbmdr.
- The three libraries never talk to each other and never use the network among themselves.
  fbmcp-w loads `libfbme`, `libfbmp` and `libfbmdr` into its own process and glues them together.
- fbmcp-w is the only program in the system that calls fbmdr.
  It uses the C# binding that lives in this repository, `bindings/csharp/Fbmdr`, as a project reference (`fbmcp-w/src/Fbmcp.Native/Fbmcp.Native.csproj:14`).
  So the C# mirror of fbmdr's ABI exists only once, here.
- fbmcp-w builds fbmdr with `scripts/build-native.sh`, using `-DFBMDR_NATIVE=OFF` (portable code) and without tests, bench or tools.
  At start it reads `fbmdr_version()` and refuses a library version it was not built for (`fbmcp-w/src/Fbmcp.Native/NativeLibraries.cs:80`).

## Where fbmdr sits in a run

fbmp returns records in memory.
fbmdr reads JSON text.
So fbmcp-w turns every fbmp record into one NDJSON line (`fbmcp-w/src/Fbmcp.Pipeline/NdjsonRecordWriter.cs`) and streams those lines into fbmdr:

```
fbme (extract) ─▶ fbmp (parse, filter) ─▶ fbmcp-w bridge (record ─▶ NDJSON line) ─▶ fbmdr (map, report)
```

A line from the bridge looks like this:

```json
{"ts":1732874400000000000,"has_time":true,"date":"2024-11-29","time":"10:00:00","line":42,"offset":1234,
 "raw":"...","run":{"id":"01J...","workflow":"driver-logs","revision":7,...},
 "source":{"terminal":"T1","archive":"setup.zip","path":"logs/app.log"},"attrs":{"level":"ERROR","msg":"timeout"}}
```

fbmcp-w writes fbmdr's `input` section itself (`fbmcp-w/src/Fbmcp.Config/Native/NativeMapping.cs:225`, `ReportColumns.cs`).
It sets `input.format` to `ndjson` and adds fixed columns (`run_id` from `$.run.id`, `file` from `$.source.path`, `line`, `raw`, `event_ts` from `$.ts`, ...) plus one string column per attribute listed in the workflow's `report.attributes` (path `$.attrs['<name>']`).
The workflow's `report.runtime` and `report.reporters` pass through to fbmdr unchanged, except that relative paths are made absolute.

fbmcp-w uses fbmdr in two ways:

| Use | fbmdr call | Typical reporters |
|---|---|---|
| Detail rows of a run, while the run streams | `FbmdrContext.ReportStream` → `fbmdr_stream_open` / `fbmdr_stream_feed` / `fbmdr_stream_close` (`fbmcp-w/src/Fbmcp.Pipeline/ReportSink.cs:57`) | `sqlite`, `csv`, `xlsx`, any `http` API |
| Summary rows at the end of a run (matches per group) | `FbmdrContext.ReportBuffer` → `fbmdr_report_buffer` (`fbmcp-w/src/Fbmcp.Pipeline/Summary.cs:336`) | `http` to fbmcp-c's `/ingest/summaries`, or `sqlite` |

Rows for fbmcp-c are a special case.
When a workflow names an `http` reporter whose URL ends in `/ingest/rows`, fbmcp-w removes it from fbmdr's config and sends the rows itself as compressed segments to `/ingest/segments` (`fbmcp-w/src/Fbmcp.Pipeline/Segments/SegmentRoute.cs`).
Setting `FBMCP_SEGMENTS=0` keeps that reporter in fbmdr.
Either way fbmcp-c's `/ingest/rows` and `/ingest/summaries` accept the body `{"request": n, "rows": [...]}` (`fbmcp-c/src/Fbmcp.Api.Core/Ingest/IngestService.cs:240`), which fbmdr's `http` reporter produces with a body template (see [features/http-reporter.md](features/http-reporter.md)).

## What fbmdr does not know

fbmdr knows nothing about archives, log formats, workflows, runs or fbmcp-c.
It is a general library: JSON in, typed rows out.
Everything fbmcp-specific (the record shape, the column names, the ingest body) is configuration that fbmcp-w writes.

See [architecture.md](architecture.md) for fbmdr's inside and [data-flow.md](data-flow.md) for one input followed end to end.
