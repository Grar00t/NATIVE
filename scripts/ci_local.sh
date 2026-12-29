#!/usr/bin/env bash
# Free local CI for the C11 engine: the same four builds the GitHub workflow
# describes, run on this machine. Build folders stay in build/ci/ so later runs
# are incremental.
#
#   scripts/ci_local.sh             all four: gcc, clang, asan+ubsan, openmp
#   scripts/ci_local.sh gcc clang   only the named ones
#
# Exit 0 only if every selected build configures, compiles and passes ctest.
set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
jobs="$(nproc 2>/dev/null || echo 4)"
out="$root/build/ci"
mkdir -p "$out"

all=(gcc clang asan openmp)
selected=("$@")
[ ${#selected[@]} -eq 0 ] && selected=("${all[@]}")

flags_for() {
    case "$1" in
        gcc)    echo "gcc|-DCMAKE_BUILD_TYPE=Release" ;;
        clang)  echo "clang|-DCMAKE_BUILD_TYPE=Release" ;;
        asan)   echo "gcc|-DCMAKE_BUILD_TYPE=Debug -DNIYAH_ENABLE_SANITIZERS=ON" ;;
        openmp) echo "gcc|-DCMAKE_BUILD_TYPE=Release -DNIYAH_ENABLE_OPENMP=ON" ;;
        *)      return 1 ;;
    esac
}

failed=()
for name in "${selected[@]}"; do
    spec="$(flags_for "$name")" || { echo "unknown build: $name (use: ${all[*]})" >&2; exit 2; }
    cc="${spec%%|*}"
    flags="${spec#*|}"
    dir="$out/$name"
    log="$out/$name.log"
    if ! command -v "$cc" >/dev/null 2>&1; then
        echo "FAIL  $name: compiler $cc not found"
        failed+=("$name")
        continue
    fi
    start=$(date +%s)
    # shellcheck disable=SC2086  # flags is a list of separate -D options
    if CC="$cc" cmake -S "$root/engine" -B "$dir" $flags >"$log" 2>&1 \
        && cmake --build "$dir" -j "$jobs" >>"$log" 2>&1 \
        && ctest --test-dir "$dir" -j "$jobs" --output-on-failure >>"$log" 2>&1; then
        summary="$(grep -E 'tests passed' "$log" | tail -1)"
        echo "PASS  $name ($(( $(date +%s) - start )) s): $summary"
    else
        echo "FAIL  $name ($(( $(date +%s) - start )) s): see $log"
        grep -E 'tests failed|error:|\*\*\*Failed' "$log" | head -5 | sed 's/^/      /'
        failed+=("$name")
    fi
done

if [ ${#failed[@]} -ne 0 ]; then
    echo "local CI: FAILED (${failed[*]})"
    exit 1
fi
echo "local CI: all passed (${selected[*]})"
