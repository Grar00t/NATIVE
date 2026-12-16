#!/bin/sh
# Coverage of a running server over a query file. Usage: eval.sh QUERIES [URL] [extra]
# Prints how many queries get no result, or fewer than three.
set -eu
q=$1 url=${2:-http://127.0.0.1:8081} extra=${3:-}
total=0 zero=0 thin=0
d=$(mktemp)
trap 'rm -f "$d"' EXIT
while IFS= read -r line; do
    [ -n "$line" ] || continue
    curl -sS -m 30 -G "$url/v1/search" --data-urlencode "q=$line" -d limit=10 $extra > "$d"
    n=$(grep -o '"url":' "$d" | wc -l)
    total=$((total + 1))
    if [ "$n" -eq 0 ]; then zero=$((zero + 1)); echo "none: $line"; fi
    if [ "$n" -lt 3 ]; then thin=$((thin + 1)); fi
done < "$q"
echo "queries=$total zero=$zero under3=$thin"
