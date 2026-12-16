#!/bin/sh
# End-to-end test of niyah-searchd on a fixture. Usage: test.sh BINARY UI.html
set -eu
bin=$1 ui=$2 port=18081
d=$(mktemp -d)
pid=
trap 'test -z "$pid" || kill "$pid" 2>/dev/null || true; rm -rf "$d"' EXIT
cat > "$d/c.jsonl" <<'EOF'
{"final_url":"https://a.example/","status":200,"title":"الإجازة السنوية","text":"يستحق العامل إِجَازَةً سنوية مدفوعة الأجر ٢١ يوماً"}
{"final_url":"https://b.example/","status":200,"title":"Water bill","text":"How to pay a water bill online"}
{"final_url":"https://c.example/","status":404,"title":"gone","text":"water"}
{"final_url":"javascript:alert(1)","status":200,"title":"bad","text":"water"}
not json
EOF
"$bin" index "$d/c.jsonl" "$d/s.db" | grep -qx 'lines=5 bad=1 indexed=2'
"$bin" serve "$d/s.db" "$ui" "$port" 2>/dev/null &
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
if get 'water zebra' | grep -q 'b.example'; then fail mode-all; fi
get 'water zebra' mode=any | grep -q 'b.example' || fail mode-any
get '" OR NEAR( * -' | grep -q '"results":\[' || fail operator-injection
get 'x' mode=bad | grep -q '"error"' || fail bad-mode
curl -s -o /dev/null -w '%{http_code}' "$url/v1/search?q=%zz" | grep -qx 400 || fail bad-escape
curl -s -o /dev/null -w '%{http_code}' -X POST "$url/" | grep -qx 405 || fail method
curl -s -o /dev/null -w '%{http_code}' "$url/../etc/passwd" --path-as-is | grep -qx 404 || fail traversal
echo "NIYAH_SEARCHD_TEST=PASS"
