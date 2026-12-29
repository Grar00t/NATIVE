#!/bin/sh
# Lists the imports of PE files and fails on any the Hadeed Win32 shim does
# not export. Replaces the host-side Python helper; needs llvm-objdump only.
# usage: check-imports.sh <compat dir> <file.exe>...
set -eu
OBJDUMP=${OBJDUMP:-llvm-objdump}
compat=$1
shift
exports=$(mktemp)
trap 'rm -f "$exports"' EXIT
for src in kernel32_stubs.c kernel32_extra.c user32_gdi_bridge.c user32_text.c gdi32_draw.c \
           win32_crt_more.c msvcrt_stubs.c; do
    sed -n 's/.*{ *"\([A-Za-z0-9_-]*\.dll\)", *"\([A-Za-z0-9_@?$.]*\)".*/\1!\2/p' "$compat/$src"
done | tr 'A-Z' 'a-z' | sort -u > "$exports"
printf 'shim exports: %s\n' "$(wc -l < "$exports" | tr -d ' ')"
status=0
for exe in "$@"; do
    imports=$("$OBJDUMP" -p "$exe" | awk '
        /DLL Name:/ { dll = tolower($3); next }
        /^[[:space:]]+[0-9]+[[:space:]]+[A-Za-z_]/ && dll != "" { print dll "!" tolower($2) }')
    total=0
    missing=0
    for imp in $imports; do
        total=$((total + 1))
        if ! grep -qxF "$imp" "$exports"; then
            missing=$((missing + 1))
            printf '  MISSING %s\n' "$imp"
        fi
    done
    printf '%s: %s imports, %s missing\n' "$(basename "$exe")" "$total" "$missing"
    [ "$missing" -eq 0 ] || status=1
done
exit "$status"
