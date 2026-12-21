/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * BOOTX64.EFI: boots the Hadeed desktop kernel from UEFI firmware. It gives
 * the kernel the machine state desktop/stage1.asm gives it under a BIOS:
 *
 *   0x5000  E820 count and entry size; 24-byte entries from 0x5010
 *   0x6600  framebuffer: u32 physical, u16 pitch, width, height (1024x768x32)
 *   0x6700  BOOT_INFO_UEFI (kernel/boot_info.h): the kernel then uses the
 *           machine's own disks instead of the QEMU test layout
 *   0x6800  a GDT with long mode code at 0x18 and data at 0x20
 *   0x8000  the last jump (handoff.S), identity-mapped in both page tables
 *   0x9000  PML4, PDPT and PD identity-mapping 0..1 GiB with 2 MiB pages
 *   0x70000 the kernel's boot stack, below 0x80000
 *   1 MiB   kernel.bin, embedded in this file; the kernel clears its own BSS
 *
 * All of these lie in the ranges in kernel_ranges, which the firmware must
 * report as memory it gives back at ExitBootServices. Before writing them,
 * finish() leaves the firmware's page tables, which may lie in those ranges,
 * for an identity map of all RAM in pages allocated outside them; this
 * image, that map and the stack used after ExitBootServices never overlap
 * the ranges. */
#include "uefi.h"
#include "../../kernel/boot_info.h"

#define E820_INFO 0x5000ULL
#define E820_ENTRIES 0x5010ULL
#define E820_ENTRY_SIZE 24U
#define E820_MAX 128U
#define E820_USABLE 1U
#define E820_RESERVED 2U
#define E820_ACPI 3U
#define E820_NVS 4U
#define E820_UNUSABLE 5U
#define VIDEO_HANDOFF 0x6600ULL
#define GDT_ADDRESS 0x6800ULL
#define GDT_DESCRIPTOR (GDT_ADDRESS + 0x40ULL)
#define TRAMPOLINE 0x8000ULL
#define TRAMPOLINE_MAX 0x1000ULL
#define PML4_ADDRESS 0x9000ULL
#define PDPT_ADDRESS 0xA000ULL
#define PD_ADDRESS 0xB000ULL
#define KERNEL_ADDRESS 0x100000ULL
#define KERNEL_RESERVED_END 0x400000ULL
#define SCREEN_W 1024U
#define SCREEN_H 768U
#define FOUR_GIB 0x100000000ULL
#define TWO_MIB 0x200000ULL
#define PDE_LARGE_RW_PRESENT 0x83ULL
#define TABLE_RW_PRESENT 0x003ULL
#define TABLE_ENTRIES 512U
#define CR4_LA57 (1ULL << 12)
#define CR4_PGE (1ULL << 7)
#define STACK_PAGES 16U
#define ALLOC_TRIES 8U
#define ONE_GIB 0x40000000ULL
#define MAP_GIB_MAX 512U    /* one PDPT: 512 GiB */
#ifndef MAP_BYTES
#define MAP_BYTES 65536U   /* -DMAP_BYTES=... exercises the AllocatePool path */
#endif
#define MAP_TRIES 4U
#define EXIT_TRIES 3U
#define GDT_WORDS 5U

/* The low memory the kernel and this handoff write. */
static const struct { uint64_t start, end; } kernel_ranges[] = {
    {E820_INFO, PD_ADDRESS + 0x1000ULL},
    {0x70000ULL, 0x80000ULL},
    {KERNEL_ADDRESS, KERNEL_RESERVED_END},
};
#define RANGE_COUNT (sizeof kernel_ranges / sizeof kernel_ranges[0])

/* The same descriptors as desktop/stage1.asm. */
static const uint64_t gdt_words[GDT_WORDS] = {
    0x0000000000000000ULL, 0x00cf9a000000ffffULL, 0x00cf92000000ffffULL,
    0x00af9a000000ffffULL, 0x00cf92000000ffffULL,
};

extern const uint8_t hadeed_kernel[], hadeed_kernel_end[];
extern const uint8_t hadeed_trampoline[], hadeed_trampoline_end[];
/* handoff.S: switches to stack_top and calls finish(), never returning. */
__attribute__((noreturn)) void hadeed_switch_stack(uint64_t stack_top, void (*finish)(void));

static efi_system_table *st;
static efi_boot_services *bs;
static uint8_t map_static[MAP_BYTES] __attribute__((aligned(8)));
/* The memory map buffer: map_static, or pool memory when the map outgrows
 * it. Only read before ExitBootServices, so pool memory inside the kernel
 * ranges is harmless: finish() never reads it. */
static uint8_t *memory_map = map_static;
static uint64_t map_capacity = MAP_BYTES;
/* Cleared at the first ExitBootServices call. After it, even a failed one,
 * the firmware may have shut boot services down in part: only GetMemoryMap,
 * the memory allocation services and ExitBootServices may be called. */
static int boot_services_live = 1;
static uint8_t e820[E820_MAX * E820_ENTRY_SIZE] __attribute__((aligned(8)));
static uint32_t e820_count;
static uint64_t loader_pml4;
static uint64_t fb_base;
static uint32_t fb_pitch;

/* ------------------------------------------------------------ helpers */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, (uint16_t)v); wr16(p + 2, (uint16_t)(v >> 16)); }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

static void debugcon(const char *s)
{
    while (*s) __asm__ volatile ("outb %0, $0xe9" : : "a"(*s++));
}

/* Prints ASCII text on the QEMU debug console and, while boot services are
 * live, on the firmware console. */
static void say(const char *s)
{
    char16 buf[128];
    size_t n = 0;
    debugcon(s);
    if (!boot_services_live) return;
    for (; *s; ++s) {
        if (*s == '\n' && n < 126) buf[n++] = '\r';
        if (n < 127) buf[n++] = (char16)(unsigned char)*s;
        if (n >= 126) { buf[n] = 0; st->con_out->output_string(st->con_out, buf); n = 0; }
    }
    buf[n] = 0;
    st->con_out->output_string(st->con_out, buf);
}

static void say_hex(const char *label, uint64_t v)
{
    char text[40];
    size_t n = 0;
    while (*label && n < 20) text[n++] = *label++;
    text[n++] = '0';
    text[n++] = 'x';
    for (int shift = 60; shift >= 0; shift -= 4) text[n++] = "0123456789abcdef"[(v >> shift) & 15U];
    text[n++] = '\n';
    text[n] = '\0';
    say(text);
}

static int overlaps_kernel(uint64_t start, uint64_t end)
{
    for (size_t i = 0; i < RANGE_COUNT; ++i)
        if (start < kernel_ranges[i].end && kernel_ranges[i].start < end) return 1;
    return 0;
}

/* Clang may turn byte loops into calls to these; there is no C library. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int value, size_t n);
void *memcpy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = dst;
    const volatile uint8_t *s = src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}
void *memset(void *dst, int value, size_t n)
{
    volatile uint8_t *d = dst;
    for (size_t i = 0; i < n; ++i) d[i] = (uint8_t)value;
    return dst;
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint64_t n)
{
    for (uint64_t i = 0; i < n; ++i) dst[i] = src[i];
}

static void zero_bytes(uint8_t *dst, uint64_t n)
{
    for (uint64_t i = 0; i < n; ++i) dst[i] = 0;
}

/* --------------------------------------------------------- framebuffer */

static int bgrx_mode(const efi_gop_mode_info *m)
{
    if (m->horizontal_resolution != SCREEN_W || m->vertical_resolution != SCREEN_H) return 0;
    if (m->pixel_format == EFI_PIXEL_BGRX_8BPC) return 1;
    return m->pixel_format == EFI_PIXEL_BIT_MASK && m->pixel_information.red_mask == 0x00FF0000U &&
           m->pixel_information.green_mask == 0x0000FF00U && m->pixel_information.blue_mask == 0x000000FFU;
}

static efi_status select_framebuffer(void)
{
    static const efi_guid gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    efi_gop *gop = NULL;
    if (bs->locate_protocol(&gop_guid, NULL, (void **)&gop) != EFI_SUCCESS || !gop) {
        say("HADEED_UEFI_FAIL no graphics output protocol\n");
        return EFI_UNSUPPORTED;
    }
    uint32_t chosen = gop->mode->max_mode;
    for (uint32_t i = 0; i < gop->mode->max_mode && chosen == gop->mode->max_mode; ++i) {
        efi_gop_mode_info *info = NULL;
        uint64_t size = 0;
        if (gop->query_mode(gop, i, &size, &info) != EFI_SUCCESS || !info) continue;
        if (size >= sizeof *info && bgrx_mode(info)) chosen = i;
        bs->free_pool(info);
    }
    if (chosen == gop->mode->max_mode) {
        say("HADEED_UEFI_FAIL no 1024x768 32-bit BGRX graphics mode; modes offered:\n");
        for (uint32_t i = 0; i < gop->mode->max_mode; ++i) {
            efi_gop_mode_info *info = NULL;
            uint64_t size = 0;
            if (gop->query_mode(gop, i, &size, &info) != EFI_SUCCESS || !info) continue;
            say_hex("  width ", info->horizontal_resolution);
            say_hex("  height ", info->vertical_resolution);
            say_hex("  format ", info->pixel_format);
            bs->free_pool(info);
        }
        return EFI_UNSUPPORTED;
    }
    if (gop->mode->mode != chosen && gop->set_mode(gop, chosen) != EFI_SUCCESS) {
        say("HADEED_UEFI_FAIL cannot set the 1024x768 mode\n");
        return EFI_UNSUPPORTED;
    }
    const uint64_t pitch = (uint64_t)gop->mode->info->pixels_per_scan_line * 4U;
    fb_base = gop->mode->frame_buffer_base;
    if (!bgrx_mode(gop->mode->info) || pitch < SCREEN_W * 4U || pitch > 0xFFFFU || !fb_base ||
        fb_base + pitch * SCREEN_H > FOUR_GIB) {
        say("HADEED_UEFI_FAIL the framebuffer is not usable below 4 GiB\n");
        say_hex("  base ", fb_base);
        say_hex("  pitch ", pitch);
        return EFI_UNSUPPORTED;
    }
    fb_pitch = (uint32_t)pitch;
    return EFI_SUCCESS;
}

/* Marks a failure where no console may be used: code red squares, 32 by
 * 32 pixels with 16 between, along the top left of the screen. Plain
 * stores to the framebuffer chosen above; no firmware call. */
static void fail_mark(unsigned code)
{
    if (!fb_base || !fb_pitch) return;
    for (unsigned c = 0; c < code; ++c)
        for (unsigned y = 16; y < 48; ++y) {
            volatile uint32_t *row = (volatile uint32_t *)(uintptr_t)(fb_base + (uint64_t)y * fb_pitch);
            for (unsigned x = 16 + c * 48U; x < 48 + c * 48U; ++x) row[x] = 0x00FF0000U;
        }
}

/* Marks how far the handoff got, where no console may be used: one 32 by 32
 * square per stage reached, 16 pixels apart, along the bottom left of the
 * screen. The count of squares is the last stage passed: 1 blue, boot
 * services still live; 2 green, ExitBootServices accepted; 3 yellow, on the
 * handoff stack in finish(); 4 cyan, on the loader's own page tables; 5
 * magenta, kernel and tables in place, jumping to the trampoline. Each call
 * draws all the squares up to its stage again, in case the firmware cleared
 * the screen while leaving boot services. The desktop draws over this row
 * once it starts; red squares along the top remain the failure code. Plain
 * stores to the framebuffer chosen above; no firmware call. */
static void stage_mark(unsigned stage)
{
    static const uint32_t colors[] = {
        0x000000FFU, 0x0000FF00U, 0x00FFFF00U, 0x0000FFFFU, 0x00FF00FFU,
    };
    if (!fb_base || !fb_pitch) return;
    for (unsigned c = 0; c <= stage && c < sizeof colors / sizeof colors[0]; ++c)
        for (unsigned y = 720; y < 752; ++y) {
            volatile uint32_t *row = (volatile uint32_t *)(uintptr_t)(fb_base + (uint64_t)y * fb_pitch);
            for (unsigned x = 16 + c * 48U; x < 48 + c * 48U; ++x) row[x] = colors[c];
        }
}

/* ------------------------------------------------------------ memory map */

/* Reads the firmware memory map into memory_map, growing it from pool memory
 * when the firmware says it is too small. AllocatePool may add descriptors,
 * so the new buffer has room for a few more. Allowed after a failed
 * ExitBootServices. */
static efi_status read_memory_map(uint64_t *size, uint64_t *key, uint64_t *stride)
{
    efi_status status = EFI_BUFFER_TOO_SMALL;
    for (unsigned t = 0; t < MAP_TRIES && status == EFI_BUFFER_TOO_SMALL; ++t) {
        uint32_t version = 0;
        *size = map_capacity;
        status = bs->get_memory_map(size, memory_map, key, stride, &version);
        if (status != EFI_BUFFER_TOO_SMALL) break;
        const uint64_t want = *size + 8U * (*stride ? *stride : EFI_MD_MIN_SIZE);
        void *grown = NULL;
        if (bs->allocate_pool(EFI_LOADER_DATA, want, &grown) != EFI_SUCCESS || !grown)
            return EFI_OUT_OF_RESOURCES;
        if (memory_map != map_static) bs->free_pool(memory_map);
        memory_map = grown;
        map_capacity = want;
    }
    if (status == EFI_SUCCESS && *stride < EFI_MD_MIN_SIZE) return EFI_LOAD_ERROR;
    return status;
}

static uint32_t e820_type(uint32_t efi_type)
{
    switch (efi_type) {
    case EFI_LOADER_CODE:
    case EFI_LOADER_DATA:
    case EFI_BOOT_SERVICES_CODE:
    case EFI_BOOT_SERVICES_DATA:
    case EFI_CONVENTIONAL_MEMORY:
        return E820_USABLE;   /* free once boot services have ended */
    case EFI_ACPI_RECLAIM_MEMORY: return E820_ACPI;
    case EFI_ACPI_MEMORY_NVS: return E820_NVS;
    case EFI_UNUSABLE_MEMORY: return E820_UNUSABLE;
    default: return E820_RESERVED;
    }
}

/* Converts the firmware map into e820, merging neighbours of one type, and
 * checks every kernel range is covered by usable memory. No firmware call:
 * this runs between GetMemoryMap and ExitBootServices. 0 on success, 1 when
 * the map has too many regions, 2 when a kernel range is not usable. */
static int build_e820(uint64_t map_size, uint64_t stride)
{
    e820_count = 0;
    for (uint64_t at = 0; at + stride <= map_size; at += stride) {
        const uint8_t *d = memory_map + at;
        const uint64_t start = rd64(d + EFI_MD_PHYSICAL_START);
        const uint64_t length = rd64(d + EFI_MD_NUMBER_OF_PAGES) * EFI_PAGE_BYTES;
        const uint32_t type = e820_type(rd32(d + EFI_MD_TYPE));
        if (length == 0) continue;
        if (e820_count > 0) {
            uint8_t *last = e820 + (e820_count - 1U) * E820_ENTRY_SIZE;
            if (rd32(last + 16) == type && rd64(last) + rd64(last + 8) == start) {
                wr64(last + 8, rd64(last + 8) + length);
                continue;
            }
        }
        if (e820_count == E820_MAX) return 1;
        uint8_t *e = e820 + e820_count * E820_ENTRY_SIZE;
        wr64(e, start);
        wr64(e + 8, length);
        wr32(e + 16, type);
        wr32(e + 20, 1U);   /* ACPI 3 extended attributes: enabled */
        ++e820_count;
    }
    /* Each page of each kernel range must lie in a usable entry. */
    for (size_t r = 0; r < RANGE_COUNT; ++r)
        for (uint64_t page = kernel_ranges[r].start; page < kernel_ranges[r].end; page += EFI_PAGE_BYTES) {
            int usable = 0;
            for (uint32_t i = 0; i < e820_count && !usable; ++i) {
                const uint8_t *e = e820 + i * E820_ENTRY_SIZE;
                usable = rd32(e + 16) == E820_USABLE && rd64(e) <= page && page + EFI_PAGE_BYTES <= rd64(e) + rd64(e + 8);
            }
            if (!usable) return 2;
        }
    return 0;
}

/* ------------------------------------------------- after boot services */

__attribute__((noreturn)) static void finish(void)
{
    stage_mark(2);
    /* Clearing PGE drops global translations; loading CR3 drops the rest. */
    uint64_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    __asm__ volatile ("mov %0, %%cr4" : : "r"(cr4 & ~CR4_PGE) : "memory");
    __asm__ volatile ("mov %0, %%cr3" : : "r"(loader_pml4) : "memory");
    stage_mark(3);
    const uint64_t kernel_bytes = (uint64_t)(hadeed_kernel_end - hadeed_kernel);
    copy_bytes((uint8_t *)(uintptr_t)KERNEL_ADDRESS, hadeed_kernel, kernel_bytes);

    uint8_t *info = (uint8_t *)(uintptr_t)E820_INFO;
    wr32(info, e820_count);
    wr32(info + 4, E820_ENTRY_SIZE);
    wr32(info + 8, 0);
    wr32(info + 12, 0);
    copy_bytes((uint8_t *)(uintptr_t)E820_ENTRIES, e820, (uint64_t)e820_count * E820_ENTRY_SIZE);

    uint8_t *video = (uint8_t *)(uintptr_t)VIDEO_HANDOFF;
    wr32(video, (uint32_t)fb_base);
    wr16(video + 4, (uint16_t)fb_pitch);
    wr16(video + 6, SCREEN_W);
    wr16(video + 8, SCREEN_H);

    wr64((uint8_t *)(uintptr_t)BOOT_INFO_ADDR, BOOT_INFO_UEFI);

    uint8_t *gdt = (uint8_t *)(uintptr_t)GDT_ADDRESS;
    for (unsigned i = 0; i < GDT_WORDS; ++i) wr64(gdt + i * 8U, gdt_words[i]);
    uint8_t *gdtr = (uint8_t *)(uintptr_t)GDT_DESCRIPTOR;
    wr16(gdtr, (uint16_t)(GDT_WORDS * 8U - 1U));
    wr64(gdtr + 2, GDT_ADDRESS);

    zero_bytes((uint8_t *)(uintptr_t)PML4_ADDRESS, 3U * 0x1000U);
    wr64((uint8_t *)(uintptr_t)PML4_ADDRESS, PDPT_ADDRESS | TABLE_RW_PRESENT);
    wr64((uint8_t *)(uintptr_t)PDPT_ADDRESS, PD_ADDRESS | TABLE_RW_PRESENT);
    for (unsigned i = 0; i < TABLE_ENTRIES; ++i)
        wr64((uint8_t *)(uintptr_t)PD_ADDRESS + i * 8U, (uint64_t)i * TWO_MIB | PDE_LARGE_RW_PRESENT);

    copy_bytes((uint8_t *)(uintptr_t)TRAMPOLINE, hadeed_trampoline,
               (uint64_t)(hadeed_trampoline_end - hadeed_trampoline));
    stage_mark(4);
    debugcon("HADEED_UEFI_HANDOFF\n");
    void (*jump)(uint64_t) = (void (*)(uint64_t))(uintptr_t)TRAMPOLINE;
    jump(GDT_DESCRIPTOR);
    for (;;) __asm__ volatile ("hlt");
}

/* -------------------------------------------------------------- entry */

/* Allocates pages that do not overlap the kernel ranges. Pages that do stay
 * allocated, so the next try returns different ones. 0 on failure. */
static uint64_t allocate_outside(uint64_t pages)
{
    for (unsigned t = 0; t < ALLOC_TRIES; ++t) {
        uint64_t at = 0;
        if (bs->allocate_pages(EFI_ALLOCATE_ANY_PAGES, EFI_LOADER_DATA, pages, &at) != EFI_SUCCESS) return 0;
        if (!overlaps_kernel(at, at + pages * EFI_PAGE_BYTES)) return at;
    }
    return 0;
}

/* Builds the identity map finish() runs on: 2 MiB pages, writable and
 * executable, from 0 to the end of RAM or 4 GiB, whichever is higher, so it
 * covers this image, its stack and the framebuffer. */
static efi_status build_loader_tables(void)
{
    uint64_t size = 0, key = 0, stride = 0, top = FOUR_GIB;
    if (read_memory_map(&size, &key, &stride) != EFI_SUCCESS) {
        say("HADEED_UEFI_FAIL cannot read the memory map\n");
        return EFI_LOAD_ERROR;
    }
    for (uint64_t at = 0; at + stride <= size; at += stride) {
        const uint8_t *d = memory_map + at;
        const uint32_t type = rd32(d + EFI_MD_TYPE);
        const uint64_t end = rd64(d + EFI_MD_PHYSICAL_START) + rd64(d + EFI_MD_NUMBER_OF_PAGES) * EFI_PAGE_BYTES;
        if (type == EFI_RESERVED_MEMORY || type == EFI_MEMORY_MAPPED_IO ||
            type == EFI_MEMORY_MAPPED_IO_PORT_SPACE || type == EFI_PAL_CODE) continue;
        if (end > top) top = end;
    }
    const uint64_t gib = (top + ONE_GIB - 1U) / ONE_GIB;
    if (gib > MAP_GIB_MAX) {
        say("HADEED_UEFI_FAIL RAM ends above 512 GiB\n");
        return EFI_UNSUPPORTED;
    }
    const uint64_t tables = allocate_outside(2U + gib);
    if (!tables) {
        say("HADEED_UEFI_FAIL no memory for the loader page tables\n");
        return EFI_OUT_OF_RESOURCES;
    }
    uint8_t *pml4 = (uint8_t *)(uintptr_t)tables;
    uint8_t *pdpt = pml4 + EFI_PAGE_BYTES;
    zero_bytes(pml4, 2U * EFI_PAGE_BYTES);
    wr64(pml4, (tables + EFI_PAGE_BYTES) | TABLE_RW_PRESENT);
    for (uint64_t g = 0; g < gib; ++g) {
        uint8_t *pd = pml4 + (2U + g) * EFI_PAGE_BYTES;
        wr64(pdpt + g * 8U, (uint64_t)(uintptr_t)pd | TABLE_RW_PRESENT);
        for (unsigned i = 0; i < TABLE_ENTRIES; ++i)
            wr64(pd + i * 8U, (g * ONE_GIB + (uint64_t)i * TWO_MIB) | PDE_LARGE_RW_PRESENT);
    }
    loader_pml4 = tables;
    return EFI_SUCCESS;
}

/* ------------------------------------------------- boot menu, diagnostics */

#ifndef MENU_TIMEOUT_MS
#define MENU_TIMEOUT_MS 2000U   /* how long the menu waits for a key */
#endif
#define MENU_POLL_MS 50U
#define DIAG_MODE_LINES 16U
#define KEY_OTHER 1U
#define KEY_ESC 0x1BU
#define MAYBE_UNUSED __attribute__((unused))

static size_t put_str(char *d, size_t n, const char *s)
{
    while (*s) d[n++] = *s++;
    return n;
}

static size_t put_dec(char *d, size_t n, uint64_t v)
{
    char t[20];
    size_t k = 0;
    do { t[k++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (k) d[n++] = t[--k];
    return n;
}

/* "label0x<16 hex digits>\n"; label at most 80 characters. */
static void say_kv(const char *label, uint64_t v)
{
    char text[112];
    size_t n = 0;
    while (*label && n < 80) text[n++] = *label++;
    text[n++] = '0';
    text[n++] = 'x';
    for (int shift = 60; shift >= 0; shift -= 4) text[n++] = "0123456789abcdef"[(v >> shift) & 15U];
    text[n++] = '\n';
    text[n] = '\0';
    say(text);
}

static uint64_t fnv1a64(const uint8_t *p, uint64_t n)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (uint64_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}

static int guid_equal(const efi_guid *a, const efi_guid *b)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (size_t i = 0; i < sizeof *a; ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

/* 0 when no key is waiting, KEY_OTHER for a key with no character, KEY_ESC,
 * '\r', or the upper-case letter of a letter key. */
static unsigned MAYBE_UNUSED read_key(void)
{
    efi_input_key k;
    if (!st->con_in || st->con_in->read_key_stroke(st->con_in, &k) != EFI_SUCCESS) return 0;
    if (k.scan_code == EFI_SCAN_ESC) return KEY_ESC;
    if (k.unicode_char >= 'a' && k.unicode_char <= 'z') return (unsigned)k.unicode_char - 32U;
    return k.unicode_char ? (unsigned)k.unicode_char : KEY_OTHER;
}

/* Prints what the loader can see: firmware, memory map totals, graphics
 * modes (marked * when the kernel can use them), the ACPI root pointer and
 * the embedded kernel's size and hash. Boot services must be live. Every
 * line starts HADEED_UEFI_DIAG, on the debug console and the screen. */
static void show_diagnostics(void)
{
    static const efi_guid gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    static const efi_guid acpi20 = EFI_ACPI_20_TABLE_GUID;
    static const efi_guid acpi10 = EFI_ACPI_TABLE_GUID;
    uint64_t size = 0, key = 0, stride = 0;
    efi_gop *gop = NULL;

    say("HADEED_UEFI_DIAG begin\n");
    say_kv("HADEED_UEFI_DIAG firmware revision ", st->firmware_revision);
    if (read_memory_map(&size, &key, &stride) == EFI_SUCCESS) {
        uint64_t count = 0, free_bytes = 0;
        for (uint64_t at = 0; at + stride <= size; at += stride) {
            const uint8_t *d = memory_map + at;
            ++count;
            if (rd32(d + EFI_MD_TYPE) == EFI_CONVENTIONAL_MEMORY)
                free_bytes += rd64(d + EFI_MD_NUMBER_OF_PAGES) * EFI_PAGE_BYTES;
        }
        say_kv("HADEED_UEFI_DIAG memory descriptors ", count);
        say_kv("HADEED_UEFI_DIAG memory free bytes ", free_bytes);
    } else {
        say("HADEED_UEFI_DIAG memory unreadable\n");
    }
    if (bs->locate_protocol(&gop_guid, NULL, (void **)&gop) == EFI_SUCCESS && gop) {
        say_kv("HADEED_UEFI_DIAG gop modes ", gop->mode->max_mode);
        say_kv("HADEED_UEFI_DIAG gop current ", gop->mode->mode);
        for (uint32_t i = 0; i < gop->mode->max_mode && i < DIAG_MODE_LINES; ++i) {
            efi_gop_mode_info *info = NULL;
            uint64_t isize = 0;
            char line[96];
            size_t n = 0;
            if (gop->query_mode(gop, i, &isize, &info) != EFI_SUCCESS || !info) continue;
            n = put_str(line, n, "HADEED_UEFI_DIAG gop mode ");
            n = put_dec(line, n, i);
            n = put_str(line, n, bgrx_mode(info) ? " * " : "   ");
            n = put_dec(line, n, info->horizontal_resolution);
            n = put_str(line, n, "x");
            n = put_dec(line, n, info->vertical_resolution);
            n = put_str(line, n, " format ");
            n = put_dec(line, n, info->pixel_format);
            line[n++] = '\n';
            line[n] = '\0';
            say(line);
            bs->free_pool(info);
        }
    } else {
        say("HADEED_UEFI_DIAG gop none\n");
    }
    {
        uint64_t rsdp = 0;
        for (uint64_t i = 0; i < st->number_of_table_entries; ++i) {
            const efi_config_table *t = &st->configuration_table[i];
            if (guid_equal(&t->vendor_guid, &acpi20)) { rsdp = (uint64_t)(uintptr_t)t->vendor_table; break; }
            if (guid_equal(&t->vendor_guid, &acpi10) && !rsdp) rsdp = (uint64_t)(uintptr_t)t->vendor_table;
        }
        if (rsdp) say_kv("HADEED_UEFI_DIAG acpi rsdp ", rsdp);
        else say("HADEED_UEFI_DIAG acpi none\n");
    }
    {
        const uint64_t kernel_bytes = (uint64_t)(hadeed_kernel_end - hadeed_kernel);
        say_kv("HADEED_UEFI_DIAG kernel bytes ", kernel_bytes);
        say_kv("HADEED_UEFI_DIAG kernel fnv1a64 ", fnv1a64(hadeed_kernel, kernel_bytes));
    }
    say("HADEED_UEFI_DIAG end\n");
}

/* Waits briefly for a key. Enter or any other key boots now, D shows the
 * diagnostics and then waits for a key, Esc returns to the firmware. No key
 * boots after MENU_TIMEOUT_MS. 1 to boot, 0 to return to the firmware. The
 * HADEED_TEST_DIAG build scripts a D key and does not wait afterwards. */
static int boot_menu(void)
{
    unsigned key = 0;
    if (!st->con_in) {
        say("HADEED_UEFI_MENU skipped; no console input\n");
        return 1;
    }
    say("Hadeed boot menu: Enter = boot, D = diagnostics, Esc = firmware\n");
#ifdef HADEED_TEST_DIAG
    key = 'D';
#else
    for (uint32_t waited = 0; waited < MENU_TIMEOUT_MS && !key; waited += MENU_POLL_MS) {
        key = read_key();
        if (!key) bs->stall(MENU_POLL_MS * 1000ULL);
    }
#endif
    if (!key) {
        say("HADEED_UEFI_MENU timeout; booting\n");
        return 1;
    }
    if (key == KEY_ESC) {
        say("HADEED_UEFI_MENU exit to firmware\n");
        return 0;
    }
    if (key == 'D') {
        say("HADEED_UEFI_MENU diagnostics\n");
        show_diagnostics();
#ifndef HADEED_TEST_DIAG
        say("Press any key to boot\n");
        while (!read_key()) bs->stall(MENU_POLL_MS * 1000ULL);
#endif
        return 1;
    }
    say("HADEED_UEFI_MENU key; booting\n");
    return 1;
}

efi_status efi_main(efi_handle image, efi_system_table *system_table)
{
    static const efi_guid loaded_image_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    st = system_table;
    bs = st->boot_services;
    say("Hadeed UEFI loader\n");

    const uint64_t kernel_bytes = (uint64_t)(hadeed_kernel_end - hadeed_kernel);
    const uint64_t trampoline_bytes = (uint64_t)(hadeed_trampoline_end - hadeed_trampoline);
    if (kernel_bytes == 0 || kernel_bytes > KERNEL_RESERVED_END - KERNEL_ADDRESS || trampoline_bytes > TRAMPOLINE_MAX) {
        say("HADEED_UEFI_FAIL embedded kernel or trampoline has a bad size\n");
        return EFI_LOAD_ERROR;
    }
    uint64_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    if (cr4 & CR4_LA57) {
        say("HADEED_UEFI_FAIL firmware runs 5-level paging; the kernel uses 4-level\n");
        return EFI_UNSUPPORTED;
    }
    efi_loaded_image *self = NULL;
    if (bs->handle_protocol(image, &loaded_image_guid, (void **)&self) != EFI_SUCCESS || !self) {
        say("HADEED_UEFI_FAIL no loaded image protocol\n");
        return EFI_LOAD_ERROR;
    }
    const uint64_t self_start = (uint64_t)(uintptr_t)self->image_base;
    if (overlaps_kernel(self_start, self_start + self->image_size)) {
        say("HADEED_UEFI_FAIL the firmware loaded this file inside the kernel's memory\n");
        say_hex("  image base ", self_start);
        return EFI_LOAD_ERROR;
    }
    if (select_framebuffer() != EFI_SUCCESS) return EFI_UNSUPPORTED;
    if (!boot_menu()) return EFI_SUCCESS;

    const uint64_t stack = allocate_outside(STACK_PAGES);
    if (!stack) {
        say("HADEED_UEFI_FAIL no memory for the handoff stack\n");
        return EFI_OUT_OF_RESOURCES;
    }
    if (build_loader_tables() != EFI_SUCCESS) return EFI_LOAD_ERROR;
    say("HADEED_UEFI_READY 1024x768; leaving boot services\n");
    stage_mark(0);
    bs->set_watchdog_timer(0, 0, 0, NULL);

    /* No output between GetMemoryMap and ExitBootServices: it could change
     * the map. A stale key makes ExitBootServices fail; then read it again.
     * map_result: 1 too many regions, 2 kernel range not usable, 3 map
     * unreadable, 4 ExitBootServices refused, 5 no memory for the map. */
    efi_status status = EFI_INVALID_PARAMETER;
    unsigned map_result = 0;
    for (unsigned t = 0; t < EXIT_TRIES && status != EFI_SUCCESS; ++t) {
        uint64_t size = 0, key = 0, stride = 0;
        const efi_status read = read_memory_map(&size, &key, &stride);
        if (read != EFI_SUCCESS) {
            map_result = read == EFI_OUT_OF_RESOURCES ? 5U : 3U;
            break;
        }
        map_result = (unsigned)build_e820(size, stride);
        if (map_result != 0) break;
        boot_services_live = 0;
#ifdef HADEED_TEST_STALE_KEY
        ++key;   /* test build only: makes the firmware refuse every try */
#endif
        status = bs->exit_boot_services(image, key);
        if (status != EFI_SUCCESS) map_result = 4;
    }
    if (status != EFI_SUCCESS) {
        /* say() keeps off the firmware console once ExitBootServices has
         * been called; the squares show the code on screen either way. */
        fail_mark(map_result);
        if (map_result == 1) say("HADEED_UEFI_FAIL the memory map has more than 128 regions\n");
        else if (map_result == 2) say("HADEED_UEFI_FAIL low memory the kernel needs is not free\n");
        else if (map_result == 3) say("HADEED_UEFI_FAIL cannot read the memory map\n");
        else if (map_result == 5) say("HADEED_UEFI_FAIL no memory for the memory map\n");
        else say("HADEED_UEFI_FAIL ExitBootServices refused\n");
        if (!boot_services_live) for (;;) __asm__ volatile ("hlt");
        return EFI_LOAD_ERROR;
    }
    stage_mark(1);
    hadeed_switch_stack(stack + STACK_PAGES * EFI_PAGE_BYTES, finish);
}
