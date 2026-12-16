#!/bin/sh
# End-to-end test of niyah-searchd on a fixture. Usage: test.sh BINARY UI.html
set -eu
bin=$1 web=$2 port=18081
d=$(mktemp -d)
pid=
trap 'test -z "$pid" || kill "$pid" 2>/dev/null || true; rm -rf "$d"' EXIT
cat > "$d/c.jsonl" <<'EOF'
{"final_url":"https://a.example/","status":200,"title":"الإجازة السنوية","text":"يستحق العامل إِجَازَةً سنوية مدفوعة الأجر ٢١ يوماً"}
{"final_url":"https://b.example/","status":200,"title":"Water bill","description":"<!DOCTYPE html> <b>pay</b>","text":"How to pay a water bill online, 2 < 3"}
{"final_url":"https://c.example/","status":404,"title":"gone","text":"water"}
{"final_url":"javascript:alert(1)","status":200,"title":"bad","text":"water"}
not json
EOF
"$bin" index "$d/c.jsonl" "$d/s.db" | grep -qx 'lines=5 bad=1 indexed=2'
"$bin" serve "$d/s.db" "$web" "$port" 2>/dev/null &
pid=$!
sleep 1
url=http://127.0.0.1:$port
get() { curl -sS -G "$url/v1/search" --data-urlencode "q=$1" ${2:+-d "$2"}; }
fail() { echo "FAIL: $1" >&2; exit 1; }
curl -sS "$url/health" | grep -q '"ok":true' || fail health
curl -sS "$url/" | grep -q 'role="search"' || fail ui
# hamza, taa marbuta, diacritics and Arabic digits are folded
get 'اجازه' | grep -q 'a.example' || fail arabic-fold
get '21' | grep -q 'a.example' || fail arabic-digits
get 'WATER' | grep -q 'b.example' || fail case
if get 'water' | grep -Eq 'c.example|javascript'; then fail filtered-pages; fi
get 'water zebra' | grep -q '"partial":true' || fail partial-flag
get 'water' | grep -q '"partial":false' || fail full-match-flag
get 'water zebra' mode=any | grep -q 'b.example' || fail mode-any
get '" OR NEAR( * -' | grep -q '"results":\[' || fail operator-injection
get 'x' mode=bad | grep -q '"error"' || fail bad-mode
curl -s -o /dev/null -w '%{http_code}' "$url/v1/search?q=%zz" | grep -qx 400 || fail bad-escape
curl -s -o /dev/null -w '%{http_code}' -X POST "$url/" | grep -qx 405 || fail method
curl -s -o /dev/null -w '%{http_code}' "$url/../etc/passwd" --path-as-is | grep -qx 404 || fail traversal
# the Arabic article does not block a match, in either direction
get 'اجازة' | grep -q 'a.example' || fail no-article
get 'والإجازة' | grep -q 'a.example' || fail added-article
if get 'water' | grep -qi 'doctype'; then fail markup-in-snippet; fi
get 'water' | grep -q '2 < 3' || fail less-than-kept
curl -sS "$url/logo.svg" | grep -q '<svg' || fail logo
curl -s -o /dev/null -w '%{http_code}' "$url/v1/translate?q=hi&to=ar" | grep -qx 503 || fail translate-off
# a collapsed crawl must not replace the live index
printf '%s\n' 'not json' > "$d/empty.jsonl"
if "$bin" index "$d/empty.jsonl" "$d/s.db" >/dev/null 2>&1; then fail empty-index-accepted; fi
get 'water' | grep -q 'b.example' || fail live-index-lost
sqlite3 "$d/s.db" 'PRAGMA user_version=1'
curl -s -o /dev/null -w '%{http_code}' "$url/health" | grep -qx 503 || fail old-index-reported
"$bin" index "$d/c.jsonl" "$d/s.db" >/dev/null
for p in privacy bot i18n.js; do
    curl -s -o /dev/null -w '%{http_code}' "$url/$p" | grep -qx 200 || fail "page-$p"
done
codes=$(i=0; while [ $i -lt 150 ]; do curl -s -o /dev/null -w '%{http_code}\n' "$url/health" & i=$((i + 1)); done; wait)
echo "$codes" | grep -qx 429 || fail rate-limit
echo "NIYAH_SEARCHD_TEST=PASS"
