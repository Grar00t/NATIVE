#!/usr/bin/env bash
set -euo pipefail
REPO="${NATIVE_REPO:-/home/user/Projects/NATIVE}"
INDEX="${NATIVE_SEMANTIC_INDEX:-/home/user/niyah-data/native-gemma-index/repos_embeddings.jsonl}"
SIDECAR="${NATIVE_SEMANTIC_SIDECAR:-${INDEX}.sha256}"
CANDIDATES="${NATIVE_CANDIDATES:-}"
API="http://127.0.0.1:${NATIVE_EMBED_PORT:-8091}/v1/embeddings"
MODEL="${NATIVE_EMBED_MODEL:-embedding-gemma}"
MAX_BYTES="${NATIVE_MAX_BYTES:-3500}"
MIN_BYTES="${NATIVE_MIN_BYTES:-256}"
LOCAL_DOCS=(     "ARCHITECTURE.md"     "CODEMAP.md"     "CONSTITUTION.md"     "DECISIONS/ADR-0001-g4-plan-walk-opt-in.md"     "DECISIONS/ADR-0002-groundwork-files-stay-local.md"     "DECISIONS/README.md"     "PROJECT.md"     "bugs/001-make-check-broken-on-main.md" )
for cmd in bash python3 jq curl git sha256sum comm sort mktemp mv grep cat wc; do     command -v "$cmd" >/dev/null || {         echo "ERROR: Missing dependency: $cmd" >&2;         exit 1;     }; done
[[ "$MAX_BYTES" =~ ^[0-9]+$ && "$MIN_BYTES" =~ ^[0-9]+$ ]] && (( MAX_BYTES >= MIN_BYTES && MIN_BYTES >= 64 )) || {     echo "ERROR: Invalid byte bounds (MAX_BYTES=$MAX_BYTES MIN_BYTES=$MIN_BYTES)" >&2;     exit 1; }
git -C "$REPO" rev-parse --is-inside-work-tree >/dev/null 2>&1 || {     echo "ERROR: Not a git repository: $REPO" >&2;     exit 1; }
[[ ! -d "$INDEX" && ! -d "$SIDECAR" ]] || {     echo "ERROR: Index or sidecar path is a directory" >&2;     exit 2; }
[[ -z "$CANDIDATES" || -s "$CANDIDATES" ]] || {     echo "ERROR: Candidates file missing or empty: $CANDIDATES" >&2;     exit 1; }
index_dir="$(dirname -- "$INDEX")"
sidecar_dir="$(dirname -- "$SIDECAR")"
mkdir -p -- "$index_dir" "$sidecar_dir"
TMP_DIR="$(mktemp -d)"
TMP_INDEX="$(mktemp -- "$index_dir/.$(basename -- "$INDEX").XXXXXX")"
TMP_SIDECAR="$(mktemp -- "$sidecar_dir/.$(basename -- "$SIDECAR").XXXXXX")"
cleanup() {     rm -rf -- "$TMP_DIR";     [[ -z "${TMP_INDEX:-}" ]] || rm -f -- "$TMP_INDEX";     [[ -z "${TMP_SIDECAR:-}" ]] || rm -f -- "$TMP_SIDECAR"; }
trap cleanup EXIT INT TERM HUP
TMP_TRACKED="$TMP_DIR/tracked.txt"
TMP_EXISTING="$TMP_DIR/existing.tsv"
TMP_EXISTING_PATHS="$TMP_DIR/existing_paths.txt"
TMP_RAW_TARGETS="$TMP_DIR/raw_targets.txt"
TMP_TARGETS="$TMP_DIR/targets.txt"
TMP_KEEP="$TMP_DIR/keep.txt"
TMP_NEW_ROWS="$TMP_DIR/new_rows.jsonl"
TMP_NEW_ROW="$TMP_DIR/new_row.json"
TMP_SLICE="$TMP_DIR/slice.txt"
TMP_REQ="$TMP_DIR/req.json"
TMP_RESP="$TMP_DIR/resp.json"
: > "$TMP_KEEP"
: > "$TMP_NEW_ROWS"
: > "$TMP_SIDECAR"
git -C "$REPO" -c core.quotepath=false ls-files | LC_ALL=C sort -u > "$TMP_TRACKED"
if [[ -z "$CANDIDATES" ]]; then
    CANDIDATES="$TMP_DIR/candidates.txt"
    grep -vE '(^|/)(third_party|upstream)/' "$TMP_TRACKED" \
        | grep -viE '\.(png|ttf|bin)$' \
        | grep -vE '(^|/)(LICENSE|\.gitignore|\.gitattributes)$' \
        | grep -vE '^(asm/equs/|asm/data/|asm/tests/qkv/data/|docs/images/|autopilot/mmr-xdp/|agent/)' \
        | grep -vE '(components\.lock\.json|c11\.tokens\.json|vocab\.json|g4_table\.s|atlas\.spec|icons\.txt|\.expected)$' \
        > "$CANDIDATES"
fi
declare -A HAVE_ROW=()
EXPECTED_DIM=""
if [[ -s "$INDEX" ]]; then     jq -r '
        select(type == "object")
        | select((.path | type) == "string" and (.path | length) > 0)
        | select((.dim | type) == "number" and .dim > 0)
        | select((.embedding | type) == "array" and (.embedding | length) == .dim)
        | "\(.dim)\t\(.path)"
    ' "$INDEX" > "$TMP_EXISTING";     while IFS=$'\t' read -r dim path; do         [[ -n "$path" ]] || continue;         HAVE_ROW["$path"]=1;         [[ -n "$EXPECTED_DIM" ]] || EXPECTED_DIM="$dim";     done < "$TMP_EXISTING";     cut -f2- "$TMP_EXISTING" | LC_ALL=C sort -u > "$TMP_EXISTING_PATHS"; else     : > "$TMP_EXISTING_PATHS"; fi
declare -A OLD_SIG=()
if [[ -s "$SIDECAR" ]]; then     while IFS=$'\t' read -r sig path; do         [[ -n "$sig" && -n "$path" ]] || continue;         OLD_SIG["$path"]="$sig";     done < "$SIDECAR"; fi
{     comm -12 "$TMP_TRACKED" "$TMP_EXISTING_PATHS";     while IFS= read -r rel; do         rel="${rel%$'\r'}";         [[ -n "$rel" ]] && printf '%s\n' "$rel";     done < "$CANDIDATES";     for doc in "${LOCAL_DOCS[@]}"; do         printf '%s\n' "$doc";     done; } | LC_ALL=C sort -u > "$TMP_RAW_TARGETS"
: > "$TMP_TARGETS"
while IFS= read -r rel; do     [[ -n "$rel" && -f "$REPO/$rel" ]] || continue;     printf '%s\n' "$rel" >> "$TMP_TARGETS"; done < "$TMP_RAW_TARGETS"
kept=0
updated=0
skipped_empty=0
slice_file() {
    python3 - "$1" "$2" "$3" <<'PY'
import re, sys

src, limit_str, dst = sys.argv[1], sys.argv[2], sys.argv[3]
limit = int(limit_str)
with open(src, "rb") as f:
    text = f.read().decode("utf-8", "ignore").replace("\x00", "")

if src.lower().endswith(".s"):
    m = re.search(r"(?m)^[ \t]*\.section[ \t]+\.text(?:\s|,|$)", text)
    if m:
        tail = text[m.start():]
        if tail.strip():
            text = tail

enc = text.encode("utf-8")
if len(enc) > limit:
    text = enc[:limit].decode("utf-8", "ignore")

if not text.strip():
    sys.exit(3)

with open(dst, "wb") as out:
    out.write(text.encode("utf-8"))
PY
 }
while IFS= read -r rel; do     abs="$REPO/$rel";     file_hash="$(sha256sum -- "$abs")";     file_hash="${file_hash%% *}";     file_hash="${file_hash#\\}";     sig="v1|${MODEL}|${MAX_BYTES}|s_text|${file_hash}";      trunc_ok=0; probe="$MAX_BYTES"; while (( probe > MIN_BYTES )); do probe=$((probe / 2)); (( probe < MIN_BYTES )) && probe="$MIN_BYTES"; if [[ -n "${OLD_SIG["$rel"]+x}" && "${OLD_SIG["$rel"]}" == "v1|${MODEL}|${probe}t|s_text|${file_hash}" ]]; then trunc_ok=1; break; fi; done; if [[ -n "${OLD_SIG["$rel"]+x}" && ( "${OLD_SIG["$rel"]}" == "$sig" || "$trunc_ok" == "1" ) && -n "${HAVE_ROW["$rel"]+x}" ]]; then         printf '%s\n' "$rel" >> "$TMP_KEEP";         printf '%s\t%s\n' "${OLD_SIG["$rel"]}" "$rel" >> "$TMP_SIDECAR";         kept=$((kept + 1));         continue;     fi;      limit="$MAX_BYTES";     while :; do         set +e;         slice_file "$abs" "$limit" "$TMP_SLICE";         slice_rc=$?;         set -e;         if (( slice_rc == 3 )); then             echo "SKIP_EMPTY $rel" >&2;             skipped_empty=$((skipped_empty + 1));             break;         elif (( slice_rc != 0 )); then             echo "ERROR: Slice failed for $rel (rc=$slice_rc)" >&2;             exit 1;         fi;          jq -nc --arg model "$MODEL" --rawfile input "$TMP_SLICE"             '{model: $model, input: $input}' > "$TMP_REQ";          http_code="$(curl --noproxy '*' --silent --show-error \
            --connect-timeout 3 \
            --max-time 60 \
            -H 'Content-Type: application/json' \
            -o "$TMP_RESP" \
            -w '%{http_code}' \
            --data-binary "@$TMP_REQ" \
            "$API")" || {                 echo "ERROR: curl request failed for $rel ($API)" >&2;                 exit 1;             };          if [[ "$http_code" == "200" ]]; then             jq -ce --arg path "$rel" --arg exp "${EXPECTED_DIM:-0}" '
                .data[0].embedding
                | select(type == "array" and length > 0)
                | select(all(.[]; type == "number"))
                | select(($exp | tonumber) == 0 or length == ($exp | tonumber))
                | {dim: length, embedding: ., path: $path}
            ' "$TMP_RESP" > "$TMP_NEW_ROW" || {                 echo "ERROR: Invalid or mismatched embedding response for $rel" >&2;                 exit 1;             };             if [[ -z "$EXPECTED_DIM" ]]; then                 EXPECTED_DIM="$(jq -r '.dim' "$TMP_NEW_ROW")";             fi;             cat "$TMP_NEW_ROW" >> "$TMP_NEW_ROWS";             actual_sig="$sig"; (( limit < MAX_BYTES )) && actual_sig="v1|${MODEL}|${limit}t|s_text|${file_hash}"; printf '%s\t%s\n' "$actual_sig" "$rel" >> "$TMP_SIDECAR";             updated=$((updated + 1));             break;         fi;          if [[ "$http_code" == "400" || "$http_code" == "413" || "$http_code" == "500" ]]             && (( limit > MIN_BYTES ))             && grep -qiE 'exceed|context|n_ctx|too (long|large)|input .*size|slot' "$TMP_RESP"; then             next_limit=$((limit / 2));             (( next_limit < MIN_BYTES )) && next_limit="$MIN_BYTES";             echo "RETRY $rel http=$http_code bytes=$limit->$next_limit" >&2;             limit="$next_limit";             continue;         fi;          echo "ERROR: HTTP $http_code for $rel: $(head -c 300 "$TMP_RESP")" >&2;         exit 1;     done; done < "$TMP_TARGETS"
: > "$TMP_INDEX"
if [[ -s "$TMP_KEEP" && -s "$INDEX" ]]; then     jq -cn --rawfile keep "$TMP_KEEP" '
        (reduce ($keep | split("\n") | .[]) as $p ({}; if $p != "" then . + {($p): 1} else . end)) as $wanted
        | foreach inputs as $row ({seen:{}, emit:null};
            if ($row | type) == "object"
               and ($row.path | type) == "string"
               and ($wanted[$row.path] != null)
               and (.seen[$row.path] == null)
               and ($row.dim | type) == "number"
               and ($row.embedding | type) == "array"
               and (($row.embedding | length) == $row.dim)
            then {seen: (.seen + {($row.path): 1}), emit: $row}
            else {seen: .seen, emit: null}
            end;
            if .emit != null then .emit else empty end)
    ' "$INDEX" >> "$TMP_INDEX"; fi
[[ -s "$TMP_NEW_ROWS" ]] && cat "$TMP_NEW_ROWS" >> "$TMP_INDEX"
[[ -s "$TMP_INDEX" ]] || {     echo "ERROR: Refusing to replace index with empty output" >&2;     exit 1; }
jq -e '
    type == "object"
    and (.path | type == "string")
    and (.dim | type == "number" and . > 0)
    and (.embedding | type == "array")
    and ((.embedding | length) == .dim)
' "$TMP_INDEX" >/dev/null
pruned="$(comm -23 "$TMP_EXISTING_PATHS" "$TMP_TARGETS" | wc -l)"
total=$((kept + updated))
mv -f -- "$TMP_INDEX" "$INDEX"
TMP_INDEX=""
mv -f -- "$TMP_SIDECAR" "$SIDECAR"
TMP_SIDECAR=""
printf 'updated=%d kept=%d skipped_empty=%d pruned=%d total=%d dim=%s index=%s\n'     "$updated" "$kept" "$skipped_empty" "$pruned" "$total" "${EXPECTED_DIM:-0}" "$INDEX"
