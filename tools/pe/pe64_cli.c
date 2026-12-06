#define _POSIX_C_SOURCE 200809L
#include "pe64_win32_abi.h"
#include <stdio.h>
#include <stdlib.h>

#define MAX_PE_FILE_BYTES (16u * 1024u * 1024u)
#define ARENA_TOTAL_BYTES (32u * 1024u * 1024u)

static uint8_t g_raw_buf[MAX_PE_FILE_BYTES];
static uint8_t g_arena_buf[ARENA_TOTAL_BYTES] __attribute__((aligned(4096)));

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <binary.exe>\n", argv[0]);
        return 1;
    }

    FILE *fp = fopen(argv[1], "rb");
    if (!fp) {
        perror("fopen");
        return 1;
    }

    size_t raw_len = fread(g_raw_buf, 1u, sizeof(g_raw_buf), fp);
    int extra = fgetc(fp);
    fclose(fp);

    if (raw_len == 0 || extra != EOF) {
        fprintf(stderr, "error: invalid or oversized PE64 image (>16MB)\n");
        return 1;
    }

    pe64_arena_t arena;
    pe64_image_t img;
    pe64_runtime_env_t env;

    if (pe64_arena_init(&arena, g_arena_buf, sizeof(g_arena_buf)) != PE64_OK) {
        fprintf(stderr, "error: arena init failed\n");
        return 2;
    }

    pe64_status_t st = pe64_map_image(g_raw_buf, raw_len, &arena, &img);
    if (st != PE64_OK) {
        fprintf(stderr, "error: pe64_map_image failed (code=%d)\n", (int)st);
        return 3;
    }

    st = pe64_prepare_console_runtime(&img, &arena, &env);
    if (st != PE64_OK) {
        fprintf(stderr, "error: pe64_prepare_console_runtime failed (code=%d)\n", (int)st);
        return 4;
    }

    return pe64_execute_entrypoint(&img, &env);
}
