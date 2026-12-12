#!/bin/sh
# Rejects Python sources and notebooks, tracked or not, and build rules that
# need a Python or Node package toolchain.
set -eu
cd "$(dirname "$0")/.."
files=$(git ls-files --cached --others --exclude-standard '*.py' '*.pyw' '*.pyc' '*.ipynb')
if [ -n "$files" ]; then
    printf 'Non-native sources are not allowed:\n%s\n' "$files" >&2
    exit 1
fi
if git grep -nEi '(^|[[:space:]=])(python[23]?|\$\(PYTHON\)|npm|pip[0-9]*)([[:space:]]|$)' -- '*Makefile*' '*.mk' '*CMakeLists.txt' '.github/workflows/*'; then
    echo 'Non-native build dependency is not allowed' >&2
    exit 1
fi
printf '%s\n' 'NATIVE_SOURCE_CHECK=PASS'
