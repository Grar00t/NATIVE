# Web search (retrieval/websearch)

A crawler, an index and a search server for Arabic and English pages. Host tools only;
nothing here is built into the Hadeed image.

## Build and test

    make -C retrieval/websearch test

Needs libcurl and SQLite (with FTS5) development files. The test runs the crawler
self-test under AddressSanitizer and an end-to-end search test on a fixture.

## Run

    build/websearch/niyah-crawl --seeds retrieval/websearch/seeds_sa.txt --out crawl.jsonl --limit 4000
    build/websearch/niyah-searchd index crawl.jsonl search.db
    build/websearch/niyah-searchd serve search.db retrieval/websearch/ui.html 8081

Then open http://127.0.0.1:8081/ . `index` replaces the whole database.

## API

    GET /health
    GET /v1/search?q=WORDS&mode=all|any&limit=1..20&offset=0..1000

Arabic marks and tatweel are ignored; alef forms, yaa/alef maqsura and taa marbuta/haa
match each other; Arabic-Indic digits match ASCII digits.

## Limits

- Listens on 127.0.0.1 only. It is not hardened for direct exposure to the internet: no
  TLS, no rate limit.
- No Arabic stemming: a word with and without the article "ال" does not match.
- Ranking is BM25 with a title weight. No link ranking or spam filtering.
- SQLite is a system library dependency; recording it in DECISIONS/ is open.
- `make check-no-telemetry` reports the new network and host matches in this directory
  until the owner reviews them and adds lines to tests/telemetry-allowlist.tsv.
