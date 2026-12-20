#!/usr/bin/env bash
set -euo pipefail

API="http://127.0.0.1:${NATIVE_EMBED_PORT:-8091}/v1/embeddings"
MODEL="${NATIVE_EMBED_MODEL:-embedding-gemma}"
INDEX="${NATIVE_SEMANTIC_INDEX:-/home/user/niyah-data/native-gemma-index/repos_embeddings.jsonl}"

usage() {
    echo "Usage: $0 \"search query\" [top_k]"
    exit 2
}

[[ $# -ge 1 && $# -le 2 ]] || usage
QUERY="$1"
TOP="${2:-10}"

[[ -n "$QUERY" ]] || usage
[[ "$TOP" =~ ^[0-9]+$ ]] || usage
(( TOP >= 1 && TOP <= 100 )) || usage

for cmd in awk curl jq sort head mktemp; do
    command -v "$cmd" >/dev/null || {
        echo "ERROR: Missing dependency: $cmd" >&2
        exit 1
    }
done

[[ -s "$INDEX" ]] || {
    echo "ERROR: Index missing: $INDEX" >&2
    exit 1
}

TMP="$(mktemp)"
trap 'rm -f "$TMP"' EXIT

PAYLOAD="$(
    jq -nc \
        --arg model "$MODEL" \
        --arg input "$QUERY" \
        '{model:$model,input:$input}'
)"

curl_rc=0
RESP="$(curl --noproxy '*' --fail --silent --show-error \
    --connect-timeout 3 \
    --max-time 60 \
    -H "Content-Type: application/json" \
    -d "$PAYLOAD" \
    "$API")" || curl_rc=$?
if (( curl_rc == 7 )); then
    echo "ERROR: Embedding endpoint unreachable: $API (check llama-server)" >&2
    exit 1
elif (( curl_rc == 28 )); then
    echo "ERROR: Embedding endpoint timed out: $API" >&2
    exit 1
elif (( curl_rc != 0 )); then
    echo "ERROR: Embedding request failed: $API (curl exit $curl_rc)" >&2
    exit 1
fi

printf '%s\n' "$RESP" | jq -e '
    .data[0].embedding
    | select(type == "array" and length > 0)
    | select(all(.[]; type == "number"))
' > "$TMP" || {
    echo "ERROR: Invalid embedding response from $API" >&2
    exit 1
}

echo "NATIVE_SEMANTIC_SEARCH"
echo "QUERY: $QUERY"
echo "MODEL: $MODEL"
echo "TOP_K: $TOP"
echo

jq -r --slurpfile query "$TMP" '
    ($query[0]) as $q
    | select(.dim == ($q | length))
    | select((.embedding | length) == ($q | length))
    | select(.path | type == "string")
    | .embedding as $v
    | reduce range(0; $q | length) as $i (
        {dot:0, qnorm:0, vnorm:0};
        .dot += ($q[$i] * $v[$i])
        | .qnorm += ($q[$i] * $q[$i])
        | .vnorm += ($v[$i] * $v[$i])
    ) as $s
    | select($s.qnorm > 0 and $s.vnorm > 0)
    | [
        ($s.dot / (($s.qnorm * $s.vnorm) | sqrt)),
        .path
      ]
    | @tsv
' "$INDEX" |
LC_ALL=C sort -t $'\t' -k1,1gr |
head -n "$TOP" |
awk -F '\t' '{
    printf "%2d. score=%.6f  %s\n", NR, $1, $2
}'
