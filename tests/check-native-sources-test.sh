#!/bin/sh
# Plants one violation at a time in an empty repository and requires
# check-native-sources.sh to fail with the expected message.
set -eu
export LC_ALL=C
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tree=$work/tree
mkdir -p "$tree/tests"
cp "$root/tests/check-native-sources.sh" "$tree/tests/"
git -C "$tree" init -q
cases=0

run() {
    status=0
    sh "$tree/tests/check-native-sources.sh" > "$work/log" 2>&1 || status=$?
}
broken() {
    cat "$work/log" >&2
    echo "NATIVE_SOURCE_TEST=FAIL: $1 (status $status)" >&2
    exit 1
}
# rejects FILE CONTENT TRACKED MESSAGE
rejects() {
    mkdir -p "$tree/$(dirname "$1")"
    printf '%s\n' "$2" > "$tree/$1"
    [ "$3" = untracked ] || git -C "$tree" add -- "$1"
    run
    [ "$status" -eq 1 ] && grep -qF -- "$4" "$work/log" || broken "accepted $3 $1: $2"
    git -C "$tree" rm -q --cached --ignore-unmatch -- "$1"
    rm -f "$tree/$1"
    cases=$((cases + 1))
}

# The Windows client and the FFI library are allowed.
mkdir -p "$tree/ui" "$tree/src"
printf '%s\n' 'class Program {}' > "$tree/ui/Program.cs"
printf '%s\n' 'int casper_init(void);' > "$tree/src/casper_ffi.c"
printf 'ui:\n\tdotnet build ui\n' > "$tree/Makefile"
git -C "$tree" add -- ui src Makefile
run
[ "$status" -eq 0 ] || broken 'rejected an allowed tree'

sources='Non-native sources are not allowed'
runtime='Non-native build dependency is not allowed'
for name in tool.py tool.pyw tool.pyc notes.ipynb; do
    rejects "tools/$name" 'x' tracked "$sources"
    rejects "tools/$name" 'x' untracked "$sources"
done
rejects sub/Makefile 'PYTHON ?= python3' tracked "$runtime"
rejects sub/rules.mk '	$(PYTHON) gen' tracked "$runtime"
rejects sub/Makefile '	python gen' tracked "$runtime"
rejects sub/Makefile '	pip3 download x' tracked "$runtime"
rejects sub/CMakeLists.txt 'COMMAND npm run build' tracked "$runtime"
rejects .github/workflows/ci.yml '      - run: python2 gen' tracked "$runtime"
printf 'NATIVE_SOURCE_TEST=PASS cases=%s\n' "$cases"
