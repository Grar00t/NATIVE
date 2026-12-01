#!/usr/bin/env bash
# Remove only untracked compiler outputs and explicit Makefile output paths.
# Other files (including datasets, shards, mock source and notes in build/) stay.
# Stop builds before using --apply; this is not a concurrent-build coordinator.
set -euo pipefail
export LC_ALL=C

mode=dry-run
case ${1:-} in
    '') ;;
    --dry-run) mode=dry-run; shift ;;
    --apply) mode=apply; shift ;;
    --help|-h)
        printf '%s\n' 'Usage: clean_native_repo.sh [--dry-run|--apply]' \
            'Default: print candidates; --apply removes them.' \
            'Tracked files, unknown data and symlink targets are never candidates.'
        exit 0 ;;
    *) printf 'unknown option: %s\n' "$1" >&2; exit 2 ;;
esac
if (($#)); then
    printf 'unexpected argument: %s\n' "$1" >&2
    exit 2
fi
fail() { printf 'clean-native-repo: %s\n' "$*" >&2; exit 2; }
[[ ! -L ${BASH_SOURCE[0]} ]] || fail 'script must not be a symbolic link'
script_dir=$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
root=$(git -C "$script_dir" rev-parse --show-toplevel 2>/dev/null) ||
    fail 'script must be at the root of a Git worktree'
[[ $script_dir == "$root" ]] || fail 'script must be at the root of a Git worktree'
cd -- "$root"
[[ -f Makefile && -f .gitignore ]] || fail 'missing repository build manifest'

# Walk components without resolving links; never inspect a link target.
symlink_component() {
    local remaining=$1 component prefix=.
    while [[ -n $remaining ]]; do
        component=${remaining%%/*}
        if [[ $remaining == */* ]]; then remaining=${remaining#*/}; else remaining=; fi
        [[ $component != . && $component != .. && -n $component ]] || return 0
        prefix=$prefix/$component
        [[ ! -L $prefix ]] || return 0
    done
    return 1
}
scoped() {
    case $1 in
        build|build/*|asm/build|asm/build/*|hadeed/build|hadeed/build/*|model/build|model/build/*|lang/build|lang/build/*) return 0 ;;
        retrieval/native/*.o|retrieval/native/test_*|retrieval/lowlevel/*.o|retrieval/lowlevel/*.a|retrieval/lowlevel/dalw-cli|retrieval/lowlevel/test_*|retrieval/lowlevel/bench_isect|retrieval/lowlevel/.dalw-cli-link) return 0 ;;
        lang/niyahlex|lang/niyahparse|lang/niyahrun|lang/niyahc|lang/niyahc-tile|lang/tests/*_test|lang/tests/native_result_probe|lang/tests/lex/*.actual|lang/tests/parse/*.actual) return 0 ;;
        ribat/ribat-hash-test|ribat/ribat-capability-test|ribat/ribat-width-test) return 0 ;;
        *) return 1 ;;
    esac
}
is_tracked() {
    git --literal-pathspecs ls-files --error-unmatch -- "$1" >/dev/null 2>&1 ||
        git cat-file -e "HEAD:$1" 2>/dev/null
}
generated() {
    local path=$1 magic
    # ELF objects/executables and ar archives in the bounded build scopes.
    magic=$(od -An -tx1 -N8 -- "$path" | tr -d ' \n')
    case $magic in
        7f454c46*|213c617263683e0a) return 0 ;;
    esac
    # Exact raw outputs of hadeed/Makefile and hadeed/desktop/Makefile.
    case $path in
        hadeed/build/boot.bin|hadeed/build/stage1.bin|hadeed/build/stage1.pad|hadeed/build/kernel.bin|hadeed/build/kernel.pad|hadeed/build/hadeed.img|\
        hadeed/build/framebuffer/boot.bin|hadeed/build/framebuffer/stage1.bin|hadeed/build/framebuffer/stage1.pad|hadeed/build/framebuffer/kernel.bin|hadeed/build/framebuffer/kernel.pad|hadeed/build/framebuffer/hadeed.img|\
        hadeed/build/desktop/boot.bin|hadeed/build/desktop/stage1.bin|hadeed/build/desktop/stage1.pad|hadeed/build/desktop/kernel.bin|hadeed/build/desktop/kernel.pad|hadeed/build/desktop/hadeed-desktop.img|\
        asm/build/tensor/project.nir|asm/build/tensor/project.s|asm/build/tensor/intervals|asm/build/tensor/assignment|retrieval/lowlevel/.dalw-cli-link) return 0 ;;
        lang/tests/lex/*.actual|lang/tests/parse/*.actual)
            git --literal-pathspecs ls-files --error-unmatch -- "${path%.actual}.expected" >/dev/null 2>&1
            return $? ;;
    esac
    return 1
}

# Refuse even a symlinked empty output directory, before candidate enumeration.
for scope in build asm/build hadeed/build model/build lang/build retrieval/native retrieval/lowlevel lang/tests ribat; do
    symlink_component "$scope" && fail "symlink component in output scope: $scope"
done
inventory=$(mktemp "${TMPDIR:-/tmp}/native-clean.XXXXXXXX")
trap 'rm -f -- "$inventory"' EXIT HUP INT TERM
# No exclude patterns: enumerate ignored AND nonignored untracked outputs.
# Git never emits tracked files or traverses another repository here.
git ls-files --others -z -- > "$inventory"
candidates=()
retained=0
invalid=0
while IFS= read -r -d '' path; do
    scoped "$path" || continue
    if symlink_component "$path"; then
        printf 'REFUSE symlink %q\n' "$path" >&2
        invalid=1
    elif [[ ! -f $path ]]; then
        printf 'KEEP nonregular %q\n' "$path"
        retained=$((retained + 1))
    elif is_tracked "$path"; then
        printf 'KEEP tracked %q\n' "$path"
    elif generated "$path"; then
        candidates+=("$path")
    else
        printf 'KEEP unclassified %q\n' "$path"
        retained=$((retained + 1))
    fi
done < "$inventory"
((invalid == 0)) || fail 'preflight failed; no files removed'

for path in "${candidates[@]}"; do
    # Recheck the path and index immediately before deletion.
    symlink_component "$path" && fail "path became a symlink: $path"
    [[ -f $path ]] || fail "candidate disappeared or changed type: $path"
    if is_tracked "$path"; then
        fail "candidate is now tracked: $path"
    fi
    if [[ $mode == apply ]]; then
        rm -- "$path"
        printf 'REMOVE %q\n' "$path"
    else
        printf 'WOULD_REMOVE %q\n' "$path"
    fi
done
printf 'mode=%s candidates=%d retained_unclassified=%d\n' "$mode" "${#candidates[@]}" "$retained"
