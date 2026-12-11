#!/bin/sh
# Links a PE32+ and a PE32 image with the GNU linker, reads both with peinfo and
# with objdump, and requires the same headers, sections, imports and base
# relocations. Usage: crosscheck.sh DIRECTORY_WITH_PEINFO
set -eu
export LC_ALL=C
peinfo=$(CDPATH= cd -- "$1" && pwd)/peinfo
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

# Sixteen named exports put some import hints above 9, and ordinal 300 differs
# between decimal and hexadecimal, so a wrong number base cannot match.
images() {
    bits=$1 emulation=$2 prefix=$3 word=$4
    {
        echo .text
        for n in 00 01 02 03 04 05 06 07 08 09 10 11 12 13 14 15 ByNumber; do
            printf '.globl %sNative%s\n%sNative%s:\n ret\n' "$prefix" "$n" "$prefix" "$n"
        done
    } > lib.s
    {
        echo 'LIBRARY base.dll'
        echo EXPORTS
        for n in 00 01 02 03 04 05 06 07 08 09 10 11 12 13 14 15; do echo " Native$n"; done
        echo ' NativeByNumber @300 NONAME'
    } > lib.def
    {
        printf '.text\n.globl _start\n_start:\n'
        for n in 00 03 11 15 ByNumber; do printf ' call %sNative%s\n' "$prefix" "$n"; done
        printf ' ret\n.data\n%s _start, value, _start, value\nvalue: %s 7\n' "$word" "$word"
    } > app.s
    as "--$bits" lib.s -o lib.o
    as "--$bits" app.s -o app.o
    ld -m "$emulation" --shared -e "${prefix}Native00" lib.o lib.def -o base.dll \
        --out-implib libbase.a
    ld -m "$emulation" -e _start --subsystem console --dynamicbase --enable-reloc-section \
        app.o libbase.a -o "app$bits.exe"
}

from_peinfo() {
    "$peinfo" "$1" > peinfo.txt
    base=$(awk '$1 == "image" { print $3 }' peinfo.txt)
    awk '$1 == "image" { print $5, $7, $9 }' peinfo.txt | {
        read -r entry size alignment
        echo "H $((base)) $((entry)) $((size)) $((${alignment%/*})) $((${alignment#*/}))"
    }
    awk '$1 == "format" { print "S", $6 }' peinfo.txt |
        while read -r _ subsystem; do echo "U $subsystem"; done
    awk '$2 == "rva" { print $1, $3, $5, $9 }' peinfo.txt |
        while read -r name rva vsize at; do
            echo "S $name $((base + rva)) $((vsize)) $((at))"
        done
    awk '$2 == "address" { library = $1; next }
         $1 == "ordinal" { print "O", library, $2; next }
         $2 == "hint" { print "I", library, $1, $3 }' peinfo.txt
    awk '$2 == "DIR64" || $2 == "HIGHLOW" { print $1, $2 }' peinfo.txt |
        while read -r rva type; do echo "R $((rva)) $type"; done
}

from_objdump() {
    objdump -p "$1" > headers.txt
    objdump -h "$1" > sections.txt
    field() { awk -v key="$1" '$1 == key { print $2; exit }' headers.txt; }
    echo "H $((0x$(field ImageBase))) $((0x$(field AddressOfEntryPoint)))" \
        "$((0x$(field SizeOfImage))) $((0x$(field SectionAlignment)))" \
        "$((0x$(field FileAlignment)))"
    echo "U $(field Subsystem | sed 's/^0*//')"
    awk '$1 ~ /^[0-9]+$/ { print $2, $4, $3, $6 }' sections.txt |
        while read -r name vma size at; do
            echo "S $name $((0x$vma)) $((0x$size)) $((0x$at))"
        done
    # Member rows are "vma ordinal hint name bound-to"; hints are hexadecimal.
    awk '$1 == "DLL" && $2 == "Name:" { library = $3; next }
         $1 == "vma:" { next }
         NF >= 4 && $2 == "<none>" && library != "" { print "I", library, $4, $3; next }
         NF >= 4 && $3 == "<none>" && library != "" { print "O", library, $2; next }
         NF == 0 { library = "" }' headers.txt |
        while read -r kind library a b; do
            if [ "$kind" = I ]; then echo "I $library $a $((0x$b))"; else echo "O $library $a"; fi
        done
    awk '$1 == "reloc" && $NF != "ABSOLUTE" { gsub(/[][]/, "", $(NF - 1)); print $(NF - 1), $NF }' \
        headers.txt |
        while read -r rva type; do echo "R $((0x$rva)) $type"; done
}

images 64 i386pep '' .quad
images 32 i386pe _ .long
for bits in 64 32; do
    from_peinfo "app$bits.exe" > ours.txt
    from_objdump "app$bits.exe" > theirs.txt
    if ! diff -u theirs.txt ours.txt; then
        echo "PE_CROSSCHECK=FAIL bits=$bits" >&2
        exit 1
    fi
    # An empty list on both sides would compare equal, so require the content.
    for expected in 'H 1:1' 'U 1:1' 'S 4:99' 'I 4:4' 'O 1:1' 'R 4:99'; do
        kind=${expected%% *} range=${expected#* }
        count=$(grep -c "^$kind " ours.txt || true)
        if [ "$count" -lt "${range%:*}" ] || [ "$count" -gt "${range#*:}" ]; then
            echo "PE_CROSSCHECK=FAIL bits=$bits kind=$kind count=$count" >&2
            exit 1
        fi
    done
    echo "PE_CROSSCHECK bits=$bits records=$(wc -l < ours.txt) match"
done
echo PE_CROSSCHECK=PASS
