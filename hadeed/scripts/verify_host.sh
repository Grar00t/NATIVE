#!/usr/bin/env bash
# Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
# Host verification and AFL++ fuzzing harness script for Hadeed.
# Usage:
#   scripts/verify_host.sh            # build & run desktop/compat checks + build fuzzers
#   scripts/verify_host.sh --goldens  # also run desktop-check with HADEED_PRINT_GOLDENS=1
#   scripts/verify_host.sh --fuzz     # run short 60s AFL++ fuzzing sessions on host
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

DO_GOLDENS=0
DO_FUZZ=0
for arg in "$@"; do
    case "$arg" in
        --goldens) DO_GOLDENS=1 ;;
        --fuzz)    DO_FUZZ=1 ;;
        *)         echo "unknown flag: $arg" >&2; exit 2 ;;
    esac
done

AFL="${AFL_DIR:-/workspace/build-cache/AFLplusplus}"
QEMU="${QEMU:-qemu-system-x86_64}"
WORKDIR="${TMPDIR:-/tmp}/hadeed-verify"
mkdir -p "$WORKDIR"

echo "=== [1/4] Desktop build & unit tests ==="
make -f desktop/Makefile
make -f desktop/Makefile app-test wm-test fat32-write-test

if [ "$DO_GOLDENS" -eq 1 ]; then
    echo "=== [1b] Printing desktop golden hashes (HADEED_PRINT_GOLDENS=1) ==="
    HADEED_PRINT_GOLDENS=1 make -f desktop/Makefile check || true
fi

echo "=== [1c] Desktop full check (including QEMU pixel/golden checks) ==="
make -f desktop/Makefile check

if command -v "$QEMU" >/dev/null 2>&1; then
    echo "=== [1d] VirtIO-GPU + modern VirtIO-NET smoke boot (12s) ==="
    timeout -k 2 12 "$QEMU" \
        -machine pc,accel=tcg -m 512M -boot c \
        -drive file=build/desktop/hadeed-desktop.img,format=raw,if=ide,index=0,media=disk,snapshot=on \
        -drive file=build/desktop/fat32-d.img,format=raw,if=ide,index=1,media=disk,snapshot=on \
        -device virtio-gpu-pci \
        -device virtio-net-pci,disable-legacy=on,netdev=u0 \
        -netdev user,id=u0 \
        -display none -serial none -monitor none -debugcon stdio \
        -global isa-debugcon.iobase=0xe9 -no-reboot </dev/null \
        > "$WORKDIR/virtio_boot.log" 2>&1 || true
    grep -E 'VIRTIO_GPU|DISPLAY_BACKEND|NET_UP|APIC_MAPPED|DISK_D' "$WORKDIR/virtio_boot.log" || true
fi

echo "=== [2/4] Compat loader & Win32 tests ==="
make -C compat test-p1
make -C compat sanitize
make -C compat test-win32-extra

if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    echo "=== [3/4] Building real PE64 Win32 smoke apps with x86_64-w64-mingw32-gcc ==="
    cat > "$WORKDIR/smoke_io.c" <<'EOF'
#include <windows.h>
int main(void) {
    HANDLE h = CreateFileA("D:\\SMOKE.TXT", GENERIC_WRITE | GENERIC_READ, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 1;
    DWORD w = 0;
    WriteFile(h, "HADEED_OK\n", 10, &w, NULL);
    CloseHandle(h);
    if (!MoveFileA("D:\\SMOKE.TXT", "D:\\SMOKE2.TXT")) return 2;
    if (!CreateDirectoryA("D:\\SMKDIR", NULL)) return 3;
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA("D:\\*", &fd);
    if (fh == INVALID_HANDLE_VALUE) return 4;
    FindClose(fh);
    if (!RemoveDirectoryA("D:\\SMKDIR")) return 5;
    if (!DeleteFileA("D:\\SMOKE2.TXT")) return 6;
    return 0;
}
EOF
    cat > "$WORKDIR/smoke_net.c" <<'EOF'
#include <winsock2.h>
#include <ws2tcpip.h>
int main(void) {
    WSADATA d;
    if (WSAStartup(MAKEWORD(2, 2), &d) != 0) return 1;
    if (htons(0x1234) != 0x3412) return 2;
    if (inet_addr("10.0.2.2") == INADDR_NONE) return 3;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) closesocket(s);
    WSACleanup();
    return 0;
}
EOF
    x86_64-w64-mingw32-gcc -O2 -Wall -Wextra "$WORKDIR/smoke_io.c" -o "$WORKDIR/smoke_io.exe"
    x86_64-w64-mingw32-gcc -O2 -Wall -Wextra "$WORKDIR/smoke_net.c" -lws2_32 -o "$WORKDIR/smoke_net.exe"
    echo "Built $WORKDIR/smoke_io.exe and $WORKDIR/smoke_net.exe"
else
    echo "=== [3/4] Skipping mingw32 PE64 smoke apps (x86_64-w64-mingw32-gcc not found) ==="
fi

echo "=== [4/4] Building AFL++ fuzz harnesses (fat32.c & pe_loader.c) ==="
cat > "$WORKDIR/fuzz_fat32.c" <<'EOF'
#include "fat32.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const uint8_t *buf; uint64_t sectors; } mem_disk_t;
static int mem_read(void *ctx, uint64_t lba, uint8_t *out) {
    const mem_disk_t *d = (const mem_disk_t *)ctx;
    if (lba >= d->sectors) return -1;
    memcpy(out, d->buf + lba * FAT32_SECTOR_SIZE, FAT32_SECTOR_SIZE);
    return 0;
}
static int sink_cb(const struct fat32_dirent *e, void *u) { (void)e; (void)u; return 0; }

int main(int argc, char **argv) {
    if (argc < 2) return 0;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024 * 1024) { fclose(f); return 0; }
    uint8_t *data = (uint8_t *)malloc((size_t)sz);
    if (!data) { fclose(f); return 0; }
    size_t got = fread(data, 1, (size_t)sz, f);
    fclose(f);
    mem_disk_t disk = { data, got / FAT32_SECTOR_SIZE };
    struct fat32_fs fs;
    if (fat32_mount(&fs, mem_read, &disk, disk.sectors) == FAT32_OK) {
        (void)fat32_list_dir(&fs, "/", sink_cb, NULL);
        uint8_t tmp[4096];
        size_t n = 0;
        (void)fat32_read_file(&fs, "/HELLO.TXT", tmp, sizeof(tmp), &n);
    }
    free(data);
    return 0;
}
EOF

cat > "$WORKDIR/fuzz_pe.c" <<'EOF'
#include "mem_pool.h"
#include "pe_loader.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint8_t g_pool_mem[16U * 1024U * 1024U];
static void *reject_import(void *ctx, const char *dll, const char *name,
                           uint16_t hint, uint64_t ord, int *error) {
    (void)ctx; (void)dll; (void)name; (void)hint; (void)ord;
    if (error) *error = ERR_IMPORT_UNRESOLVED;
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 2) return 0;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) { fclose(f); return 0; }
    uint8_t *data = (uint8_t *)malloc((size_t)sz);
    if (!data) { fclose(f); return 0; }
    size_t got = fread(data, 1, (size_t)sz, f);
    fclose(f);
    mem_pool_t pool;
    pe_loaded_image_t img;
    if (mem_pool_init(&pool, g_pool_mem, sizeof(g_pool_mem)) == ERR_OK) {
        (void)pe_load_image(data, got, &pool, reject_import, NULL, &img);
    }
    free(data);
    return 0;
}
EOF

if [ -x "$AFL/afl-clang-fast" ]; then
    "$AFL/afl-clang-fast" -std=c11 -O1 -g -fsanitize=address,undefined \
        -fno-sanitize-recover=all -Ikernel "$WORKDIR/fuzz_fat32.c" kernel/fat32.c \
        -o "$WORKDIR/fuzz_fat32"
    "$AFL/afl-clang-fast" -std=c11 -O1 -g -fsanitize=address,undefined \
        -fno-sanitize-recover=all -Icompat "$WORKDIR/fuzz_pe.c" compat/pe_loader.c \
        compat/pe_page_permissions.c compat/mem_pool.c \
        -o "$WORKDIR/fuzz_pe"
    echo "Built AFL++ harnesses: $WORKDIR/fuzz_fat32 and $WORKDIR/fuzz_pe"
    if [ "$DO_FUZZ" -eq 1 ]; then
        mkdir -p "$WORKDIR/fat32_in" "$WORKDIR/fat32_out" "$WORKDIR/pe_in" "$WORKDIR/pe_out"
        cp build/desktop/fat32-d.img "$WORKDIR/fat32_in/seed.img"
        cp build/compat/test_cli.exe build/compat/test_gui.exe "$WORKDIR/pe_in/"
        timeout 60 "$AFL/afl-fuzz" -i "$WORKDIR/fat32_in" -o "$WORKDIR/fat32_out" -m none -- "$WORKDIR/fuzz_fat32" @@ || true
        timeout 60 "$AFL/afl-fuzz" -i "$WORKDIR/pe_in" -o "$WORKDIR/pe_out" -m none -- "$WORKDIR/fuzz_pe" @@ || true
    fi
else
    echo "AFL++ not found at $AFL; skipped fuzz harness compilation."
fi
