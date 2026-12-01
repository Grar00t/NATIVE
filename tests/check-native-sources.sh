#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
files=$(git ls-files '*.py' '*.pyw' '*.pyc')
if [ -n "$files" ]; then
    printf 'Python sources are not allowed:\n%s\n' "$files" >&2
    exit 1
fi
if git grep -nEi '(^|[[:space:]=])(python[23]?|\$\(PYTHON\))([[:space:]]|$)' -- '*Makefile*' '*.mk' '.github/workflows/*'; then
    echo 'Python build dependency is not allowed' >&2
    exit 1
fi
printf '%s\n' 'NATIVE_SOURCE_CHECK=PASS'
