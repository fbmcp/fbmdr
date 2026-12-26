# fbmdr Documentation Index

This index maps every document in the `fbmdr` repository.

## Top-Level Documents

- [README.md](./README.md) — Starter overview of `fbmdr`, prerequisites, build and test commands, and quick CLI usage.
- [AGENTS.md](./AGENTS.md) — Mandatory repository rules, documentation standards, layout, and build/test commands for coding agents.
- [index.md](./index.md) — Complete map of all documentation files in the repository.

## Architecture

- [docs/architecture.md](./docs/architecture.md) — Internal engine architecture covering SIMD JSON scanning, single-pass schema mapping, columnar batches, bounded-memory pipeline execution, reporter ABI, SDKs, licensing, and binary hardening.
- [docs/system-architecture.md](./docs/system-architecture.md) — Role of `fbmdr` within `fbmcp-suite`, including `fbmcp-w` C# binding integration, `fbmdr-mcp`, `fbmcp-l` licensing, Docker packaging in `fbmcp-w` and `fbmcp-c`, and end-to-end data flow.

## Feature References

- [docs/features/configuration-and-schema.md](./docs/features/configuration-and-schema.md) — JSON configuration structure, environment variable substitution, JSONPath subset, input formats, field types, defaults, and row error policies.
- [docs/features/c-api-and-streaming.md](./docs/features/c-api-and-streaming.md) — Public C11 API (`fbmdr.h`) for context lifecycle, memory-mapped file reporting, buffer reporting, streaming ingestion, cancellation, logging, and statistics.
- [docs/features/csv-reporter.md](./docs/features/csv-reporter.md) — Built-in RFC 4180 CSV reporter options, parallel encoding, and mandatory formula-injection neutralization.
- [docs/features/json-reporter.md](./docs/features/json-reporter.md) — Built-in JSON reporter supporting NDJSON/JSONL and JSON array layouts with parallel row encoding.
- [docs/features/sqlite-reporter.md](./docs/features/sqlite-reporter.md) — Built-in vendored SQLite3 reporter with WAL PRAGMA defaults, multi-row prepared statements, and zero-copy string binding.
- [docs/features/xlsx-reporter.md](./docs/features/xlsx-reporter.md) — Built-in streaming Excel (`.xlsx`) reporter with vendored miniz parallel deflate compression and automatic multi-sheet splitting.
- [docs/features/http-reporter.md](./docs/features/http-reporter.md) — Built-in `libcurl` multi-interface HTTP reporter with request templates, authentication, batching, gzip compression, rate limiting, retries, and dead-letter handling.
- [docs/features/duckdb-reporter.md](./docs/features/duckdb-reporter.md) — Optional DuckDB reporter (`FBMDR_DUCKDB=ON`) using chunked C appender writes and direct fixed-width column copies.
- [docs/features/null-reporter.md](./docs/features/null-reporter.md) — Built-in `null` sink reporter for schema dry-runs and parse-path benchmarking.
- [docs/features/plugins-and-sdks.md](./docs/features/plugins-and-sdks.md) — Stable C11 reporter ABI v1, `fbmdr_host_api`, dynamic plugin discovery, header-only C++17 SDK, and .NET 8 C# bindings for host apps and NativeAOT plugins.
- [docs/features/licensing-and-integrity.md](./docs/features/licensing-and-integrity.md) — Offline Ed25519 FBM1 license resolution and verification, runtime attestation (`fbmdr_attest`), and release manifest signing/verification scripts.
- [docs/features/cli-and-tooling.md](./docs/features/cli-and-tooling.md) — Command-line tools (`fbmdr-cli`, `gen-data`), benchmark runner (`fbmdr-bench`), and libFuzzer targets.
