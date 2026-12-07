#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
cc=${CC:-cc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
"$cc" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-pie -mno-red-zone \
    -nostdlib -static -no-pie \
    -Wl,-e,_start,--build-id=none,-z,noexecstack \
    -o "$tmp/softmax-causal-tail" \
    tests/softmax_causal_tail.c tests/softmax_causal_tail_start.s src/attn_softmax.s
"$tmp/softmax-causal-tail"
