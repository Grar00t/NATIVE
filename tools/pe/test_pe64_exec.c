#define _POSIX_C_SOURCE 200809L
#include "pe64_win32_abi.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void w64(uint8_t *p, uint64_t v) { w32(p, (uint32_t)v); w32(p + 4, (uint32_t)(v >> 32)); }

int main(void) {
    static uint8_t raw_pe[4096];
    static uint8_t arena_buf[65536] __attribute__((aligned(4096)));
    memset(raw_pe, 0, sizeof(raw_pe));

    const uint32_t lfanew = 0x80u;
    const uint16_t opt_sz = 240u;
    w16(raw_pe + 0, 0x5A4Du);
    w32(raw_pe + 60, lfanew);
    w32(raw_pe + lfanew, 0x4550u);
    w16(raw_pe + lfanew + 4 + 2, 2u);
    w16(raw_pe + lfanew + 4 + 16, opt_sz);

    uint8_t *opt = raw_pe + lfanew + 24;
    w16(opt + 0, 0x020Bu);
    w32(opt + 16, 0x1000u);
    w64(opt + 24, 0x140000000ULL);
    w32(opt + 32, 0x1000u);
    w32(opt + 36, 0x200u);
    w32(opt + 56, 0x3000u);
    w32(opt + 60, 0x400u);
    w32(opt + 108, 16u);

    /* Import Directory @ RVA 0x2000 (size 40 = 2 descriptors * 20 bytes) */
    w32(opt + 112 + 1 * 8, 0x2000u);
    w32(opt + 112 + 1 * 8 + 4, 40u);

    /* .text @ RVA 0x1000, raw 0x400 */
    uint8_t *sec0 = opt + opt_sz;
    memcpy(sec0, ".text\0\0\0", 8);
    w32(sec0 + 8, 0x100u);  w32(sec0 + 12, 0x1000u);
    w32(sec0 + 16, 0x100u); w32(sec0 + 20, 0x400u);

    /* .rdata @ RVA 0x2000, raw 0x600 (الفارق RVA - RAW = 0x1A00) */
    uint8_t *sec1 = sec0 + 40;
    memcpy(sec1, ".rdata\0\0", 8);
    w32(sec1 + 8, 0x200u);  w32(sec1 + 12, 0x2000u);
    w32(sec1 + 16, 0x200u); w32(sec1 + 20, 0x600u);

    /* خريطة .rdata غير متداخلة:
       0x2000..0x2027 (raw 0x600..0x627): Descriptor[0] + Descriptor[1] (NULL)
       0x2030..0x204F (raw 0x630..0x64F): OriginalFirstThunk (4 * 8 bytes)
       0x2050..0x206F (raw 0x650..0x66F): FirstThunk / IAT (4 * 8 bytes)
       0x2070 (raw 0x670): "kernel32.dll\0"
       0x2080 (raw 0x680): Hint + "GetStdHandle\0"
       0x2090 (raw 0x690): Hint + "WriteFile\0"
       0x20A0 (raw 0x6A0): Hint + "ExitProcess\0"
       0x2100 (raw 0x700): "PE64_ARENA_OK\n" */
    w32(raw_pe + 0x600 + 0,  0x2030u);
    w32(raw_pe + 0x600 + 12, 0x2070u);
    w32(raw_pe + 0x600 + 16, 0x2050u);

    w64(raw_pe + 0x630, 0x2080u);
    w64(raw_pe + 0x638, 0x2090u);
    w64(raw_pe + 0x640, 0x20A0u);

    memcpy(raw_pe + 0x670, "kernel32.dll", 13);
    memcpy(raw_pe + 0x682, "GetStdHandle", 13);
    memcpy(raw_pe + 0x692, "WriteFile", 10);
    memcpy(raw_pe + 0x6A2, "ExitProcess", 12);
    memcpy(raw_pe + 0x700, "PE64_ARENA_OK\n", 14);

    /* كود آلة x86-64 مع IAT عند 0x2050 (GetStdHandle), 0x2058 (WriteFile), 0x2060 (ExitProcess):
       0x1009: call [rip + 0x1041] -> 0x100F + 0x1041 = 0x2050
       0x1012: lea  rdx, [rip + 0x10E7] -> 0x1019 + 0x10E7 = 0x2100
       0x102D: call [rip + 0x1025] -> 0x1033 + 0x1025 = 0x2058
       0x1035: call [rip + 0x1025] -> 0x103B + 0x1025 = 0x2060 */
    const uint8_t code[] = {
        0x48, 0x83, 0xEC, 0x38,
        0xB9, 0xF5, 0xFF, 0xFF, 0xFF,
        0xFF, 0x15, 0x41, 0x10, 0x00, 0x00,
        0x48, 0x89, 0xC1,
        0x48, 0x8D, 0x15, 0xE7, 0x10, 0x00, 0x00,
        0x41, 0xB8, 0x0E, 0x00, 0x00, 0x00,
        0x4C, 0x8D, 0x4C, 0x24, 0x28,
        0x48, 0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0x15, 0x25, 0x10, 0x00, 0x00,
        0x31, 0xC9,
        0xFF, 0x15, 0x25, 0x10, 0x00, 0x00
    };
    memcpy(raw_pe + 0x400, code, sizeof(code));

    pe64_arena_t arena;
    pe64_image_t img;
    pe64_runtime_env_t env;

    assert(pe64_arena_init(&arena, arena_buf, sizeof(arena_buf)) == PE64_OK);
    assert(pe64_map_image(raw_pe, sizeof(raw_pe), &arena, &img) == PE64_OK);
    assert(pe64_prepare_console_runtime(&img, &arena, &env) == PE64_OK);

    int pipefd[2];
    assert(pipe(pipefd) == 0);

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        pe64_execute_entrypoint(&img, &env);
        _exit(99);
    }

    close(pipefd[1]);
    char out_buf[32] = {0};
    ssize_t n = read(pipefd[0], out_buf, sizeof(out_buf) - 1);
    close(pipefd[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(n == 14 && strcmp(out_buf, "PE64_ARENA_OK\n") == 0);

    printf("test_pe64_exec: PASSED (executed PE64 machine code -> 'PE64_ARENA_OK')\n");
    return 0;
}
