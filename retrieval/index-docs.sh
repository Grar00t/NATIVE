#!/bin/sh
set -eu
replace=0
if [ "$#" -ge 1 ] && [ "$1" = "--replace" ]; then
    replace=1
    shift
fi
if [ "$#" -ne 1 ]; then
    printf '%s\n' 'usage: sh retrieval/index-docs.sh [--replace] OUTPUT.dalw' >&2
    exit 2
fi
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cli="$root/retrieval/lowlevel/dalw-cli"
if [ ! -x "$cli" ]; then
    printf '%s\n' 'Build dalw-cli with make retrieval first.' >&2
    exit 1
fi
out=$1
if [ "$replace" -eq 1 ] && [ -d "$out" ]; then
    printf '%s\n' '--replace output is a directory' >&2
    exit 2
fi
tmp=$(mktemp)
tmp_out=
cleanup() {
    rm -f "$tmp"
    if [ -n "$tmp_out" ]; then
        rm -f "$tmp_out"
    fi
}
trap cleanup EXIT
for path in README.md docs/architecture.md docs/verification.md engine/README.md \
    engine/docs/CLI.md engine/docs/PERSISTENCE_PROTOCOL.md engine/docs/REPETITION_GENERATION.md \
    lang/docs/architecture.md lang/docs/language.md lang/docs/tokenizer.md; do
    file="$root/$path"
    title=$(sed -n '1s/^# //p' "$file")
    bytes=$(wc -c <"$file")
    digest=$(sha256sum <"$file")
    printf '%s\t%s\t%s\t0\t%s\t%s\t' "$path" "$title" "$path" "$bytes" "${digest%% *}"
    tr '\t\r\n' '   ' <"$file"
    printf '\n'
done >"$tmp"
if [ "$replace" -eq 1 ]; then
    tmp_out="$out.new.$$"
    rm -f "$tmp_out"
    "$cli" index "$tmp_out" "$tmp"
    "$cli" verify "$tmp_out"
    mv "$tmp_out" "$out"
    tmp_out=
else
    "$cli" index "$out" "$tmp"
fi
