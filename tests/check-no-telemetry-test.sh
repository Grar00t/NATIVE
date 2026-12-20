#!/bin/sh
# Plants one violation at a time in a copy of the tree and requires
# check-no-telemetry.sh to fail with the expected message.
set -eu
export LC_ALL=C
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tree=$work/tree
mkdir "$tree"
(
    cd "$root"
    find . \( -path ./.git -o -path ./autopilot -o -path ./build -o -path ./hadeed/build \
            -o -path ./model/build -o -path './retrieval/ui/*/bin' \
            -o -path './retrieval/ui/*/obj' \) -prune -o -type f -print |
        while IFS= read -r file; do
            mkdir -p "$tree/${file%/*}"
            cp "$file" "$tree/$file"
        done
)
check="$root/tests/check-no-telemetry.sh"
cases=0

run() {
    status=0
    sh "$check" "$tree" > "$work/log" 2>&1 || status=$?
}
run
if [ "$status" -ne 0 ]; then
    cat "$work/log" >&2
    echo 'NO_TELEMETRY_TEST=FAIL: the unchanged copy does not pass' >&2
    exit 1
fi

# keep FILE...: remember files that the next case changes or creates.
keep() {
    : > "$work/kept"
    for file in "$@"; do
        printf '%s\n' "$file" >> "$work/kept"
        if [ -f "$tree/$file" ]; then cp "$tree/$file" "$work/save.$(printf %s "$file" | tr / _)"; fi
    done
}
restore() {
    while IFS= read -r file; do
        saved="$work/save.$(printf %s "$file" | tr / _)"
        rm -f "$tree/$file"
        if [ -f "$saved" ]; then mv "$saved" "$tree/$file"; fi
    done < "$work/kept"
}
# rejects NAME MESSAGE: the check must fail and print MESSAGE.
rejects() {
    run
    if [ "$status" -ne 1 ] || ! grep -qF -- "$2" "$work/log"; then
        cat "$work/log" >&2
        echo "NO_TELEMETRY_TEST=FAIL: $1 (status $status)" >&2
        exit 1
    fi
    cases=$((cases + 1))
    restore
}
# added NAME FILE LINE MESSAGE: appending LINE to FILE must be rejected.
added() {
    keep "$2"
    printf '%s\n' "$3" >> "$tree/$2"
    rejects "$1" "$4"
}

n=tools/new_source.c
added 'socket call' $n 'int s(void) { return socket(2, 1, 0); }' "unlisted net match in $n"
added 'socket header' $n '#include <sys/socket.h>' "unlisted net match in $n"
added 'name lookup' $n 'int r = getaddrinfo(h, p, 0, &a);' "unlisted net match in $n"
added 'managed client' tools/new.cs 'var c = new HttpClient();' 'unlisted net match in tools/new.cs'
added 'download in a script' tools/new.sh 'curl -fsS "$address"' 'unlisted net match in tools/new.sh'
added 'build time fetch' tools/CMakeLists.txt 'FetchContent_Declare(x)' 'unlisted net match in tools/CMakeLists.txt'
added 'network module import' tools/new.py 'import urllib.request' 'unlisted net match in tools/new.py'
added 'address' $n 'const char *u = "https://collect.vendor.io/v1";' "unlisted host match in $n"
added 'bare host name' $n 'const char *h = "updates.vendor.io";' "unlisted host match in $n"
added 'IPv4 literal' $n 'const char *a = "203.0.114.77";' "unlisted host match in $n"
added 'IPv6 literal' $n 'const char *a = "2606:4700::1111";' "unlisted host match in $n"
added 'crash uploader' $n 'void crash_upload(void);' "unlisted ident match in $n"
added 'update check' $n 'void checkForUpdates(void);' "unlisted ident match in $n"
added 'analytics key' $n 'const char *measurement_id;' "unlisted ident match in $n"
added 'new match in a listed file' retrieval/search/niyah_url.c \
    '/* https://collect.vendor.io */' 'unlisted host match in retrieval/search/niyah_url.c'
added 'new file in a listed directory' hadeed/desktop/third_party/sheenbidi/Source/New.c \
    '/* https://collect.vendor.io */' \
    'unlisted host match in hadeed/desktop/third_party/sheenbidi/'
added 'unreviewed network card code in the kernel' hadeed/kernel/main.c 'static int pci_port = 0xcf8;' \
    'unlisted nic match in hadeed/kernel/main.c'
added 'new card match in a reviewed driver' hadeed/kernel/e1000.c '/* rtl8139 */' \
    'unlisted nic match in hadeed/kernel/e1000.c'
keep hadeed/desktop/Makefile
sed 's|desktop/main.c desktop/input.c|desktop/main.c desktop/input.c ../retrieval/search/niyah_url.c|' \
    "$root/hadeed/desktop/Makefile" > "$tree/hadeed/desktop/Makefile"
rejects 'host component in an image build' 'operating system image input outside hadeed/'
added 'host header in the kernel' hadeed/kernel/pit.c \
    '#include "../../retrieval/search/niyah_url.h"' \
    'operating system source includes a host component'
added 'second emulator start' hadeed/scripts/run-qemu.sh \
    'qemu-system-x86_64 -machine pc -drive file=x' 'hadeed/scripts/run-qemu.sh: 2 emulator start(s)'
added 'start without a machine option' tools/new.sh \
    'qemu-system-x86_64 -hda disk.img' 'tools/new.sh: 1 emulator start(s), 0 with -nic none'

# An allowed entry with a correct digest still cannot cover an image source.
keep hadeed/kernel/pit.c tests/telemetry-allowlist.tsv
printf '#include <netdb.h>\n' >> "$tree/hadeed/kernel/pit.c"
sh "$check" --list "$tree" |
    awk -F '\t' -v OFS='\t' '$1 == "hadeed/kernel/pit.c" && NF == 3 {
        print $1, $2, $3, "an entry that must not be enough for a kernel source" }' \
    >> "$tree/tests/telemetry-allowlist.tsv"
rejects 'allowed network code in the kernel' \
    'net match in operating system source hadeed/kernel/pit.c cannot be allowed'

# Nor can it cover a header, which no build command names.
keep hadeed/kernel/memory.h tests/telemetry-allowlist.tsv
printf 'void analytics_event(void);\n' >> "$tree/hadeed/kernel/memory.h"
sh "$check" --list "$tree" |
    awk -F '\t' -v OFS='\t' '$1 == "hadeed/kernel/memory.h" && NF == 3 {
        print $1, $2, $3, "an entry that must not be enough for a kernel header" }' \
    >> "$tree/tests/telemetry-allowlist.tsv"
rejects 'allowed identifier in a kernel header' \
    'ident match in operating system source hadeed/kernel/memory.h cannot be allowed'

keep hadeed/desktop/Makefile
sed 's|-Ikernel -Idesktop|-Ikernel -Idesktop -I../retrieval/search|' \
    "$root/hadeed/desktop/Makefile" > "$tree/hadeed/desktop/Makefile"
rejects 'include path leaving the image tree' 'operating system image include path outside hadeed/'

keep hadeed/tests/boot.sh
sed 's/ -nic none//' "$root/hadeed/tests/boot.sh" > "$tree/hadeed/tests/boot.sh"
rejects 'boot test with a network card' 'hadeed/tests/boot.sh: 1 emulator start(s), 0 with -nic none'

keep hadeed/tests/boot.sh
sed 's/ -nic none/ -nic none -netdev user,id=n0/' "$root/hadeed/tests/boot.sh" \
    > "$tree/hadeed/tests/boot.sh"
rejects 'boot test with a network backend' '1 other network option(s)'

keep hadeed/tests/boot.sh
sed 's/ -nic none/ -netdev user,id=n0,restrict=off -device e1000,netdev=n0/' "$root/hadeed/tests/boot.sh" \
    > "$tree/hadeed/tests/boot.sh"
rejects 'boot test with an unrestricted user network' '0 isolated, 2 other network option(s)'

keep hadeed/tests/boot.sh
sed 's/ -nic none/ -nic none -device virtio-net-pci/' "$root/hadeed/tests/boot.sh" \
    > "$tree/hadeed/tests/boot.sh"
rejects 'boot test with a card and no isolated backend' '0 isolated, 1 other network option(s)'

keep hadeed/tests/boot.sh
sed 's/ -nic none/ -netdev user,id=n0,restrict=on -device e1000,netdev=n0 -netdev tap,id=n1/' \
    "$root/hadeed/tests/boot.sh" > "$tree/hadeed/tests/boot.sh"
rejects 'boot test with a second, open backend' '1 isolated, 1 other network option(s)'

keep tests/telemetry-allowlist.tsv
printf 'tools/gone.c\thost\t0123456789abcdef\tan entry for a file that does not exist\n' \
    >> "$tree/tests/telemetry-allowlist.tsv"
rejects 'stale entry' 'allowlist entry is out of date: tools/gone.c'

keep tests/telemetry-allowlist.tsv
printf 'tools/gone.c\thost\t0123456789abcdef\t\n' >> "$tree/tests/telemetry-allowlist.tsv"
rejects 'entry without a reason' 'allowlist lines need path, category, digest and a written reason'

keep tools/link.c
ln -s /dev/null "$tree/tools/link.c"
rejects 'symbolic link' 'symbolic link is not scanned: tools/link.c'

keep tests/telemetry-allowlist.tsv
rm "$tree/tests/telemetry-allowlist.tsv"
status=0
sh "$check" "$tree" > "$work/log" 2>&1 || status=$?
[ "$status" -eq 2 ] || { echo "NO_TELEMETRY_TEST=FAIL: missing list (status $status)" >&2; exit 1; }
cases=$((cases + 1))
restore

# An unreadable file must stop the check, since it cannot be searched.
if [ "$(id -u)" -ne 0 ]; then
    : > "$tree/tools/unreadable.c"
    chmod 000 "$tree/tools/unreadable.c"
    status=0
    sh "$check" "$tree" > "$work/log" 2>&1 || status=$?
    rm -f "$tree/tools/unreadable.c"
    [ "$status" -eq 2 ] || { echo "NO_TELEMETRY_TEST=FAIL: unreadable file (status $status)" >&2; exit 1; }
    cases=$((cases + 1))
fi

run
[ "$status" -eq 0 ] || { cat "$work/log" >&2; echo 'NO_TELEMETRY_TEST=FAIL: copy not restored' >&2; exit 1; }
printf 'NO_TELEMETRY_TEST=PASS cases=%s\n' "$cases"
