#!/usr/bin/env bash
# Exercise deletion boundaries in disposable Git worktrees only.
set -euo pipefail
export LC_ALL=C
root=$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
work=$(mktemp -d "${TMPDIR:-/tmp}/native-clean-test.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
repo="$work/repo with spaces"
mkdir -p -- "$repo/build" "$repo/lang/tests/lex" "$work/outside"
cp -- "$root/clean_native_repo.sh" "$repo/clean_native_repo.sh"
printf 'all:\n\t@:\n' > "$repo/Makefile"
printf 'build/\n*.o\n*.actual\n' > "$repo/.gitignore"
git init -q "$repo"
printf 'int cleanup_test_symbol(void) { return 7; }\n' > "$work/object.c"
"${CC:-cc}" -std=c11 -c "$work/object.c" -o "$repo/build/temporary object.o"
cp -- "$repo/build/temporary object.o" "$repo/build/tracked.o"
cp -- "$repo/build/temporary object.o" "$repo/build/line"$'\n'"break.o"
printf 'owner notes\n' > "$repo/build/notes.txt"
printf 'not a compiler output\n' > "$repo/build/preserved.o"
printf 'dataset shard\n' > "$repo/build/unverified-shard.bin"
printf 'int mock_input(void) { return 1; }\n' > "$repo/build/mock_input.c"
printf 'expected\n' > "$repo/lang/tests/lex/sample.expected"
printf 'actual\n' > "$repo/lang/tests/lex/sample.actual"
printf 'unmatched actual file\n' > "$repo/lang/tests/lex/notes.actual"
git -C "$repo" add Makefile .gitignore clean_native_repo.sh lang/tests/lex/sample.expected
git -C "$repo" add -f build/tracked.o
git -C "$repo" -c user.name=cleanup-test -c user.email=cleanup-test@localhost commit -qm baseline
before=$(git -C "$repo" hash-object build/tracked.o)
checks=0
check() { "$@" || { printf 'FAIL check %d: %s\n' "$((checks + 1))" "$*" >&2; exit 1; }; checks=$((checks + 1)); }

# Invocation outside the repo still resolves the script's own root.
(cd "$work/outside" && bash "$repo/clean_native_repo.sh") > "$work/dry.log"
check test -f "$repo/build/temporary object.o"
check test -f "$repo/build/line"$'\n'"break.o"
check test -f "$repo/lang/tests/lex/sample.actual"
check grep -q '^mode=dry-run candidates=3 retained_unclassified=5$' "$work/dry.log"

bash "$repo/clean_native_repo.sh" --apply > "$work/apply.log"
check test ! -e "$repo/build/temporary object.o"
check test ! -e "$repo/build/line"$'\n'"break.o"
check test ! -e "$repo/lang/tests/lex/sample.actual"
for file in build/tracked.o build/notes.txt build/preserved.o build/unverified-shard.bin build/mock_input.c lang/tests/lex/notes.actual; do
    check test -f "$repo/$file"
done
check test "$(git -C "$repo" hash-object build/tracked.o)" = "$before"
bash "$repo/clean_native_repo.sh" --apply > "$work/again.log"
check grep -q '^mode=apply candidates=0 retained_unclassified=5$' "$work/again.log"

# A staged deletion does not authorize deleting the surviving worktree file.
git -C "$repo" rm -q --cached -- build/tracked.o
bash "$repo/clean_native_repo.sh" --apply > "$work/staged.log"
check test "$(git -C "$repo" hash-object build/tracked.o)" = "$before"
check grep -q '^KEEP tracked build/tracked.o$' "$work/staged.log"

# A symlink invalidates the complete plan before any deletion occurs.
"${CC:-cc}" -std=c11 -c "$work/object.c" -o "$repo/build/recreated.o"
cp -- "$repo/build/recreated.o" "$work/outside/owner.o"
ln -s "$work/outside/owner.o" "$repo/build/symlink.o"
if bash "$repo/clean_native_repo.sh" --apply > "$work/symlink.log" 2>&1; then
    printf 'FAIL symlink accepted\n' >&2; exit 1
fi
check test -f "$repo/build/recreated.o"
check test -f "$work/outside/owner.o"
check grep -q 'preflight failed; no files removed' "$work/symlink.log"
rm -- "$repo/build/symlink.o"

# Directory links cannot expose another tree, including an empty target.
mkdir -p "$repo/model" "$work/outside/build"
ln -s "$work/outside/build" "$repo/model/build"
if bash "$repo/clean_native_repo.sh" --apply > "$work/scope.log" 2>&1; then
    printf 'FAIL directory symlink accepted\n' >&2; exit 1
fi
check test -f "$repo/build/recreated.o"
check grep -q 'symlink component in output scope: model/build' "$work/scope.log"
rm -- "$repo/model/build"

# A misplaced copy, nonrepository copy, or user-supplied path is rejected.
mkdir -p "$repo/subdir"
cp -- "$repo/clean_native_repo.sh" "$repo/subdir/clean_native_repo.sh"
cp -- "$repo/clean_native_repo.sh" "$work/outside/clean_native_repo.sh"
for misplaced in "$repo/subdir/clean_native_repo.sh" "$work/outside/clean_native_repo.sh"; do
    if bash "$misplaced" --apply > "$work/root.log" 2>&1; then
        printf 'FAIL invalid root accepted\n' >&2; exit 1
    fi
    check grep -q 'script must be at the root of a Git worktree' "$work/root.log"
done
if bash "$repo/clean_native_repo.sh" --apply ../outside > "$work/argument.log" 2>&1; then
    printf 'FAIL caller path accepted\n' >&2; exit 1
fi
check test -f "$repo/build/recreated.o"
check test -f "$work/outside/owner.o"
printf 'clean-native-repo: %d checks passed\n' "$checks"
