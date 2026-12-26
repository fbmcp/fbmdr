# Null Reporter (`null`)

Built-in sink reporter compiled by default (`FBMDR_REPORTER_NULL=ON`). Implementation: [src/reporters/null/null_reporter.cpp](../../src/reporters/null/null_reporter.cpp).

## Behavior

- Accepts no required options.
- Counts incoming rows across all batches and discards them without performing any I/O or encoding.
- On `close()`, sets `stats.rows_written` to the total row count.
- Used for dry-run schema validation against input data and for benchmarking the JSON parsing and mapping pipeline without output overhead.
