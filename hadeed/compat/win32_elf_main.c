/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include <stddef.h>
#include <stdint.h>

typedef void (*win32_log_fn)(const char *s);

extern const uint8_t win32_fixture_cli[];
extern const uint8_t win32_fixture_cli_end[];
extern const uint8_t win32_fixture_gui[];
extern const uint8_t win32_fixture_gui_end[];
extern const uint8_t win32_fixture_trap[];
extern const uint8_t win32_fixture_trap_end[];

extern int compat_win32_self_test(
    const uint8_t *cli_pe, size_t cli_sz,
    const uint8_t *gui_pe, size_t gui_sz,
    const uint8_t *trap_pe, size_t trap_sz,
    int sse_enabled,
    win32_log_fn log_fn,
    uint64_t *out_fb_hash,
    size_t *out_fb_non_bg
);

int win32_elf_self_test(win32_log_fn log_fn) {
    uint64_t fb_hash = 0ULL;
    size_t non_bg = 0U;
    const size_t cli_sz = (size_t)(win32_fixture_cli_end - win32_fixture_cli);
    const size_t gui_sz = (size_t)(win32_fixture_gui_end - win32_fixture_gui);
    const size_t trap_sz = (size_t)(win32_fixture_trap_end - win32_fixture_trap);
    const int rc = compat_win32_self_test(
        win32_fixture_cli, cli_sz,
        win32_fixture_gui, gui_sz,
        win32_fixture_trap, trap_sz,
        0, log_fn, &fb_hash, &non_bg);
    if (rc != 0 && log_fn != NULL) {
        log_fn("WIN32_ELF_SELF_TEST=FAIL\n");
    }
    return rc;
}
