#!/bin/sh
# Fails when a source file holds network code, a network card driver, a hard
# coded host name or IP address, or an update checker, crash uploader or
# analytics identifier that tests/telemetry-allowlist.tsv does not list with a
# reason. It also keeps the operating system images apart from the host tools
# and requires every emulator start to disable the network card or to use an
# isolated (restrict=on) user network. docs/privacy.md states what this proves.
#
# Usage: check-no-telemetry.sh [ROOT]
#        check-no-telemetry.sh --list [ROOT]   print findings with their digests
set -eu
export LC_ALL=C

list=0
if [ "${1:-}" = --list ]; then
    list=1
    shift
fi
root=${1:-$(dirname "$0")/..}
cd "$root"
allow=tests/telemetry-allowlist.tsv
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failed=0
fail() {
    printf '%s\n' "$*" >&2
    failed=1
}

# Every text file is scanned except documentation, licence texts, this check and
# its list and test, version control data, run records and build output.
find . \( -path ./.git -o -path '*/.git' -o -path ./autopilot -o -path ./build -o -path ./hadeed/build \
        -o -path ./model/build -o -path './retrieval/ui/*/bin' \
        -o -path './retrieval/ui/*/obj' -o -path ./docs/images \) -prune -o \
    \( -type f -o -type l \) \
    ! -name '*.md' ! -name LICENSE ! -name 'OFL-*.txt' \
    ! -path ./tests/check-no-telemetry.sh ! -path "./$allow" \
    ! -path ./tests/check-no-telemetry-test.sh -print > "$work/files"
sed 's|^\./||' "$work/files" | sort > "$work/sorted"
mv "$work/sorted" "$work/files"
: > "$work/scan_files"
while IFS= read -r file; do
    # A link could point outside the tree and hide what a build would read.
    if [ -L "$file" ]; then
        fail "symbolic link is not scanned: $file"
    else
        printf '%s\n' "$file" >> "$work/scan_files"
    fi
done < "$work/files"
mv "$work/scan_files" "$work/files"

# search CATEGORY GREP_OPTIONS PATTERN: append "category file match" records.
search() {
    category=$1 options=$2 pattern=$3
    status=0
    tr '\n' '\0' < "$work/files" |
        xargs -0 sh -c 'grep -I -H -o -E "$@"; s=$?; [ "$s" -le 1 ]' grep \
            "$options" -e "$pattern" -- > "$work/matches" || status=$?
    if [ "$status" -ne 0 ]; then
        echo "check-no-telemetry: search failed for $category" >&2
        exit 2
    fi
    # Leading punctuation that a pattern needed as context is not part of a match.
    awk -v category="$category" '{
        colon = index($0, ":")
        file = substr($0, 1, colon - 1)
        text = substr($0, colon + 1)
        gsub(/\t/, " ", text)
        sub(/^ +/, "", text)
        sub(/ +$/, "", text)
        print category "\t" file "\t" text
    }' "$work/matches" >> "$work/found"
}
: > "$work/found"
: > "$work/emulator"

# Network stack, DNS and HTTP client code.
search net -E '(^|[^A-Za-z0-9_])(socket|socketpair|connect|listen|sendto|recvfrom|sendmsg|recvmsg|getaddrinfo|gethostbyname|getnameinfo|inet_pton|inet_addr|WSAStartup|WinHttp[A-Za-z]+|Internet(Open|Connect|ReadFile)[A-Za-z]*|HttpSendRequest[A-Za-z]*|curl_[a-z_]+|urlopen)[[:space:]]*\('
search net -E '#[[:space:]]*include[[:space:]]*[<"](sys/socket\.h|netinet/[^>"]*|arpa/inet\.h|netdb\.h|winsock2?\.h|ws2tcpip\.h|winhttp\.h|wininet\.h|curl/[^>"]*|lwip/[^>"]*|openssl/[^>"]*)[>"]'
search net -i '(ws2_32|winhttp\.lib|wininet|libcurl|[[:space:]]-lcurl|[[:space:]]-lssl|System\.Net[A-Za-z.]*|HttpClient|WebClient|TcpClient|UdpClient|ClientWebSocket|WebRequest|<PackageReference)'
search net -E '(^|[^A-Za-z0-9_./-])(curl|wget|ncat|scp|sftp|Invoke-WebRequest|Invoke-RestMethod|Start-BitsTransfer|FetchContent[A-Za-z_]*|ExternalProject[A-Za-z_]*|file\(DOWNLOAD|git (clone|fetch|pull)|pip3? install|npm (install|ci))($|[^A-Za-z0-9_])'
search net -E '^[[:space:]]*(import|from)[[:space:]]+(socket|urllib|http|requests|ftplib|smtplib|telnetlib|xmlrpc)([[:space:].,]|$)'
search net -E '(SYS|__NR)_(socket|connect|sendto|recvfrom|sendmsg|recvmsg)'
# Network card discovery and drivers in freestanding code. Unlike net, a
# reviewed nic entry may cover an operating system source.
search nic -i '(0xcf8|0xcfc|e1000|rtl81[0-9]{2}|ne2000|virtio[_-]?net)([^0-9a-f]|$)'

# Hard coded host names and IP addresses.
search host -i '(https?|ftp|wss?|git|ssh|mqtt|ldaps?|smtps?)://[^][:space:]"'\''<>(){},;\\]*'
search host -E '(^|[^0-9.])((25[0-5]|2[0-4][0-9]|1?[0-9]?[0-9])\.){3}(25[0-5]|2[0-4][0-9]|1?[0-9]?[0-9])($|[^0-9.])'
search host -E '["'\''[]([0-9A-Fa-f]{0,4}:){2,7}[0-9A-Fa-f]{0,4}(%[A-Za-z0-9]+)?[]"'\'']'
search host -i '["'\''][a-z0-9-]+(\.[a-z0-9-]+)*\.(com|net|org|io|ai|app|dev|co|info|cloud|sa|xyz|me|gov|edu|example|test|invalid)(:[0-9]+)?(/[^"'\'' ]*)?["'\'']'
search host -E 'INADDR_[A-Z_]+|in6addr_[a-z_]+'

# Update checkers, crash uploaders and analytics identifiers.
search ident -i '[A-Za-z0-9_]*(telemetry|analytics|crash[_-]?(report|upload|pad|dump)|auto[_-]?update|(check|poll)[_-]?(for[_-]?)?updates?|update[_-]?(check|server|url|channel)|instrumentation[_-]?key|tracking[_-]?id|measurement[_-]?id|(device|install|installation|machine)[_-]?id|beacon|phone[_-]?home|usage[_-]?stat)[A-Za-z0-9_]*'

sort "$work/found" > "$work/sorted"
mv "$work/sorted" "$work/found"
[ -f "$allow" ] || { echo "check-no-telemetry: missing $allow" >&2; exit 2; }
grep -v -e '^#' -e '^$' "$allow" > "$work/allow" || true

# Each finding belongs to its file, or to a directory the list names for that
# category (a path ending in "/"). Records become "key category file match".
awk -F '\t' -v OFS='\t' '
    FNR == NR { if ($1 ~ /\/$/) directory[$1 FS $2] = 1; next }
    {
        key = $2
        for (entry in directory) {
            split(entry, part, FS)
            if (part[2] == $1 && index($2, part[1]) == 1) key = part[1]
        }
        print key, $1, $2, $3
    }' "$work/allow" "$work/found" > "$work/keyed"

# One digest per key and category over every file and match in it, so any added,
# removed or changed match needs a new reviewed entry.
cut -f1,2 "$work/keyed" | sort -u > "$work/groups"
: > "$work/current"
tab=$(printf '\t')
matches() { # KEY CATEGORY: print "file match" records.
    awk -F '\t' -v k="$1" -v c="$2" '$1 == k && $2 == c { print $3 "\t" $4 }' "$work/keyed"
}
while IFS="$tab" read -r key category; do
    digest=$(matches "$key" "$category" | sha256sum | cut -c1-16)
    printf '%s\t%s\t%s\n' "$key" "$category" "$digest" >> "$work/current"
done < "$work/groups"
sort "$work/current" > "$work/sorted"
mv "$work/sorted" "$work/current"

if [ "$list" -eq 1 ]; then
    while IFS="$tab" read -r key category digest; do
        printf '%s\t%s\t%s\n' "$key" "$category" "$digest"
        matches "$key" "$category" | sort | uniq -c
    done < "$work/current"
    exit 0
fi

# The files that go into the two operating system images, from a dry run of
# their build rules. Nothing outside hadeed/ may be one of them, except the one
# shared matrix kernel.
image_inputs() {
    make -s --no-print-directory -C hadeed -B -n "$@" > "$work/dry" 2>"$work/dry.err" || {
        cat "$work/dry.err" >&2
        echo "check-no-telemetry: cannot list image build inputs" >&2
        exit 2
    }
    tr ' \t;"=' '\n\n\n\n\n' < "$work/dry" |
        sed 's/^-I//' |
        grep -E '\.(c|h|asm|s|S|inc|ld|py|txt|spec)$' |
        grep -v '^build/' || true
}
{
    image_inputs build/hadeed.img
    image_inputs -f desktop/Makefile build/desktop/hadeed-desktop.img
} > "$work/inputs.raw"
: > "$work/image"
sort -u "$work/inputs.raw" | while IFS= read -r input; do
    case "$input" in
        ../asm/src/gemm_i8.s) echo asm/src/gemm_i8.s ;;
        /*|*..*) echo "OUTSIDE $input" ;;
        *) if [ -f "hadeed/$input" ]; then echo "hadeed/$input"; else echo "OUTSIDE $input"; fi ;;
    esac
done > "$work/image"
# Include paths in hadeed build dry runs leaving hadeed/ (except ../asm).
if grep -oE -- '-I[^[:space:]";]+' "$work/dry" | sed 's/^-I//' | grep -vE '^(\.\./asm|/usr/include(/|$))' | grep -qE '^(/|[.][.]/)'; then
    fail "operating system image include path outside hadeed/"
fi
if grep -q '^OUTSIDE ' "$work/image"; then
    fail "operating system image input outside hadeed/:
$(sed -n 's/^OUTSIDE /    /p' "$work/image")"
fi
# The two kernels and their loaders must be in the list, or the dry run changed.
for required in hadeed/kernel/main.c hadeed/desktop/main.c hadeed/boot/stage1.asm \
    hadeed/desktop/stage1.asm hadeed/desktop/text/text.c asm/src/gemm_i8.s; do
    grep -qx "$required" "$work/image" || fail "image input list is missing $required"
done
# Headers and included files reached by relative paths.
if grep -rIn -E '(#[[:space:]]*include|\.include|\.incbin|^[[:space:]]*include)[[:space:]]+["<]?[^">]*(retrieval|model|engine|lang|tools|ribat|experiments)/' \
    hadeed --exclude-dir=build > "$work/includes"; then
    fail "operating system source includes a host component:
$(cat "$work/includes")"
fi

# Every emulator start in the tree must remove the network card, or attach it
# only to a user network with restrict=on, which has no route to the host or
# beyond. A start is counted for each machine option and, in files naming the
# emulator, for each boot medium option only when no machine option is
# present, because one start can attach several drives.
occurrences() { # PATTERN FILE
    { grep -I -o -E -e "$1" -- "$2" || true; } | wc -l
}
sep="[[:space:]\"']"
while IFS= read -r file; do
    starts=$(occurrences "(^|$sep)-machine($sep|\$)" "$file")
    if grep -I -q -F qemu-system -- "$file"; then
        media=$(occurrences "(^|$sep)-(drive|hda|cdrom|kernel)($sep|\$)" "$file")
        [ "$starts" -gt 0 ] || starts=$media
    fi
    [ "$starts" -gt 0 ] || continue
    quiet=$(occurrences "-nic[\"', ]+none" "$file")
    isolated=$(occurrences "-netdev[\"', ]+user,[^[:space:]\"']*restrict=(on|yes)" "$file")
    backends=$(occurrences "(^|$sep)-(netdev|net)($sep|\$)" "$file")
    cards=$(occurrences "-device[\"', ]+(e1000|rtl81|virtio-net|ne2k)" "$file")
    other=$((backends - isolated))
    [ "$cards" -le "$isolated" ] || other=$((other + cards - isolated))
    if [ "$((quiet + isolated))" -ne "$starts" ] || [ "$other" -ne 0 ]; then
        fail "$file: $starts emulator start(s), $quiet with -nic none, $isolated isolated, $other other network option(s)"
    fi
    printf '%s\n' "$file" >> "$work/emulator"
done < "$work/files"
# The boot tests must be among the files seen, or the pattern stopped matching.
for required in hadeed/tests/boot.sh hadeed/desktop/check.cpp; do
    grep -qxF "$required" "$work/emulator" || fail "no emulator start found in $required"
done

# Compare the findings with the reviewed list.
awk -F '\t' 'NF != 4 || $2 !~ /^(net|nic|host|ident)$/ || length($3) != 16 || length($4) < 20 {
    print "    " $0
    bad = 1
} END { exit bad }' "$work/allow" > "$work/bad" ||
    fail "allowlist lines need path, category, digest and a written reason:
$(cat "$work/bad")"
cut -f1,2 "$work/allow" | sort | uniq -d > "$work/twice"
[ ! -s "$work/twice" ] || fail "allowlist lists an entry twice:
$(cat "$work/twice")"
cut -f1-3 "$work/allow" | sort > "$work/allowed"

comm -23 "$work/current" "$work/allowed" > "$work/new"
while IFS="$tab" read -r key category digest; do
    fail "unlisted $category match in $key (digest $digest):
$(matches "$key" "$category" | sort | uniq -c)"
done < "$work/new"
comm -13 "$work/current" "$work/allowed" > "$work/stale"
while IFS="$tab" read -r key category digest; do
    fail "allowlist entry is out of date: $key $category $digest"
done < "$work/stale"

# No list entry can permit network code or an identifier in an image input.
# Card drivers (nic) and addresses (host) need a reviewed entry instead.
awk -F '\t' '$1 == "net" || $1 == "ident" { print $2 "\t" $1 }' "$work/found" | sort -u > "$work/strict"
while IFS="$tab" read -r file category; do
    case "$file" in
        hadeed/*)
            fail "$category match in operating system source $file cannot be allowed"
            continue
            ;;
    esac
    if grep -qxF "$file" "$work/image"; then
        fail "$category match in operating system source $file cannot be allowed"
    fi
done < "$work/strict"

[ "$failed" -eq 0 ] || exit 1
printf 'NO_TELEMETRY_CHECK=PASS files=%s image_inputs=%s allowed=%s\n' \
    "$(wc -l < "$work/files")" "$(wc -l < "$work/image")" "$(wc -l < "$work/allow")"
