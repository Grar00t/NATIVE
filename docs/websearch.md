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
    build/websearch/niyah-searchd serve search.db retrieval/websearch/web 8081

Then open http://127.0.0.1:8081/ . `index` builds beside the live database and renames over it; it refuses an empty
result or one with under half the pages (`--force` overrides).

## Keep it running

    sh retrieval/websearch/ops/install.sh

installs a user service that restarts the server if it dies. The daily crawl timer is
installed but off until `systemctl --user enable --now niyah-refresh.timer`.

## Translation

Optional. Run llama-server on 127.0.0.1 with a chat model and set `NIYAH_LLM_PORT`:

    llama-server -m MODEL.gguf --host 127.0.0.1 --port 8090

## API

    GET /health
    GET /v1/search?q=WORDS&mode=all|any&limit=1..20&offset=0..1000&x=1
    GET /v1/translate?to=ar|en|fr|es|tr|ur|zh&q=TEXT

Arabic marks and tatweel are ignored; alef forms, yaa/alef maqsura and taa marbuta/haa
match each other; Arabic-Indic digits match ASCII digits.

`x=1` also searches the Arabic and English translations of the words (needs the model);
pages matching the words as typed come first. When no page has every word, pages with some
are returned and marked `partial`. The server allows 60 requests at once, then 20 a second,
and two model requests at a time.

    sh retrieval/websearch/eval.sh QUERIES.txt    # how many queries come back empty

See crawl-policy.md.

## Limits

- Listens on 127.0.0.1 only. It is not hardened for direct exposure to the internet: no
  TLS, and the request limit is shared by all visitors.
- Only the Arabic article (with a joined و ب ك ف ل) is stripped; there is no stemming.
- Translation is machine output from a local model; it can be wrong.
- Ranking is BM25 with a title weight. No link ranking or spam filtering.
- SQLite is a system library dependency; recording it in DECISIONS/ is open.
- Its network and host matches are listed with reasons in tests/telemetry-allowlist.tsv.
