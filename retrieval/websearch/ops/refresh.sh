#!/bin/sh
# Crawl, then swap in the new index. niyah-searchd keeps the old database when
# the new one is missing or lost more than half of its pages.
set -eu
lib=$HOME/.local/lib/niyah
data=$HOME/niyah-data
mkdir -p "$data"
"$lib/niyah-crawl" --seeds "$lib/seeds_sa.txt" --out "$data/crawl.next.jsonl" \
    --limit "${NIYAH_LIMIT:-12000}" --max-per-host 400 --concurrency 32
"$lib/niyah-searchd" index "$data/crawl.next.jsonl" "$data/search.db"
mv "$data/crawl.next.jsonl" "$data/crawl.jsonl"
