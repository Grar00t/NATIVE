# retrieval

[العربية](README.ar.md) | English

Local text search for NATIVE. It builds a `.dalw` index from your documents, answers ranked queries with Arabic stemming, and returns a **receipt** for every hit: which shard, which document, and where in the original source the text came from. Nothing leaves your machine.

## Layout

| Directory | What it is |
|---|---|
| `lowlevel/` | The DALW index library (`dalw.c`, SHA-256, posting-list intersection, SimHash) and the `dalw-cli` tool. |
| `native/` | A small C library: crawler frontier, document, search, graph, storage, telemetry. |
| `search/` | CMake project: crawler with robots.txt (RFC 9309), URL parsing, fetch-address guard (`net_guard.hpp`), HTML extraction, index. |
| `tools/`, `ui/` | Helpers and the desktop client. |
| `index-docs.sh` | Wrapper that indexes a folder of documents. |

> `native/` and `search/` each ship a `niyah_crawler.h` with the same function names but different ABIs. `search/` is the fuller one (robots.txt, fixed memory bound). Each header has its own include guard and the compiler stops with `#error` if both land in one translation unit. Include only one.

## Quick start

Build from the repository root (Linux or WSL, with the toolchain from the root README):

```sh
make retrieval
```

Make a one-document index. The input is TSV with seven tab-separated fields:

`url  title  warc_file  warc_offset  warc_len  sha256_of_source_range  text`

```sh
printf 'The capital of Saudi Arabia is Riyadh.\n' > src.txt
LEN=$(wc -c < src.txt)
SHA=$(sha256sum src.txt | cut -d' ' -f1)
printf 'https://example.test/a\tCapital\tsrc.txt\t0\t%s\t%s\tThe capital of Saudi Arabia is Riyadh.\n' "$LEN" "$SHA" > docs.tsv

retrieval/lowlevel/dalw-cli index demo.dalw docs.tsv
retrieval/lowlevel/dalw-cli search demo.dalw 5 capital riyadh
```

`search` prints one receipt per hit on stdout and a summary line (`# N hits, M shard(s), T ms`) on stderr.

## Commands

```
dalw-cli index OUT.dalw IN.tsv [--skip-invalid]
dalw-cli search|search-any A.dalw[,B.dalw] K words...
dalw-cli info SHARD
dalw-cli verify SHARD [EXPECTED_BODY_SHA256]
dalw-cli batch-match SHARD [--rows] < queries.txt
dalw-cli fingerprints SHARD
dalw-cli duplicates SHARD [0..3]
dalw-cli cite SHARD DOC SOURCE QUOTE
```

- `index` stops at the first bad row. With `--skip-invalid` it skips bad rows and reports how many.
- `search` needs every term. `search-any` needs at least one. `K` must be a positive integer. Pass several shards as a comma-separated list.
- `info` prints document, term and token counts, size, the `verified` flag and the body SHA-256.
- `verify` re-checks the SHA-256 trailer. Give an expected digest to pin the shard to a known build.
- `batch-match` reads one query per line from stdin and prints the matching document ids as a JSON array per line.
- `fingerprints` prints one SimHash per document. `duplicates` lists near-duplicate pairs within a Hamming distance (default 3, maximum 3).
- `cite` checks that your quote really occurs inside the document's source range and that the range still matches its recorded SHA-256, then prints the exact offset and length as JSON.

## Environment

| Variable | Effect |
|---|---|
| `DALW_EXACT` | Set to anything but `0` for exact terms. Unset or `0` uses Arabic stemming. |
| `DALW_VERIFY` | If set, `search` verifies the shard's SHA-256 before answering. |
| `DALW_ISECT` | Force the intersection path: `scalar`, `avx2` or `avx512`. |

## Receipts and integrity

Every shard ends with a 32-byte SHA-256 trailer. The digest covers the body only, so those last 32 bytes are left out of the hash. A receipt ties a hit to its shard, its document and the original source location. `cite` goes one step further and re-reads the source bytes.

## Tests

```sh
make -C retrieval/lowlevel test test-adapter test-json
make -C retrieval/native test
cmake -S retrieval/search -B build/search && cmake --build build/search
ctest --test-dir build/search --output-on-failure
```

`make check-components` at the root runs all of them.

## Known issues

- `dalw-cli info` always opens the shard without verification, so it prints `verified=0` even when `DALW_VERIFY=1` is set. `verify` reports it correctly.
- `cite` opens `SOURCE` relative to the current directory, so run it from the directory that holds the source file or pass an absolute path.

## Notes

This file was written from the source and the Makefiles. The quick-start commands have not been run on a clean checkout yet.
