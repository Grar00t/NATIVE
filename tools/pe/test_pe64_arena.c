#include "pe64_arena.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void w64(uint8_t *p, uint64_t v) { w32(p, (uint32_t)v); w32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t r64(const uint8_t *p) {
    uint64_t v = 0;
    for (size_t b = 0; b < 8u; ++b) v |= ((uint64_t)p[b] << (b * 8u));
    return v;
}

int main(void) {
    static uint8_t raw_pe[2048];
    static uint8_t arena_buf[32768];
    memset(raw_pe, 0, sizeof(raw_pe));

    /* Optional header = 112 + 16 DataDirectories (128 bytes) = 240 bytes */
    const uint32_t lfanew = 0x80u;
    const uint16_t opt_sz = 240u;
    w16(raw_pe + 0, 0x5A4Du);
    w32(raw_pe + 60, lfanew);
    w32(raw_pe + lfanew, 0x4550u);
    w16(raw_pe + lfanew + 4 + 2, 2u);      /* 2 sections: .text & .rdata */
    w16(raw_pe + lfanew + 4 + 16, opt_sz);

    uint8_t *opt = raw_pe + lfanew + 24;
    w16(opt + 0, 0x020Bu);
    w32(opt + 16, 0x1000u);
    w64(opt + 24, 0x140000000ULL);
    w32(opt + 32, 0x1000u);
    w32(opt + 36, 0x200u);
    w32(opt + 56, 0x3000u);
    w32(opt + 60, 0x400u);
    w32(opt + 108, 16u);                   /* NumberOfRvaAndSizes */

    /* DataDirectory[1] = Import (RVA 0x2000, size 40), [5] = BaseReloc (RVA 0x2100, size 12) */
    w32(opt + 112 + 1 * 8, 0x2000u);
    w32(opt + 112 + 1 * 8 + 4, 40u);
    w32(opt + 112 + 5 * 8, 0x2100u);
    w32(opt + 112 + 5 * 8 + 4, 12u);

    /* Section 0: .text @ RVA 0x1000, raw 0x400 */
    uint8_t *sec0 = opt + opt_sz;
    memcpy(sec0, ".text\0\0\0", 8);
    w32(sec0 + 8, 16u);  w32(sec0 + 12, 0x1000u);
    w32(sec0 + 16, 16u); w32(sec0 + 20, 0x400u);
    w64(raw_pe + 0x400, 0x140001050ULL);   /* مؤشر مطلق يحتاج Relocation */

    /* Section 1: .rdata @ RVA 0x2000, raw 0x600 */
    uint8_t *sec1 = sec0 + 40;
    memcpy(sec1, ".rdata\0\0", 8);
    w32(sec1 + 8, 0x200u);  w32(sec1 + 12, 0x2000u);
    w32(sec1 + 16, 0x200u); w32(sec1 + 20, 0x600u);

    /* Import Descriptor @ RVA 0x2000 (raw 0x600) -> KERNEL32.dll -> ExitProcess */
    w32(raw_pe + 0x600 + 0,  0x2030u);     /* OriginalFirstThunk */
    w32(raw_pe + 0x600 + 12, 0x2050u);     /* Name RVA */
    w32(raw_pe + 0x600 + 16, 0x2040u);     /* FirstThunk (IAT) */
    w64(raw_pe + 0x630, 0x2060u);          /* Hint/Name RVA */
    memcpy(raw_pe + 0x650, "KERNEL32.dll", 13);
    memcpy(raw_pe + 0x662, "ExitProcess", 12);

    /* Base Relocation Block @ RVA 0x2100 (raw 0x700): Page 0x1000, DIR64 @ offset 0 */
    w32(raw_pe + 0x700, 0x1000u);
    w32(raw_pe + 0x704, 12u);
    w16(raw_pe + 0x708, (uint16_t)((10u << 12) | 0u));

    pe64_arena_t arena;
    pe64_image_t img;
    assert(pe64_arena_init(&arena, arena_buf, sizeof(arena_buf)) == PE64_OK);
    assert(pe64_map_image(raw_pe, sizeof(raw_pe), &arena, &img) == PE64_OK);
    assert(((uintptr_t)img.mapped_image % 64u) == 0);

    /* اختبار Relocation إلى عنوان 0x200000000 */
    assert(pe64_apply_relocations(&img, 0x200000000ULL) == PE64_OK);
    assert(r64(img.mapped_image + 0x1000u) == 0x200001050ULL);

    /* اختبار ربط IAT لدالة ExitProcess فقط */
    pe64_import_binding_t binds[] = {
        { "kernel32.dll", "ExitProcess", 0xCAFEBABE12345678ULL }
    };
    assert(pe64_bind_imports(&img, binds, 1u) == PE64_OK);
    assert(r64(img.mapped_image + 0x2040u) == 0xCAFEBABE12345678ULL);

    /* إعادة تهيئة الـ Arena واختبار رفض تجاوز الحدود */
    assert(pe64_arena_init(&arena, arena_buf, sizeof(arena_buf)) == PE64_OK);
    w32(sec0 + 20, 0x900u);
    assert(pe64_map_image(raw_pe, sizeof(raw_pe), &arena, &img) == PE64_ERR_BOUNDS);

    printf("test_pe64_arena: ALL CHECKS PASSED (map + reloc + IAT + bounds)\n");
    return 0;
}
