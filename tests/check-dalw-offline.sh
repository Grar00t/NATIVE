#!/bin/sh
# Offline citation evidence for dalw-cli.
# usage: sh tests/check-dalw-offline.sh DALW_CLI NET_PROBE [EVIDENCE_DIR]
# The script re-runs itself in a new network namespace and traces every
# dalw-cli run and the positive control with strace. A run whose network
# coverage cannot be measured exits non-zero. STRACE and UNSHARE override the
# tool names. Without EVIDENCE_DIR the evidence is deleted on exit.
set -eu
abs() { case $1 in /*) printf '%s\n' "$1" ;; *) printf '%s/%s\n' "$(pwd)" "$1" ;; esac; }
if [ $# -ne 2 ] && [ $# -ne 3 ]; then
    echo 'usage: check-dalw-offline.sh DALW_CLI NET_PROBE [EVIDENCE_DIR]' >&2
    exit 2
fi
self=$(abs "$0")
root=$(CDPATH='' cd -- "$(dirname "$self")/.." && pwd)
cli=$(abs "$1") probe=$(abs "$2")

if [ -z "${DALW_OFFLINE_STAGE:-}" ]; then
    DALW_OFFLINE_OUTER_NS=$(readlink /proc/self/ns/net 2>/dev/null || echo unknown)
    export DALW_OFFLINE_OUTER_NS
    unshare_bin=$(command -v "${UNSHARE:-unshare}" || true)
    for flags in -n -rn; do
        if [ -n "$unshare_bin" ] && "$unshare_bin" $flags true >/dev/null 2>&1; then
            DALW_OFFLINE_STAGE="unshare $flags"
            export DALW_OFFLINE_STAGE
            set -- "$cli" "$probe" ${3:+"$(abs "$3")"}
            exec "$unshare_bin" $flags -- sh "$self" "$@"
        fi
    done
    DALW_OFFLINE_STAGE=none
fi

if [ $# -eq 3 ]; then
    ev=$(abs "$3")
    if [ -e "$ev" ] && [ -n "$(ls -A "$ev")" ]; then
        echo "evidence directory is not empty: $ev" >&2
        exit 2
    fi
    mkdir -p "$ev"
else
    ev=$(mktemp -d)
    trap 'rm -rf "$ev"' EXIT
fi
work=$ev/work home=$ev/home h=$ev/harness
mkdir -p "$work" "$home" "$h/runs" "$h/trace" "$h/snap" "$ev/workspace/tests/data"
: >"$h/artifacts.tsv"
: >"$h/trace-writes.tsv"

# Independent oracle. These values do not come from dalw-cli.
src=$root/tests/data/arabic-citation.txt
rel=tests/data/arabic-citation.txt
passage='رمز خزانة سدرة هو 4173.'
passage_sha=a7b544b2565492404f40a743944dbeda640ec6d31f6cef834ca4abb156b2a1db
passage_len=37 quote=4173 quote_at=32 quote_len=4 keyword='سدرة'
target_doc=2

net_re='socket|socketpair|connect|bind|listen|accept|accept4|sendto|sendmsg|sendmmsg|recvfrom|recvmsg|recvmmsg|getsockopt|setsockopt|getsockname|getpeername|shutdown|io_uring_setup'
write_re='^(open|openat|openat2)\(.*O_(WRONLY|RDWR|CREAT|TRUNC|APPEND)|^(creat|rename|renameat|renameat2|link|linkat|symlink|symlinkat|unlink|unlinkat|mkdir|mkdirat|rmdir|truncate|mknod|mknodat|chmod|fchmodat|chown|fchownat|utimensat)\('

show() { sed -e "s|$ev|\$EV|g" -e "s|$root|\$ROOT|g"; }
bytes() { dd if="$1" bs=1 skip="$2" count="$3" 2>/dev/null; }
hex() { od -An -tx1 | tr -d ' \n'; }
count() { awk -v pattern="$1" '$0 ~ pattern { n++ } END { print n + 0 }'; }
field() { sed -n "s/.*\"$1\":\\([0-9]*\\).*/\\1/p" "$2" | head -n 1; }
rc_of() { cat "$h/runs/$1.rc"; }
trace_of() { for f in "$h/trace/$1".*; do if [ -e "$f" ]; then cat "$f"; fi; done; }
processes() { n=0; for f in "$h/trace/$1".*; do if [ -e "$f" ]; then n=$((n + 1)); fi; done; echo "$n"; }
check() {
    case_=$1 what=$2
    shift 2
    if "$@"; then printf '  ok   %s\n' "$what"
    else printf '  FAIL %s\n' "$what"; eval "${case_}_bad=\$((${case_}_bad + 1))"; fi
}
intact_bad=0 tamper_bad=0 audit_bad=0 control_bad=0

snapshot() {
    for top in work home; do
        (cd "$ev/$top" && find . ! -name . -print) | LC_ALL=C sort | while IFS= read -r p; do
            f=$ev/$top/${p#./}
            if [ -L "$f" ]; then kind=link
            elif [ -d "$f" ]; then kind=dir
            elif [ -f "$f" ]; then
                kind="bytes=$(wc -c <"$f" | tr -d ' ') sha256=$(sha256sum <"$f" | cut -c1-64)"
            else kind=other; fi
            printf '%s/%s\t%s\n' "$top" "${p#./}" "$kind"
        done
    done
}

# run LABEL COMMAND...: clean environment, stdin /dev/null, cwd work/, HOME home/,
# traced when possible.
dalw_runs=''
run() {
    label=$1
    shift
    snapshot >"$h/snap/$label.before"
    rc=0
    if [ "$tracing" = yes ]; then
        (cd "$work" && exec env -i HOME="$home" PATH=/usr/bin:/bin "$strace_bin" -f -ff -qq -s 4096 \
            -e trace=%network,%file,%process,io_uring_setup -o "$h/trace/$label" -- "$@") \
            </dev/null >"$h/runs/$label.stdout" 2>"$h/runs/$label.stderr" || rc=$?
    else
        (cd "$work" && exec env -i HOME="$home" PATH=/usr/bin:/bin "$@") \
            </dev/null >"$h/runs/$label.stdout" 2>"$h/runs/$label.stderr" || rc=$?
    fi
    printf '%s\n' "$rc" >"$h/runs/$label.rc"
    snapshot >"$h/snap/$label.after"
    awk -F '\t' -v run="$label" 'FILENAME == ARGV[1] { old[$1] = $2; next }
        { seen[$1] = 1
          if (!($1 in old)) print run "\tcreated\t" $1 "\t" $2
          else if (old[$1] != $2) print run "\tmodified\t" $1 "\t" $2 }
        END { for (p in old) if (!(p in seen)) print run "\tdeleted\t" p "\t-" }' \
        "$h/snap/$label.before" "$h/snap/$label.after" >>"$h/artifacts.tsv"
    printf '$ %s\n' "$*" | show
    printf '  exit=%s\n' "$rc"
    for stream in stdout stderr; do
        if [ -s "$h/runs/$label.$stream" ]; then sed "s/^/  $stream| /" "$h/runs/$label.$stream" | show
        else printf '  %s| (empty)\n' "$stream"; fi
    done
}
dalw() {
    dalw_runs="$dalw_runs $1"
    run "$@"
}
traced() { [ "$tracing" = yes ] && trace_of "$1" | grep -q '^execve(.*) = 0$'; }

printf '== Measured environment\n'
# strace counts as a tracer only after it has traced a process here. It can
# be installed while ptrace is refused, for example by a seccomp policy.
tracing=no strace_bin=$(command -v "${STRACE:-strace}" || true)
tracer='strace not found'
if [ -n "$strace_bin" ]; then
    tracer="$strace_bin ($("$strace_bin" -V 2>/dev/null | head -n 1))"
    rc=0
    env -i PATH=/usr/bin:/bin "$strace_bin" -f -ff -qq -o "$h/trace/tracer-check" -e trace=%process \
        -- "$(command -v sh)" -c 'exit 0' </dev/null >/dev/null 2>"$h/tracer-check.stderr" || rc=$?
    if [ "$rc" -eq 0 ] && trace_of tracer-check | grep -q '^execve(.*) = 0$'; then tracing=yes
    else tracer="$tracer cannot trace (exit $rc): $(tr '\n' ' ' <"$h/tracer-check.stderr")"; fi
fi
printf 'commit: %s\n' "$(git -C "$root" rev-parse HEAD 2>/dev/null || echo unknown)"
if dirty=$(git -C "$root" status --porcelain 2>/dev/null); then dirty=$(printf '%s' "$dirty" | count .)
else dirty=unknown; fi
printf 'uncommitted paths: %s\n' "$dirty"
printf 'kernel: %s\n' "$(uname -srm)"
printf 'dalw-cli: %s sha256=%s\n' "$cli" "$(sha256sum <"$cli" | cut -c1-64)" | show
printf 'probe: %s sha256=%s\n' "$probe" "$(sha256sum <"$probe" | cut -c1-64)" | show
printf 'source: %s bytes=%s sha256=%s\n' "$src" "$(wc -c <"$src" | tr -d ' ')" "$(sha256sum <"$src" | cut -c1-64)" | show
printf 'tracer: %s\n' "$tracer"
printf 'evidence: %s\n' "$ev"
printf 'child environment: env -i HOME=$EV/home PATH=/usr/bin:/bin, stdin /dev/null, cwd $EV/work\n'

printf '\n== Network isolation\n'
ns=$(readlink /proc/self/ns/net 2>/dev/null || echo unknown)
ifaces=$(awk 'NR > 2 { sub(/:.*/, ""); gsub(/[ \t]/, ""); print }' /proc/net/dev | LC_ALL=C sort | tr '\n' ' ')
# route_counts 4|6 FILE PREFIX prints PREFIX_routes, PREFIX_default and
# PREFIX_reject: all routes, default routes, and default routes flagged
# RTF_REJECT (0x0200). A new namespace on a kernel with IPv6 lists reject
# defaults on lo. They refuse traffic, so they are not a way out.
route_counts() {
    awk -v family="$1" -v prefix="$3" '
        function hex(s,    i, d, n) {
            n = 0; s = tolower(s)
            for (i = 1; i <= length(s); i++) {
                d = index("0123456789abcdef", substr(s, i, 1))
                if (!d) return -1
                n = n * 16 + d - 1
            }
            return n
        }
        family == 4 && FNR == 1 { next }
        {
            routes++
            if (family == 4) { dflt = $2 == "00000000" && $8 == "00000000"; flags = $4 }
            else { dflt = $1 == "00000000000000000000000000000000" && $2 == "00"; flags = $9 }
            if (dflt) { defaults++; if (int(hex(flags) / 512) % 2) rejects++ }
        }
        END { printf "%s_routes=%d %s_default=%d %s_reject=%d\n", prefix, routes, prefix, defaults, prefix, rejects }' "$2"
}
# The parser must classify known tables before its result on this kernel counts.
zero=00000000000000000000000000000000
printf '%s 00 %s 00 %s ffffffff 00000001 00000000 00200200       lo\n' \
    "$zero" "$zero" "$zero" "$zero" "$zero" "$zero" >"$h/routes-reject.v6"
printf '%s 00 %s 00 fe800000000000000000000000000001 00000400 00000001 00000000 00450003     eth0\n' \
    "$zero" "$zero" >"$h/routes-gateway.v6"
printf 'Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\neth0\t00000000\t0100000A\t0003\t0\t0\t0\t00000000\t0\t0\t0\n' \
    >"$h/routes-gateway.v4"
parser="$(route_counts 6 "$h/routes-reject.v6" a) $(route_counts 6 "$h/routes-gateway.v6" b) $(route_counts 4 "$h/routes-gateway.v4" c)"
eval "$(route_counts 4 /proc/net/route v4)"
if [ -r /proc/net/ipv6_route ]; then
    eval "$(route_counts 6 /proc/net/ipv6_route v6)"
    v6_note="routes=$v6_routes default=$v6_default reject=$v6_reject"
else
    v6_default=0 v6_reject=0 v6_note='no /proc/net/ipv6_route (kernel without IPv6)'
fi
isolation=ok
if [ "$DALW_OFFLINE_STAGE" = none ]; then isolation='no network namespace could be created'
elif [ "$ns" = "$DALW_OFFLINE_OUTER_NS" ]; then isolation='namespace equals the caller namespace'
elif [ "$ifaces" != 'lo ' ]; then isolation="interfaces besides lo: $ifaces"
elif [ "$parser" != 'a_routes=2 a_default=2 a_reject=2 b_routes=1 b_default=1 b_reject=0 c_routes=1 c_default=1 c_reject=0' ]; then
    isolation="route parser misread its fixtures: $parser"
elif [ $((v4_default - v4_reject + v6_default - v6_reject)) -ne 0 ]; then
    isolation='default route without the reject flag'
fi
printf 'entered with: %s\nnamespace: %s (caller %s)\n' "$DALW_OFFLINE_STAGE" "$ns" "$DALW_OFFLINE_OUTER_NS"
printf 'interfaces: %s\nipv4 routes=%s default=%s reject=%s\nipv6 %s\nisolation: %s\n' \
    "$ifaces" "$v4_routes" "$v4_default" "$v4_reject" "$v6_note" "$isolation"

# Checks that could not run are counted as skipped, not failed. Any skipped
# control check keeps network coverage from VERIFIED_OFFLINE.
control_skipped=0
control() {
    if [ "$isolation" != ok ]; then
        printf 'control %s skipped: no isolated namespace, so no packet is attempted\n' "$1"
        control_skipped=$((control_skipped + 5))
        return
    fi
    run "$1" "$probe"
    check control "probe exited 0 (no connection established or in progress)" test "$(rc_of "$1")" -eq 0
    if [ "$tracing" != yes ]; then
        printf '  trace: processes=null ipv4/ipv6 socket operations=null\n'
        printf '  skip 4 trace checks: no working tracer\n'
        control_skipped=$((control_skipped + 4))
        return
    fi
    v4_pattern='^connect\(.*sa_family=AF_INET,.*inet_addr\("192\.0\.2\.1"\).*= -1 ENETUNREACH'
    v6_pattern='^(socket\(AF_INET6|connect\(.*sa_family=AF_INET6)'
    # An IPv6 attempt is refused when the kernel has no IPv6 (socket fails with
    # EAFNOSUPPORT) or the namespace has no route or no usable source address
    # (connect fails with ENETUNREACH or EADDRNOTAVAIL).
    v6_refused='^socket\(AF_INET6,.*= -1 EAFNOSUPPORT |^connect\(.*sa_family=AF_INET6,.*"2001:db8::1".*= -1 (ENETUNREACH|EADDRNOTAVAIL) '
    v4_file='' v6_file=''
    for f in "$h/trace/$1".*; do
        if [ -e "$f" ] && grep -Eq "$v4_pattern" "$f"; then v4_file=$f; fi
        if [ -e "$f" ] && grep -Eq "$v6_pattern" "$f"; then v6_file=$f; fi
    done
    v6_line=$(trace_of "$1" | grep -E "$v6_pattern" | tail -n 1 || true)
    inet=$(trace_of "$1" | grep -E "^($net_re)\\(.*AF_INET" | count .)
    printf '  trace: processes=%s ipv4/ipv6 socket operations=%s\n' "$(processes "$1")" "$inet"
    trace_of "$1" | grep -E "^($net_re)\\(" | sed 's/^/  trace| /'
    check control "tracer recorded the probe execve" traced "$1"
    check control "IPv4 connect to 192.0.2.1:80 traced and refused with ENETUNREACH" test -n "$v4_file"
    check control "IPv6 attempt traced in a forked child and refused" \
        sh -c 'test -n "$1" && test "$1" != "$2" && printf "%s\n" "$3" | grep -Eq "$4"' \
        sh "$v6_file" "$v4_file" "$v6_line" "$v6_refused"
    check control "counter used for dalw-cli counts the control attempts (>= 2)" test "$inet" -ge 2
    case $v6_line in
        'socket(AF_INET6,'*'= -1 EAFNOSUPPORT '*)
            printf '  note: IPv6 was refused by the kernel (EAFNOSUPPORT), not by routing; the IPv4 attempt is the isolation control\n' ;;
        'connect('*'= -1 EADDRNOTAVAIL '*)
            printf '  note: IPv6 connect was refused with EADDRNOTAVAIL: the namespace has no usable IPv6 source address\n' ;;
    esac
}

printf '\n== Positive control before dalw-cli\n'
control control-before

printf '\n== Case 1: intact source citation\n'
locate() {
    hits=$(LC_ALL=C grep -boF -- "«$1»" "$src" || true)
    if [ "$(printf '%s\n' "$hits" | count .)" -ne 1 ]; then echo none; return; fi
    echo $((${hits%%:*} + 2))
}
offset=$(locate "$passage")
printf 'passage located at byte %s of %s (the historical offset 24 refers to another file)\n' "$offset" "$rel"
check intact "passage literal is $passage_len UTF-8 bytes" test "$(printf '%s' "$passage" | wc -c | tr -d ' ')" -eq "$passage_len"
check intact "exactly one guillemet-delimited copy of the passage in $rel" test "$offset" != none
case $offset in none) offset=0 ;; esac
check intact "bytes before and after the range are « and »" \
    test "$(bytes "$src" $((offset - 2)) 2 | hex):$(bytes "$src" $((offset + passage_len)) 2 | hex)" = c2ab:c2bb
check intact "sha256 of the $passage_len located bytes equals the oracle" \
    test "$(bytes "$src" "$offset" "$passage_len" | sha256sum | cut -c1-64)" = "$passage_sha"
check intact "oracle quote position: bytes $quote_at..$((quote_at + quote_len - 1)) of the passage are $quote" \
    test "$(bytes "$src" $((offset + quote_at)) "$quote_len")" = "$quote"

row() {
    printf '%s#byte=%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$rel" "$2" "$1" "$rel" "$2" "$3" "$4" "$5"
}
{
    for other in 'من هو مخترع المحرك البخاري؟' 'جيمس واط'; do
        at=$(locate "$other")
        case $at in none) echo "missing distractor passage: $other" >&2; at=0 ;; esac
        n=$(printf '%s' "$other" | wc -c | tr -d ' ')
        row distractor "$at" "$n" "$(bytes "$src" "$at" "$n" | sha256sum | cut -c1-64)" "$(bytes "$src" "$at" "$n")"
    done
    row target "$offset" "$passage_len" "$passage_sha" "$(bytes "$src" "$offset" "$passage_len")"
} >"$h/corpus.tsv"
check intact "corpus has 3 rows and the target is row $target_doc" test "$(count . <"$h/corpus.tsv")" -eq 3

dalw index "$cli" index sidra.dalw "$h/corpus.tsv"
shard=$work/sidra.dalw
check intact "index exited 0" test "$(rc_of index)" -eq 0
size=0 pin=unknown trailer=''
if [ -f "$shard" ]; then
    size=$(wc -c <"$shard" | tr -d ' ')
    pin=$(head -c $((size - 32)) "$shard" | sha256sum | cut -c1-64)
    trailer=$(tail -c 32 "$shard" | hex)
fi
printf 'independent pin: sha256 of the first %s of %s shard bytes = %s\n' "$((size - 32))" "$size" "$pin"
check intact "shard trailer equals the independent body digest" test "$trailer" = "$pin"

dalw search "$cli" search sidra.dalw 10 "$keyword"
doc=$(field doc "$h/runs/search.stdout")
check intact "search exited 0 with exactly one hit" \
    test "$(rc_of search):$(count . <"$h/runs/search.stdout")" = 0:1
check intact "hit is document $target_doc in shard $pin" \
    grep -Fq "\"shard\":\"$pin\",\"doc\":$target_doc," "$h/runs/search.stdout"
check intact "hit records range $offset+$passage_len and the oracle digest" \
    grep -Fq "\"warc\":{\"file\":\"$rel\",\"offset\":$offset,\"length\":$passage_len},\"digest\":\"$passage_sha\"" "$h/runs/search.stdout"

dalw cite "$cli" cite sidra.dalw "${doc:-0}" "$src" "$quote"
receipt=$(cat "$h/runs/cite.stdout")
expected=$(printf '{"shard":"%s","doc":%s,"source_sha256":"%s","source_offset":%s,"source_length":%s,"offset":%s,"length":%s}' \
    "$pin" "$target_doc" "$passage_sha" "$offset" "$passage_len" $((offset + quote_at)) "$quote_len")
quote_offset=$(field offset "$h/runs/cite.stdout") quote_length=$(field length "$h/runs/cite.stdout")
check intact "cite exited 0" test "$(rc_of cite)" -eq 0
check intact "receipt equals the independently built receipt" test "$receipt" = "$expected"
check intact "receipt offset $quote_offset length $quote_length reads $quote from the source file" \
    test "$(bytes "$src" "${quote_offset:-0}" "${quote_length:-0}")" = "$quote"

dalw verify "$cli" verify sidra.dalw "$pin"
check intact "verify with the independent pin exited 0" test "$(rc_of verify)" -eq 0
check intact "verify reports docs=3 verified=1 sha256=$pin" \
    grep -Eq "^docs=3 .* verified=1 sha256=$pin\$" "$h/runs/verify.stdout"
case $pin in *0) wrong="${pin%?}1" ;; *) wrong="${pin%?}0" ;; esac
dalw verify-wrong-pin "$cli" verify sidra.dalw "$wrong"
check intact "verify with a pin differing in the last digit exited non-zero" test "$(rc_of verify-wrong-pin)" -ne 0
check intact "wrong pin produced no stdout and names the digest mismatch" \
    sh -c 'test ! -s "$1" && grep -Fxq "shard differs from the expected digest" "$2"' \
    sh "$h/runs/verify-wrong-pin.stdout" "$h/runs/verify-wrong-pin.stderr"

printf '\n== Case 2: one-byte tamper with identical digits\n'
copy=$ev/workspace/$rel
cp "$src" "$copy"
shard_sha=$(sha256sum <"$shard" 2>/dev/null | cut -c1-64)
dot=$((offset + passage_len - 1))
check tamper "byte $dot of the copy is the passage's final period" test "$(bytes "$copy" "$dot" 1)" = .
printf '!' | dd of="$copy" bs=1 seek="$dot" count=1 conv=notrunc 2>/dev/null
printf 'mutation: %s byte %s . -> !\n' "\$EV/workspace/$rel" "$dot"
check tamper "cmp lists exactly one differing byte, '.' (056) to '!' (041)" \
    test "$(cmp -l "$src" "$copy" | tr -s ' ' | sed 's/^ //')" = "$((dot + 1)) 56 41"
check tamper "file name, size and recorded range length are unchanged" \
    test "$(basename "$copy"):$(wc -c <"$copy" | tr -d ' ')" = "$(basename "$src"):$(wc -c <"$src" | tr -d ' ')"
check tamper "quote digits are still $quote at byte $((offset + quote_at))" \
    test "$(bytes "$copy" $((offset + quote_at)) "$quote_len")" = "$quote"
check tamper "range digest of the copy differs from the oracle" \
    test "$(bytes "$copy" "$offset" "$passage_len" | sha256sum | cut -c1-64)" != "$passage_sha"

dalw tamper-verify "$cli" verify sidra.dalw "$pin"
check tamper "pinned shard verification still exits 0" test "$(rc_of tamper-verify)" -eq 0
dalw tamper-cite "$cli" cite sidra.dalw "${doc:-0}" "$copy" "$quote"
check tamper "citation of the tampered copy exits non-zero" test "$(rc_of tamper-cite)" -ne 0
check tamper "no receipt on stdout" test ! -s "$h/runs/tamper-cite.stdout"
check tamper "stderr names the source digest mismatch" grep -Fxq 'source digest mismatch' "$h/runs/tamper-cite.stderr"

printf '.' | dd of="$copy" bs=1 seek="$dot" count=1 conv=notrunc 2>/dev/null
printf 'restore: %s byte %s ! -> .\n' "\$EV/workspace/$rel" "$dot"
check tamper "restored copy is byte-identical to the source" cmp -s "$src" "$copy"
dalw restored-cite "$cli" cite sidra.dalw "${doc:-0}" "$copy" "$quote"
check tamper "restored citation exits 0" test "$(rc_of restored-cite)" -eq 0
check tamper "restored receipt is byte-identical to the intact receipt" \
    cmp -s "$h/runs/cite.stdout" "$h/runs/restored-cite.stdout"
check tamper "shard file is unchanged by the tamper runs" \
    test "$(sha256sum <"$shard" 2>/dev/null | cut -c1-64)" = "$shard_sha"
printf '  run             exit  stdout-bytes  stderr\n'
for r in tamper-verify tamper-cite restored-cite; do
    printf '  %-15s %-5s %-13s %s\n' "$r" "$(rc_of "$r")" "$(wc -c <"$h/runs/$r.stdout" | tr -d ' ')" \
        "$(tr '\n' ' ' <"$h/runs/$r.stderr")"
done

printf '\n== Positive control after dalw-cli\n'
control control-after

printf '\n== Network trace of dalw-cli runs\n'
dalw_net=0 dalw_inet=0 untraced=''
for r in $dalw_runs; do
    if traced "$r"; then
        t=yes n=$(trace_of "$r" | grep -E "^($net_re)\\(" | count .)
        i=$(trace_of "$r" | grep -E "^($net_re)\\(.*AF_INET" | count .)
        dalw_net=$((dalw_net + n)) dalw_inet=$((dalw_inet + i))
    else t=no n=null i=null untraced="$untraced $r"; fi
    printf '  %-17s traced=%s processes=%s network-syscalls=%s ipv4/ipv6=%s\n' "$r" "$t" "$(processes "$r")" "$n" "$i"
done

printf '\n== File audit\n'
printf 'dalw-cli changes under fresh $EV/work and HOME=$EV/home (before/after snapshots per run):\n'
for r in $dalw_runs; do
    awk -F '\t' -v run="$r" '$1 == run { printf "  [dalw-cli] run=%s %s %s %s\n", $1, $2, $3, $4 }' "$h/artifacts.tsv"
done
awk -F '\t' '$1 ~ /^control-/ { printf "  [probe] run=%s %s %s %s\n", $1, $2, $3, $4 }' "$h/artifacts.tsv"
printf '  HOME entries after all runs: %s\n' "$( (cd "$home" && find . ! -name .) | count .)"
# Two empty lists are equal, so the comparison counts only when every run was traced.
audit_measured=yes
if [ "$tracing" = yes ] && [ -z "$untraced" ]; then
    printf 'dalw-cli write or namespace syscalls from traces:\n'
    for r in $dalw_runs; do
        trace_of "$r" | grep -E "$write_re" | while IFS= read -r line; do
            path=$(printf '%s\n' "$line" | sed -n 's/^[a-z0-9_]*([^"]*"\([^"]*\)".*/\1/p')
            case $path in
                "$work"/*) path=work/${path#"$work"/} ;;
                "$home"/*) path=home/${path#"$home"/} ;;
                /*) path="OUTSIDE:$path" ;;
                *) path=work/$path ;;
            esac
            printf '%s\t%s\n' "$r" "$path" >>"$h/trace-writes.tsv"
            printf '  [dalw-cli] run=%s %s\n' "$r" "$line" | show
        done
    done
    from_snapshots=$(for r in $dalw_runs; do awk -F '\t' -v run="$r" '$1 == run { print $3 }' "$h/artifacts.tsv"; done | LC_ALL=C sort -u | tr '\n' ' ')
    from_traces=$(cut -f 2 "$h/trace-writes.tsv" | LC_ALL=C sort -u | tr '\n' ' ')
    check audit "traced write paths ($from_traces) equal snapshot changes ($from_snapshots)" \
        test "$from_traces" = "$from_snapshots"
    check audit "no traced write outside \$EV/work" sh -c '! grep -q "OUTSIDE:" "$1"' sh "$h/trace-writes.tsv"
    printf 'paths dalw-cli opened read-only:\n'
    for r in $dalw_runs; do trace_of "$r"; done | grep -E '^(open|openat|openat2)\(' |
        grep -Ev 'O_(WRONLY|RDWR|CREAT|TRUNC|APPEND)' |
        sed -n 's/^[a-z0-9_]*([^"]*"\([^"]*\)".*/\1/p' | LC_ALL=C sort | uniq -c | show
    sqlite=$(for r in $dalw_runs; do trace_of "$r"; done | grep -Ei 'sqlite|\.db"|-journal"|-wal"' | count . || true)
    printf 'SQLite: %s traced path(s) match sqlite, .db, -journal or -wal\n' "$sqlite"
else
    if [ "$tracing" = yes ]; then printf 'trace-based file audit: UNMEASURED (untraced runs:%s)\n' "$untraced"
    else printf 'trace-based file audit: UNMEASURED (no working tracer)\n'; fi
    audit_measured=no
fi
check audit "dalw-cli wrote nothing under HOME" sh -c '! cut -f 3 "$1" | grep -q "^home/"' sh "$h/artifacts.tsv"
printf 'harness-owned files (written by this script, not by dalw-cli):\n'
(cd "$ev" && find . -type f ! -path './work/*' ! -path './home/*') | LC_ALL=C sort | sed 's|^\./|  [harness] $EV/|'
printf '  [harness] $EV/work and $EV/home (empty directories created before the first run)\n'

if [ -n "$untraced" ] && [ "$tracing" = yes ]; then printf 'untraced dalw-cli runs:%s\n' "$untraced"; fi
if [ "$tracing" = yes ] && [ -z "$untraced" ] && [ "$dalw_net" -gt 0 ]; then network=ATTEMPTS_OBSERVED
elif [ "$tracing" != yes ] || [ "$isolation" != ok ] || [ "$control_bad" -ne 0 ] || [ "$control_skipped" -ne 0 ] ||
    [ -n "$untraced" ]; then
    network=UNMEASURED
else network=VERIFIED_OFFLINE; fi
if [ "$intact_bad" -eq 0 ]; then intact=PASSED; else intact=FAILED; fi
if [ "$tamper_bad" -eq 0 ]; then tamper=PASSED; else tamper=FAILED; fi
if [ "$audit_bad" -ne 0 ]; then audit=INCONSISTENT
elif [ "$audit_measured" = no ]; then audit=UNMEASURED
else audit=CONSISTENT; fi
# null marks a value that was not measured.
if [ "$network" = UNMEASURED ]; then attempts=null syscalls=null; else attempts=$dalw_inet syscalls=$dalw_net; fi
quote_at_text=${quote_offset:+$quote_offset bytes} quote_len_text=${quote_length:+$quote_length bytes}

{
    printf 'Intact Citation Status: %s (Exit Code: %s)\n' "$intact" "$(rc_of cite)"
    printf 'Tamper Detection Status: %s (Exit Code: %s)\n' "$tamper" "$(rc_of tamper-cite)"
    printf 'Network Coverage Status: %s (Attempt Count: %s)\n' "$network" "$attempts"
    printf 'Exact Quote Offset: %s | Length: %s\n' "${quote_at_text:-null}" "${quote_len_text:-null}"
    printf 'Network-class syscalls by dalw-cli, any address family: %s\n' "$syscalls"
    printf 'File Audit Status: %s\n' "$audit"
    printf 'Failed checks: intact=%s tamper=%s control=%s audit=%s\n' "$intact_bad" "$tamper_bad" "$control_bad" "$audit_bad"
    printf 'Skipped control checks (no tracer or no namespace): %s\n' "$control_skipped"
} >"$h/summary.txt"
printf '\n== Summary\n'
cat "$h/summary.txt"
if [ "$intact$tamper$network$audit" = PASSEDPASSEDVERIFIED_OFFLINECONSISTENT ]; then
    echo 'dalw offline check passed'
else
    echo 'dalw offline check failed' >&2
    exit 1
fi
