# fbmdr in `fbmcp-suite` System Architecture

`fbmdr` (v4.1.0) is the Layer 1 native reporting engine of `fbmcp-suite`. It sits at the output stage of the ingestion pipeline, converting parsed record streams into files, databases, or batched HTTP API payloads.

## Suite Position

```text
Layer 1 — Native C++ Engines
  fbme (extract) -> fbmp (parse) / fbma (HTTP read) / fbmq (DB read) -> fbmdr (report)
                                                                          |
Layer 2 — Agent, Plugs & Licensing (.NET 10)                              |
  fbmcp-w (Fbmcp.Pipeline references ../fbmdr/bindings/csharp/Fbmdr) <----+
  fbmcp-l (issues/verifies fbmdr.lic and binary integrity manifests)      |
                                                                          |
Layer 3 — Control Plane                                                   |
  fbmcp-c (receives HTTP ingest segments from fbmcp-w; embeds fbmcp-w     |
           binary + libfbmdr.so for workflow sandbox execution)           |
                                                                          |
Layer 4 — Local Engine MCP Server                                         |
  fbmcp-ai/mcp/fbmdr-mcp (wraps libfbmdr for MCP clients) <---------------+
```

## Integration Points

### 1. `fbmcp-w` Ingestion and Workflow Agent

- `fbmcp-w`'s `Fbmcp.Pipeline` project directly references `../fbmdr/bindings/csharp/Fbmdr/Fbmdr.csproj` and ships the compiled `libfbmdr` shared library under `runtimes/<rid>/native/`.
- In `fbmcp-w`, `Fbmcp.Pipeline/NdjsonRecordWriter.cs` serializes parsed `fbmp` records as NDJSON lines and streams them in order into `fbmdr`.
- `Fbmcp.Pipeline/FbmdrContexts.cs` creates `FbmdrContext` instances with the workflow's `fbmdr` JSON configuration and applies the instance's license path (`license.fbmdrPath` or `license.dir/fbmdr.lic`, falling back to `fbmdr`'s default lookup).
- `Fbmcp.Pipeline/Categories.cs` writes category rows to per-category `fbmdr` reporters using `FbmdrContexts.Create(...)`.
- When `fbmcp-w` pushes ingest segments to `fbmcp-c` (`FBMCP_API_URL`, authenticated with `FBMCP_API_TOKEN`), `fbmdr`'s `http` reporter (or other configured reporters such as `csv`, `json`, `sqlite`, `xlsx`) handles batching, compression, retries, and delivery.

### 2. `fbmdr-mcp` (Local Engine MCP Server)

- Located in `fbmcp-ai/mcp/fbmdr-mcp`, `fbmdr-mcp` compiles `fbmdr` from source (using `CMakeLists.txt` with `curl`, `csv`, `http`, `json`, `null`, `sqlite`, and `xlsx` reporters enabled) into `native/<rid>/libfbmdr.*` and exposes `fbmdr` reporting capabilities over MCP.

### 3. `fbmcp-l` Licensing and Integrity

- `fbmcp-l` (`Fbmcp.LicenseTool`) issues offline Ed25519 FBM1 license files (`fbmdr.lic`) targeting product `fbmdr`.
- `fbmdr` verifies `fbmdr.lic` offline against the production public keys compiled into `src/license/pubkeys.generated.h`.
- `fbmdr_attest()` allows suite hosts (such as `fbmcp-w`) to verify the loaded `libfbmdr` library's cryptographic attestation with a 32-byte nonce.
- Release packages can be signed and verified with `scripts/sign-manifest.mjs` and `scripts/verify-manifest.mjs` (`FBMINT1` format).

### 4. Docker Packaging (`fbmcp-docker`)

- **`fbmcp-w` image (`fbmcp-docker/fbmcp-w/Dockerfile`)**: Builds `fbme`, `fbmp`, `fbma`, `fbmq`, and `fbmdr` in a multi-arch Linux build stage and packages `libfbmdr.so` alongside the NativeAOT `fbmcp` executable. In `docker-compose.yml`, `fbmcp-w` shares the `fbmcp-c` network namespace (`network_mode: "service:fbmcp-c"`) and mounts licenses (including `fbmdr.lic`) at `/licenses`.
- **`fbmcp-c` image (`fbmcp-docker/fbmcp-c/Dockerfile`)**: Embeds the `fbmcp-w` binary and its native libraries (including `libfbmdr.so` and `libcurl4t64` which `fbmdr`'s HTTP reporter links against) at `/app/fbmcp-w/` so `fbmcp-c` can run the workflow sandbox.
- **`fbmcp-docker/scripts/_common.sh`**: Tracks `fbmdr` as a core module and licensed product (`fbmdr.lic`); changes to `fbmdr` rebuild both `fbmcp-w` and `fbmcp-c` images.

## End-to-End Suite Flow

1. `fbmcp-w` extracts archives (`fbme`), parses structured logs/files (`fbmp`), or reads external HTTP APIs (`fbma`), databases (`fbmq`), or external connectors (`fbmcp-plugs`).
2. `fbmcp-w` streams normalized records as NDJSON into `FbmdrContext` via `bindings/csharp/Fbmdr`.
3. `libfbmdr` validates its `fbmdr.lic` license, parses and maps records into typed columnar batches in parallel, and dispatches them to configured reporters (`http`, `csv`, `json`, `sqlite`, `xlsx`, `duckdb`, or plugins).
4. In the standard `fbmcp-docker` deployment, `fbmcp-w` posts ingest segments over loopback (`http://127.0.0.1:5080`) to `fbmcp-c`, which persists data in PostgreSQL 17 and serves `daph`, `fbmcp-query`, `fbmcp-admin`, and `fbmcp-assist`.
