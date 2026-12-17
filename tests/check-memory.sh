#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
jobs=$1
flags='-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer'
link="-no-pie $flags"
export ASAN_OPTIONS=detect_leaks=1:halt_on_error=1
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

make -C "$root/verification" "OUT=$work/verification" sanitize

"${CC:-cc}" -std=c11 $flags -DTHINK_WITH_AGENTS -c "$root/tools/think.c" -o "$work/think.o"
"${CXX:-c++}" -std=c++17 $link "$root/tools/agents.cpp" "$root/tools/agent_connectors.cpp" "$work/think.o" -o "$work/think"
sh "$root/tests/agents.sh" "$work/think"

"${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Werror $link -DHADEED_HOST_TEST -I"$root/hadeed/kernel" \
    "$root/hadeed/tests/memory_test.c" "$root/hadeed/kernel/memory.c" -o "$work/guest-memory-test"
"$work/guest-memory-test"

# The PE/COFF reader, on well formed, damaged, truncated and random images.
make -C "$root/tools/pe" "BUILD=$work/pe" \
    "CFLAGS=-std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion $link" LDFLAGS= test

# The freestanding PE32+ loader, pool allocator, and AVX-512 scrub fallback.
make -C "$root/hadeed/compat" "BUILD=$work/compat" sanitize

# Read-only FAT32 parser against a deterministic mkfs.fat image under ASan/UBSan.
"${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Werror $link "$root/hadeed/tests/gen_fat32_fixture.c" -o "$work/gen-fat32-fixture"
"$work/gen-fat32-fixture" "$work/hello.txt" "$work/multi.bin"
dd if=/dev/zero of="$work/fat32.img" bs=512 count=69632 status=none
"$(command -v mkfs.fat 2>/dev/null || echo /usr/sbin/mkfs.fat)" -F 32 -i 44445555 -n HADEED_D -s 1 "$work/fat32.img" >/dev/null
mmd -i "$work/fat32.img" ::/SUB
mcopy -i "$work/fat32.img" "$work/hello.txt" ::/HELLO.TXT
mcopy -i "$work/fat32.img" "$work/multi.bin" ::/SUB/MULTI.BIN
"${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Werror $link -I"$root/hadeed/kernel" \
    "$root/hadeed/tests/fat32_test.c" "$root/hadeed/kernel/fat32.c" -o "$work/fat32-test"
"$work/fat32-test" "$work/fat32.img"

# The icon compiler, on the checked in art and on malformed sources.
"${CC:-cc}" -std=c11 -Wall -Wextra -Wpedantic -Werror $link "$root/hadeed/desktop/generate_icons.c" -o "$work/generate-icons"
"$work/generate-icons" --test "$root/hadeed/desktop/icons.txt"

# Desktop text layout, the bidi library, the document model and the picture
# decoders, from the sources the kernel uses.
make -C "$root/hadeed" -f desktop/Makefile "BUILD=$work/desktop" \
    "TEXT_TEST_CFLAGS=$link" "APP_TEST_CFLAGS=$link" text-test app-test

mkdir -p "$work/ribat"
cp -R "$root/ribat/src" "$root/ribat/tests" "$root/ribat/Makefile" "$work/ribat/"
make -C "$work/ribat" -j"$jobs" "CFLAGS=-std=c11 -Wall -Wextra -Wpedantic -Werror $link" test

for component in engine retrieval/search; do
    build="$work/build/$component"
    set -- "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_EXE_LINKER_FLAGS=$link"
    if [ "$component" = retrieval/search ]; then set -- "$@" "-DCMAKE_CXX_FLAGS=$flags"; fi
    cmake -S "$root/$component" -B "$build" -DCMAKE_BUILD_TYPE=Debug "$@"
    cmake --build "$build" --parallel "$jobs"
    if [ "$component" = retrieval/search ]; then ctest --test-dir "$build" --output-on-failure; fi
done

make -C "$root/asm" -j"$jobs" "QKV_BUILD=$work/qkv" "CFLAGS=$flags" \
    "QKV_LDFLAGS=$link" test-qkv-gradients

# The Make-based components place binaries next to their sources.
mkdir -p "$work/model" "$work/retrieval/lowlevel" "$work/retrieval/native" "$work/lang/tests"
mkdir -p "$work/engine/src" "$work/engine/include/niyah"
cp "$root/engine/src/niyah_publish_internal."? "$work/engine/src/"
cp "$root/engine/include/niyah/status.h" "$work/engine/include/niyah/"
cp -R "$root/model/Core_CPP" "$root/model/include" "$root/model/src" "$root/model/tests" "$work/model/"
cp "$root/model/"*.[ch] "$root/model/Makefile" "$work/model/"
mkdir -p "$work/third_party/yyjson"
cp "$root/third_party/yyjson/yyjson.c" "$root/third_party/yyjson/yyjson.h" "$work/third_party/yyjson/"
make -C "$work/model" -j"$jobs" "CFLAGS=-std=c11 -Wall -Wextra $flags" "LDFLAGS=$link" check

sh "$root/tests/check-engine.sh" "$work/build/engine" "$work/model/build"

for module in native lowlevel; do
    src="$root/retrieval/$module"
    cp "$src/"*.[ch] "$src/Makefile" "$work/retrieval/$module/"
done
cp "$root/retrieval/lowlevel/test_cli.sh" "$work/retrieval/lowlevel/"
mkdir -p "$work/retrieval/search"
cp "$root/retrieval/search/niyah_url.c" "$root/retrieval/search/niyah_url.h" "$work/retrieval/search/"
make -C "$work/retrieval/native" -j"$jobs" "CC=${CC:-cc}" \
    "CFLAGS=-std=c11 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow $flags" "LDLIBS=$link -lm" test
make -C "$work/retrieval/lowlevel" -j"$jobs" "CC=${CC:-cc}" \
    "CFLAGS=-std=c11 -Wall -Wextra -fPIC $flags" "LDFLAGS=$link" test test-adapter test-json

cp -R "$root/lang/src" "$root/lang/examples" "$work/lang/"
cp "$root/lang/Makefile" "$root/lang/Makefile.tensor" "$work/lang/"
cp "$root/lang/tests/"*.c "$root/lang/tests/native_cli_test.sh" "$work/lang/tests/"
cd "$work/lang"
units='tests/lexer_test tests/lexer_recovery_test tests/morph_test tests/parser_test tests/check_test tests/eval_test tests/depth_test'
make -j"$jobs" "HOST_CFLAGS=-std=c11 -Wall -Wextra -Wpedantic -Werror $flags" \
    "HOST_LDFLAGS=$link" niyahrun niyahc tests/native_result_probe $units
for unit in $units; do "./$unit"; done
test "$(./niyahrun "$root/tests/recursive-assignment.niy")" = RESULT=80
NIYAH_PIE=0 sh tests/native_cli_test.sh
NIYAH_PIE=1 sh tests/native_cli_test.sh
printf '%s\n' 'Native memory checks passed'
