#!/bin/sh
# One large crawl over a seed list, then index it. Stops the crawl early when the
# output reaches MAX_MB or the disk has less than MIN_FREE_MB left.
# Usage: crawl-big.sh SEEDS [LIMIT]
set -eu
lib=$HOME/.local/lib/niyah
data=${NIYAH_BIG_DIR:-$HOME/niyah-data}
mkdir -p "$data"
out=$data/crawl.big.jsonl
max_mb=${MAX_MB:-2000}
min_free_mb=${MIN_FREE_MB:-4200}
"$lib/niyah-crawl" --seeds "$1" --out "$out" --limit "${2:-1000000}" \
    --concurrency "${CONCURRENCY:-160}" --max-per-host 60 --max-depth 2 \
    --max-text 6000 --keep-min-arabic 0.15 --report-sec 30 --dns-concurrency "${DNS:-96}" &
pid=$!
trap 'kill -INT $pid 2>/dev/null || true' INT TERM
while kill -0 $pid 2>/dev/null; do
    mb=$(du -m "$out" 2>/dev/null | cut -f1)
    free=$(df -Pm "$data" | awk 'NR==2 {print $4}')
    if [ "${mb:-0}" -ge "$max_mb" ] || [ "$free" -lt "$min_free_mb" ]; then
        echo "stopping crawl: output ${mb}MB, free ${free}MB"
        kill -INT $pid
        break
    fi
    sleep 20
done
wait $pid || echo "crawler exit $?"
"$lib/niyah-searchd" index "$out" "$data/search.db"
if [ "$data" != "$HOME/niyah-data" ]; then      # serve the index from where it was built
    ln -sfn "$data/search.db" "$HOME/niyah-data/search.db"
fi
echo done
