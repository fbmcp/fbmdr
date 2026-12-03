# SIMD scanning and one-pass mapping

fbmdr never builds a DOM of the data.
It finds records with bit masks, then walks each record once and touches only the keys that lead to a column.

## Byte search kernels (`src/core/simd.h`)

`find_any<LT>(p, end, a..f)` returns the first byte equal to one of six needles (and, if `LT`, any byte below 0x20).
It compares 16 bytes per step with NEON or SSE2, or 32 with AVX2, and falls back to a scalar loop for the tail (`src/core/simd.h:68`).
On NEON the 16 compare results are narrowed to one 64-bit word of nibbles, so the first hit is a count of trailing zeros.
Named kernels build on it:

| Kernel | Used for |
|---|---|
| `find_quote_or_escape` | Scanning string bodies in the mapper and `skip_value`. |
| `find_quote_or_bracket` | Skipping objects and arrays nobody asked for. |
| `find_json_escape`, `find_csv_special`, `find_xml_special` | Output escaping: clean runs are copied in one `memcpy`. |
| `find_newline` | NDJSON line ends (`memchr`, which libc already vectorizes). |

Which kernel set is built depends on the compiler flags; `FBMDR_NATIVE=ON` (default) adds `-mcpu=native`/`-march=native`.
`fbmdr_features()` starts with `neon`, `avx2`, `sse2` or `scalar`.

## Stage 1: classify 64 bytes at once (`src/json/stage1.h`)

To split a records array, fbmdr uses the simdjson approach:

1. `classify()` loads 64 bytes and builds three 64-bit masks: quotes, backslashes, and structural bytes `{ } [ ] ,`.
   `[` and `]` are found with the same compare as `{` and `}` by OR-ing 0x20 into each byte.
2. `find_escaped()` works out which quotes are escaped by an odd run of backslashes, carrying state across blocks.
3. `prefix_xor()` turns the real quotes into an "inside a string" mask with one carry-less multiply (`vmull_p64` on ARM with crypto extensions, `pclmulqdq` on x86; shifts otherwise).
4. Structural bits inside strings are removed.

`ElementScanner::scan()` (`src/json/splitter.h:73`) then visits only the remaining structural bytes, one `ctz` each, tracking depth.
A comma at depth 0 ends a record; the closing `]` ends the array.
The last partial block is padded with spaces, and the scanner can stop at any byte and resume, which the stream API needs.
Records are only checked for balanced brackets and strings here; the mapper validates each one fully.

## One-pass mapping with a key trie (`src/json/mapper.cpp`)

When the config loads, every field path becomes a path in one trie of keys and array indexes (`src/json/mapper.cpp:110`).
`parse_value()` (`src/json/mapper.cpp:286`) walks a record once:

- An object key that is a trie child is descended into.
- Any other value is skipped with `skip_value()`, which jumps from quote to bracket with SIMD and never looks at the contents.
- An object or array that has no trie children below it is skipped the same way; if a field ends there, it gets the raw text as a view.
- A node can end several fields, so two columns from one path cost one read.

Values are converted where they are found, straight into the batch's column arrays.

## Number and time parsing (`src/core/numbers.*`)

- Integers are parsed with a strict hand-written loop that also accepts integral forms like `1e3` and `12.0`.
- Doubles use the exact Clinger fast path (mantissa up to 2^53, exponent within ±22: one multiply or divide), which covers nearly all real data; anything else falls back to `strtod_l` with the C locale.
- ISO 8601 is parsed by hand and converted with Howard Hinnant's `days_from_civil`, without tables or `timegm`.
- Output uses `std::to_chars`, which gives the shortest text that reads back to the same double.

Nothing here depends on the process locale, and nothing allocates.

## Correctness guard

`tests/test_core.cpp` runs the SIMD kernels and the stage 1 scanner against scalar references on random input, and `tests/test_json.cpp` feeds the splitter in random pieces.
So a faster kernel cannot change results unnoticed.
