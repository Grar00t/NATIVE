#!/usr/bin/env bash
set -euo pipefail
if (( $# < 3 || $# > 4 )); then
    echo 'usage: kernel_test.sh OBJECT FIXTURES LOG [BPFFS]' >&2
    exit 2
fi
object=$(realpath -m -- "$1")
fixtures=$(realpath -m -- "$2")
log=$(realpath -m -- "$3")
bpffs=${4:-/sys/fs/bpf}
mkdir -p -- "$(dirname -- "$log")"
command -v jq >/dev/null || { echo 'jq is required' >&2; exit 1; }
logs=$(mktemp -d "$log.commands.XXXXXXXX")
: > "$logs/commands.jsonl"
: > "$logs/cases.jsonl"
: > "$logs/host-only.jsonl"
error='unexpected failure'
pins=
count=0
seq=0
finish() {
    local rc=$?
    trap - EXIT
    if [[ -n $pins ]]; then rm -rf -- "$pins" || rc=1; fi
    local status=failed
    if (( rc == 0 )); then status=passed; error=; fi
    jq -n --arg status "$status" --arg error "$error" --arg logs "$logs" \
        --slurpfile commands "$logs/commands.jsonl" \
        --slurpfile cases "$logs/cases.jsonl" \
        --slurpfile host_only "$logs/host-only.jsonl" \
        '{status:$status,interface_attached:false,command_logs:$logs,commands:$commands,cases:$cases,host_only_cases:$host_only,error:(if $error=="" then null else $error end)}' > "$log" || rc=1
    exit "$rc"
}
trap finish EXIT
fail() { error=$*; printf '%s\n' "$error" >&2; exit 1; }
run() {
    local start end rc=0 out err argv
    seq=$((seq+1)); out="$logs/$seq.stdout"; err="$logs/$seq.stderr"
    start=$(date +%s%3N)
    "$@" > "$out" 2> "$err" || rc=$?
    end=$(date +%s%3N)
    argv=$(jq -n --args '$ARGS.positional' -- "$@")
    jq -nc --argjson argv "$argv" --argjson exit_code "$rc" --argjson elapsed_ms "$((end-start))" \
        --arg stdout_file "$out" --arg stderr_file "$err" \
        '{argv:$argv,exit_code:$exit_code,elapsed_ms:$elapsed_ms,stdout_file:$stdout_file,stderr_file:$stderr_file}' >> "$logs/commands.jsonl"
    (( rc == 0 )) || fail "command failed ($rc): $*; stderr: $err"
    last_stdout=$out
}
bpftool=$(command -v bpftool) || fail 'bpftool is required; kernel verification was not run'
[[ -f $object ]] || fail "missing eBPF object: $object"
[[ -d $fixtures ]] || fail "missing fixtures: $fixtures"
find "$fixtures" -type f -name manifest.json -print0 | sort -z > "$logs/manifests"
[[ -s $logs/manifests ]] || fail 'no packet fixture manifests'
run "$bpftool" version
while IFS= read -r -d '' manifest; do
    jq -e '(.policy_hex|type=="string" and test("^[0-9a-f]{80}$")) and (.cases|type=="array" and length>0) and all(.cases[]; (.name|type=="string") and (.file|type=="string") and (.action==1 or .action==2))' "$manifest" >/dev/null || fail "invalid manifest: $manifest"
    policy=$(jq -r '.policy_hex' "$manifest")
    bytes=()
    for ((i=0;i<80;i+=2)); do bytes+=("${policy:i:2}"); done
    pins=$(mktemp -d "$bpffs/kspike-test-XXXXXXXX") || fail "bpffs is not writable: $bpffs"
    mkdir -- "$pins/maps" || fail "cannot create maps directory: $pins"
    program="$pins/program"; policy_map="$pins/maps/kspike_policy"
    run "$bpftool" -d prog load "$object" "$program" type xdp pinmaps "$pins/maps"
    run "$bpftool" map update pinned "$policy_map" key hex 00 00 00 00 value hex "${bytes[@]}"
    run "$bpftool" map freeze pinned "$policy_map"
    jq -c '.cases[]' "$manifest" > "$logs/manifest-cases.jsonl" || fail "invalid cases: $manifest"
    executed=0
    while IFS= read -r case_json; do
        name=$(jq -er '.name' <<< "$case_json")
        file=$(jq -er '.file' <<< "$case_json")
        expected=$(jq -er '.action' <<< "$case_json")
        packet=$(realpath -e -- "$(dirname -- "$manifest")/$file") || fail "missing packet: $file"
        [[ $packet == "$fixtures/"* && -f $packet ]] || fail "fixture escapes directory: $packet"
        if (( $(stat -c %s -- "$packet") < 14 )); then
            jq -nc --arg name "$name" --arg policy "$manifest" '{name:$name,policy:$policy,reason:"shorter than Ethernet header"}' >> "$logs/host-only.jsonl"
            continue
        fi
        run "$bpftool" -j prog run pinned "$program" data_in "$packet" repeat 1
        actual=$(jq -er '.retval|select(type=="number")' "$last_stdout") || fail "missing XDP retval: $name"
        jq -nc --arg name "$name" --arg policy "$manifest" --argjson expected "$expected" --argjson actual "$actual" \
            '{name:$name,policy:$policy,expected:$expected,actual:$actual}' >> "$logs/cases.jsonl"
        executed=$((executed+1)); count=$((count+1))
        [[ $actual == "$expected" ]] || fail "$name: expected $expected, got $actual"
    done < "$logs/manifest-cases.jsonl"
    (( executed > 0 )) || fail "no XDP fixture executed for $manifest"
    rm -rf -- "$pins"; pins=
done < "$logs/manifests"
printf 'kernel XDP: %d cases passed; no interface attached\n' "$count"
