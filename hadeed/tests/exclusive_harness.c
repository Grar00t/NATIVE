/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/*
 * Deterministic harness for the native object pool, UAX #9 LTR isolation
 * and olive.c -> VBE pixel conversion. Freestanding builds write to the
 * QEMU ISA debug console (port 0xe9). Building with
 * -DHADEED_HARNESS_HOSTED and linking kernel/native_object.c gives a host
 * executable that prints the same lines and exits with the failure count.
 * Building with -DHADEED_HARNESS_COMPAT (the desktop kernel does) adds the
 * PE32+ loader self-test and the SysV -> Microsoft x64 trampoline checks,
 * which need compat/ linked in.
 */
#include "bidi_isolate.h"
#include "native_object.h"
#include "olive_vbe_bridge.h"

#ifdef HADEED_HARNESS_HOSTED
#include <stdio.h>
static void harness_putc(char c)
{
    putchar((unsigned char)c);
}
#else
#define HARNESS_DEBUG_PORT 0xe9U
static void harness_putc(char c)
{
    __asm__ volatile("outb %0, %1"
                     :
                     : "a"((uint8_t)c), "Nd"((uint16_t)HARNESS_DEBUG_PORT));
}
#endif

static uint32_t g_harness_failures;

static void harness_puts(const char *s)
{
    while (*s)
        harness_putc(*s++);
}

static void harness_check(bool ok, const char *name)
{
    harness_puts(ok ? "[HARNESS PASS] " : "[HARNESS FAIL] ");
    harness_puts(name);
    harness_putc('\n');
    if (!ok)
        ++g_harness_failures;
}

static bool bytes_equal(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static void test_object_pool(void)
{
    native_object_system_init();
    harness_check(native_object_live_count() == 0U, "OBJECT_INIT_EMPTY");

    native_object_t *file = native_object_alloc(NATIVE_OBJ_KIND_FILE, "KERNEL.BIN");
    harness_check(file && file->id != 0U && file->kind == NATIVE_OBJ_KIND_FILE &&
                      bytes_equal(file->name, "KERNEL.BIN", 11U),
                  "OBJECT_ALLOC_FILE");
    if (!file)
        return;
    file->attr.file.size_bytes = 229376U;
    file->attr.file.drive_letter = 'C';
    const uint32_t file_id = file->id;

    native_object_t *found = native_object_get_by_id(file_id);
    harness_check(found == file && found->attr.file.size_bytes == 229376U &&
                      found->attr.file.drive_letter == 'C',
                  "OBJECT_GET_BY_ID");

    native_object_t *nic = native_object_alloc(NATIVE_OBJ_KIND_NET_ADAPTER, "adapter0");
    harness_check(nic && nic != file && nic->id != file_id &&
                      native_object_live_count() == 2U,
                  "OBJECT_ALLOC_SECOND");

    harness_check(native_object_alloc(NATIVE_OBJ_KIND_FREE, "x") == NULL &&
                      native_object_alloc(NATIVE_OBJ_KIND_COUNT, "x") == NULL,
                  "OBJECT_REJECT_BAD_KIND");

    harness_check(native_object_free(file) && !native_object_free(file) &&
                      native_object_get_by_id(file_id) == NULL,
                  "OBJECT_FREE_INVALIDATES_ID");

    native_object_t *reused = native_object_alloc(NATIVE_OBJ_KIND_WINDOW, "shell");
    harness_check(reused == file && reused->id != file_id &&
                      native_object_get_by_id(file_id) == NULL &&
                      reused->attr.window.width == 0,
                  "OBJECT_SLOT_REUSE_NEW_GENERATION");

    harness_check(native_object_get_by_id(0U) == NULL &&
                      native_object_get_by_id(NATIVE_OBJ_POOL_SIZE + 1U) == NULL,
                  "OBJECT_GET_REJECTS_BAD_ID");

    uint32_t filled = native_object_live_count();
    while (native_object_alloc(NATIVE_OBJ_KIND_DEVICE, "dev"))
        ++filled;
    harness_check(filled == NATIVE_OBJ_POOL_SIZE &&
                      native_object_live_count() == NATIVE_OBJ_POOL_SIZE,
                  "OBJECT_POOL_EXHAUSTION");

    char long_name[NATIVE_OBJ_NAME_MAX + 16U];
    for (size_t i = 0; i < sizeof long_name - 1U; ++i)
        long_name[i] = 'A';
    long_name[sizeof long_name - 1U] = '\0';
    native_object_system_init();
    native_object_t *trunc = native_object_alloc(NATIVE_OBJ_KIND_ERROR, long_name);
    harness_check(trunc && trunc->name[NATIVE_OBJ_NAME_MAX - 1U] == '\0' &&
                      trunc->name[NATIVE_OBJ_NAME_MAX - 2U] == 'A',
                  "OBJECT_NAME_TRUNCATED");
}

static void test_bidi_isolation(void)
{
    static const char expect_drive[] = UTF8_LRI "C:\\" UTF8_PDI;
    char buf[32];
    size_t n = bidi_isolate_ltr_token("C:\\", buf, sizeof buf);
    harness_check(n == sizeof expect_drive - 1U &&
                      bytes_equal(buf, expect_drive, sizeof expect_drive),
                  "BIDI_LTR_DRIVE");

    static const char expect_hex[] = UTF8_LTR_LITERAL("0x5A4D");
    n = bidi_isolate_ltr_token("0x5A4D", buf, sizeof buf);
    harness_check(n == 12U && bytes_equal(buf, expect_hex, sizeof expect_hex),
                  "BIDI_LTR_HEX");

    n = bidi_isolate_ltr_token("HADEED:\\>", buf, sizeof buf);
    harness_check(n == 15U && buf[0] == '\xE2' && buf[1] == '\x81' &&
                      buf[2] == '\xA6' && buf[12] == '\xE2' &&
                      buf[13] == '\x81' && buf[14] == '\xA9' && buf[15] == '\0',
                  "BIDI_LTR_PROMPT");

    char exact[11];
    n = bidi_isolate_ltr_token("MiB", exact, sizeof exact);
    harness_check(n == 9U && exact[9] == '\0', "BIDI_LTR_EXACT_FIT");

    char small[9];
    small[0] = 'Z';
    n = bidi_isolate_ltr_token("KERNEL.BIN", small, sizeof small);
    harness_check(n == 0U && small[0] == '\0', "BIDI_LTR_REJECT_OVERFLOW");

    n = bidi_isolate_ltr_token("", buf, sizeof buf);
    harness_check(n == 6U && bytes_equal(buf, UTF8_LRI UTF8_PDI, 7U),
                  "BIDI_LTR_EMPTY");

    harness_check(bidi_isolate_ltr_token(NULL, buf, sizeof buf) == 0U &&
                      buf[0] == '\0' &&
                      bidi_isolate_ltr_token("x", NULL, 8U) == 0U,
                  "BIDI_LTR_NULL_ARGS");
}

static void test_pixel_bridge(void)
{
    harness_check(olive_abgr_to_vbe_xrgb(0xFF112233U) == 0x00332211U,
                  "PIXEL_ABGR_TO_XRGB");
    harness_check(olive_abgr_to_vbe_xrgb(0xFF0000FFU) == 0x00FF0000U &&
                      olive_abgr_to_vbe_xrgb(0xFFFF0000U) == 0x000000FFU &&
                      olive_abgr_to_vbe_xrgb(0x8000FF00U) == 0x0000FF00U,
                  "PIXEL_PRIMARIES_KEEP_COLOUR");

    enum { CW = 4, CH = 3, CS = 5, FW = 6, FH = 4, FS = 8 };
    uint32_t canvas[CS * CH];
    uint32_t fb[FS * FH];
    for (uint32_t i = 0; i < CS * CH; ++i)
        canvas[i] = 0xFF000000U | (i + 1U);
    for (uint32_t i = 0; i < FS * FH; ++i)
        fb[i] = 0xDEADBEEFU;

    uint32_t w = blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb,
                                                      FW, FH, FS, 1, 1);
    harness_check(w == CW * CH && fb[1 * FS + 1] == (1U << 16) &&
                      fb[3 * FS + 4] == ((uint32_t)(2 * CS + 3 + 1) << 16) &&
                      fb[0] == 0xDEADBEEFU && fb[1 * FS + 5] == 0xDEADBEEFU,
                  "BLIT_PLACED");

    for (uint32_t i = 0; i < FS * FH; ++i)
        fb[i] = 0xDEADBEEFU;
    w = blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb, FW, FH,
                                             FS, 4, -1);
    harness_check(w == 2U * 2U && fb[0 * FS + 4] == ((uint32_t)(CS + 1) << 16) &&
                      fb[1 * FS + 5] == ((uint32_t)(2 * CS + 2) << 16) &&
                      fb[0 * FS + 6] == 0xDEADBEEFU && fb[2 * FS + 4] == 0xDEADBEEFU,
                  "BLIT_CLIPPED");

    harness_check(blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb,
                                                       FW, FH, FS, FW, 0) == 0U &&
                      blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb,
                                                           FW, FH, FS, -CW, 0) == 0U &&
                      blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CW - 1U,
                                                           fb, FW, FH, FS, 0, 0) == 0U &&
                      blit_olive_canvas_to_vbe_framebuffer(NULL, CW, CH, CS, fb,
                                                           FW, FH, FS, 0, 0) == 0U,
                  "BLIT_REJECTS_OFFSCREEN_AND_BAD_ARGS");
}

#ifdef HADEED_HARNESS_COMPAT
#include "win32_abi.h"

extern int compat_self_test(void (*log_fn)(const char *));

/*
 * Microsoft x64 guest functions for win32_call_guest. harness_guest_args
 * packs the low byte of RCX, RDX, R8 and R9 into RAX. harness_guest_frame
 * spills all four arguments into the caller-provided 32-byte shadow space,
 * as a real MS x64 callee may, then returns the caller's RSP at the CALL.
 */
__asm__(".text\n"
        ".p2align 4\n"
        "harness_guest_args:\n"
        "    movzbl %cl, %eax\n"
        "    movzbl %dl, %edx\n"
        "    shll $8, %edx\n"
        "    orl %edx, %eax\n"
        "    movzbl %r8b, %r8d\n"
        "    shll $16, %r8d\n"
        "    orl %r8d, %eax\n"
        "    movzbl %r9b, %r9d\n"
        "    shll $24, %r9d\n"
        "    orl %r9d, %eax\n"
        "    ret\n"
        ".p2align 4\n"
        "harness_guest_frame:\n"
        "    movq %rcx, 8(%rsp)\n"
        "    movq %rdx, 16(%rsp)\n"
        "    movq %r8, 24(%rsp)\n"
        "    movq %r9, 32(%rsp)\n"
        "    leaq 8(%rsp), %rax\n"
        "    ret\n");

extern char harness_guest_args[];
extern char harness_guest_frame[];

static void harness_quiet_log(const char *s)
{
    (void)s;
}

static void test_win32_bridge(void)
{
    harness_check(compat_self_test(harness_quiet_log) == 0,
                  "PE32PLUS_LOADER_SELF_TEST");

    const uint64_t packed =
        win32_call_guest(harness_guest_args, 0x11U, 0x22U, 0x33U, 0x44U);
    harness_check(packed == 0x44332211U, "TRAMPOLINE_MS_X64_ARG_ORDER");

    volatile uint64_t canary_a = 0xC0FFEE0011223344ULL;
    const uint64_t rsp_at_call =
        win32_call_guest(harness_guest_frame, 1U, 2U, 3U, 4U);
    volatile uint64_t canary_b = 0x5566778899AABBCCULL;
    harness_check((rsp_at_call & 15U) == 0U &&
                      canary_a == 0xC0FFEE0011223344ULL &&
                      canary_b == 0x5566778899AABBCCULL,
                  "TRAMPOLINE_ALIGN_AND_SHADOW_SPACE");
}
#endif

uint32_t run_baremetal_exclusive_harness(void)
{
    g_harness_failures = 0U;
    harness_puts("HADEED EXCLUSIVE HARNESS BEGIN\n");
    test_object_pool();
    test_bidi_isolation();
    test_pixel_bridge();
#ifdef HADEED_HARNESS_COMPAT
    test_win32_bridge();
#endif
    harness_puts(g_harness_failures ? "HADEED EXCLUSIVE HARNESS FAILED\n"
                                    : "HADEED EXCLUSIVE HARNESS OK\n");
    return g_harness_failures;
}

#ifdef HADEED_HARNESS_HOSTED
int main(void)
{
    return (int)run_baremetal_exclusive_harness();
}
#endif
