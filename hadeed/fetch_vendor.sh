#!/usr/bin/env bash
# Fetch the third-party sources hadeed builds against, each pinned to an exact
# commit, into hadeed/vendor/. hadeed/vendor/ is not committed (about 540 MB).
#
#   ./hadeed/fetch_vendor.sh            fetch what is missing or at the wrong commit
#   ./hadeed/fetch_vendor.sh --check    report only; exit 1 if anything is off
#
# VENDOR_DIR overrides the target folder (default: the vendor/ folder next to this script).
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
vendor="${VENDOR_DIR:-$here/vendor}"
check_only=0
[ "${1:-}" = "--check" ] && check_only=1

# name | url | commit
pins='
bearssl|https://www.bearssl.org/git/BearSSL|7bea48e5e850ab4cafbe68d3765cdaba13a86d6f
clay|https://github.com/nicbarker/clay.git|e6cc36941ab2af5d81107617039d6f527a1c660b
harfbuzz|https://github.com/harfbuzz/harfbuzz.git|8b91135df759d0a43ae1774ca9a9f4d2e07eb7fd
imgui|https://github.com/ocornut/imgui.git|0774d9816289a6e1dbf635b4f246a4fd3376b52f
lexbor|https://github.com/lexbor/lexbor.git|1e0ce8253c016f172bdc085398c5054ceaff2390
litehtml|https://github.com/litehtml/litehtml.git|3d659f76979ae806d02d3824faa56486cd6533ef
lvgl|https://github.com/lvgl/lvgl.git|be01dffac6bfa307927cd7a114d84dcd07e2164e
miniz|https://github.com/richgel999/miniz.git|347653fb1b4dec254f71cebe3b6ca40fdaeab458
nuklear|https://github.com/Immediate-Mode-UI/Nuklear.git|915127a78a8e2695c6afcc3580697b4755a6cc83
stb|https://github.com/nothings/stb.git|21866938dc8288aec83f31bb02e655a0d3847cd7
'

mkdir -p "$vendor"
bad=0
while IFS='|' read -r name url commit; do
    [ -n "$name" ] || continue
    dir="$vendor/$name"
    have=""
    if [ -e "$dir" ]; then
        have="$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)"
    fi
    if [ "$have" = "$commit" ]; then
        echo "ok       $name ${commit:0:12}"
        continue
    fi
    if [ "$check_only" = 1 ]; then
        echo "WRONG    $name have=${have:-missing} want=${commit:0:12}"
        bad=1
        continue
    fi
    if [ -e "$dir" ] && [ -n "$have" ]; then
        echo "update   $name ${have:0:12} -> ${commit:0:12}"
        git -C "$dir" fetch --depth 1 origin "$commit"
        git -C "$dir" checkout --detach --quiet "$commit"
    elif [ -e "$dir" ]; then
        echo "ERROR    $dir exists but is not a git checkout; move it away and rerun" >&2
        bad=1
        continue
    else
        echo "fetch    $name ${commit:0:12}"
        git init --quiet "$dir"
        git -C "$dir" remote add origin "$url"
        git -C "$dir" fetch --depth 1 origin "$commit"
        git -C "$dir" checkout --detach --quiet "$commit"
    fi
done <<<"$pins"

# miniz's CMake build generates this header; hadeed builds miniz without CMake.
if [ "$check_only" = 0 ] && [ -d "$vendor/miniz" ] && [ ! -f "$vendor/miniz/miniz_export.h" ]; then
    printf '#ifndef MINIZ_EXPORT\n#define MINIZ_EXPORT\n#endif\n' > "$vendor/miniz/miniz_export.h"
    echo "wrote    miniz/miniz_export.h"
fi

exit "$bad"
