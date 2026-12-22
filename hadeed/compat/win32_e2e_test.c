/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef PE_FREESTANDING
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

#include "win32_internal.h"
#include "../desktop/media.h"
#include "../desktop/text/text.h"
#include "atlas.h"

#define OLIVEC_IMPLEMENTATION
#include "../desktop/third_party/olive.c"

#define E2E_FB_W 1024
#define E2E_FB_H 768
#define E2E_POOL_BYTES (1024U * 1024U)
#define E2E_BG_ABGR 0xFF201A18U

typedef void (*win32_log_fn)(const char *s);

static uint8_t g_e2e_pool_mem[E2E_POOL_BYTES] __attribute__((aligned(4096)));
static uint32_t g_e2e_fb_pixels[E2E_FB_W * E2E_FB_H];
static Olivec_Canvas g_e2e_canvas;

static char g_console_cap[1024];
static size_t g_console_len = 0U;
static char g_log_cap[2048];
static size_t g_log_len = 0U;
static win32_log_fn g_ext_log = NULL;

static void cap_reset(void) {
    g_console_len = 0U;
    g_console_cap[0] = '\0';
    g_log_len = 0U;
    g_log_cap[0] = '\0';
}

static void hook_log_text(void *ctx, const char *s) {
    (void)ctx;
    if (s == NULL) {
        return;
    }
    if (g_ext_log != NULL) {
        g_ext_log(s);
    }
    while (*s != '\0' && (g_log_len + 1U) < sizeof(g_log_cap)) {
        g_log_cap[g_log_len++] = *s++;
    }
    g_log_cap[g_log_len] = '\0';
}

static void hook_console_write(void *ctx, int is_stderr, const char *data, size_t len) {
    (void)ctx;
    (void)is_stderr;
    for (size_t i = 0U; i < len && (g_console_len + 1U) < sizeof(g_console_cap); ++i) {
        g_console_cap[g_console_len++] = data[i];
    }
    g_console_cap[g_console_len] = '\0';
#ifndef PE_FREESTANDING
    (void)fwrite(data, 1U, len, is_stderr ? stderr : stdout);
#else
    if (g_ext_log != NULL && len > 0U) {
        char tmp[128];
        size_t pos = 0U;
        while (pos < len) {
            size_t chunk = len - pos;
            if (chunk >= sizeof(tmp)) chunk = sizeof(tmp) - 1U;
            memcpy(tmp, data + pos, chunk);
            tmp[chunk] = '\0';
            g_ext_log(tmp);
            pos += chunk;
        }
    }
#endif
}

static void build_qoi_fixture(uint8_t *qoi, size_t *out_len) {
    static const uint8_t color[4][3] = {
        {200U, 30U, 30U}, {30U, 160U, 60U}, {40U, 70U, 200U}, {240U, 200U, 40U}
    };
    static const uint8_t hdr[14] = {
        'q', 'o', 'i', 'f', 0U, 0U, 0U, 64U, 0U, 0U, 0U, 48U, 3U, 0U
    };
    memcpy(qoi, hdr, 14U);
    size_t n = 14U;
    for (int y = 0; y < 48; ++y) {
        for (int half = 0; half < 2; ++half) {
            const int idx = (y >= 24 ? 2 : 0) + half;
            qoi[n++] = 0xFEU;
            qoi[n++] = color[idx][0];
            qoi[n++] = color[idx][1];
            qoi[n++] = color[idx][2];
            qoi[n++] = (uint8_t)(0xC0U | (32U - 2U));
        }
    }
    for (int i = 0; i < 7; ++i) qoi[n++] = 0U;
    qoi[n++] = 1U;
    *out_len = n;
}

static uint32_t hook_file_read(void *ctx, const char *path, uint8_t *buf, size_t cap, size_t *out_size) {
    (void)ctx;
    if (w32_strieq(path, "D:\\PIC.QOI") || w32_strieq(path, "PIC.QOI")) {
        uint8_t qoi[14 + 48 * 2 * 5 + 8];
        size_t len = 0U;
        build_qoi_fixture(qoi, &len);
        if (len > cap) return WIN32_ERROR_NOT_ENOUGH_MEMORY;
        memcpy(buf, qoi, len);
        *out_size = len;
        return WIN32_ERROR_SUCCESS;
    }
    return WIN32_ERROR_FILE_NOT_FOUND;
}

static void hook_fb_fill_rect(void *ctx, int x, int y, int w, int h, uint32_t abgr) {
    (void)ctx;
    for (int py = y < 0 ? 0 : y; py < y + h && py < E2E_FB_H; ++py) {
        for (int px = x < 0 ? 0 : x; px < x + w && px < E2E_FB_W; ++px) {
            OLIVEC_PIXEL(g_e2e_canvas, px, py) = abgr;
        }
    }
}

static uint32_t swap_rb_abgr(uint32_t bgra) {
    return (bgra & 0xFF00FF00U) | ((bgra & 0x00FF0000U) >> 16U) | ((bgra & 0x000000FFU) << 16U);
}

static void hook_fb_blit_pixels(void *ctx, int dst_x, int dst_y, int w, int h,
                                const uint32_t *src, int src_x, int src_y,
                                int src_stride_px, int src_is_bgra) {
    (void)ctx;
    for (int row = 0; row < h; ++row) {
        const int dy = dst_y + row;
        if (dy < 0 || dy >= E2E_FB_H) continue;
        for (int col = 0; col < w; ++col) {
            const int dx = dst_x + col;
            if (dx < 0 || dx >= E2E_FB_W) continue;
            uint32_t px = src[(size_t)(src_y + row) * (size_t)src_stride_px + (size_t)(src_x + col)];
            if (src_is_bgra) {
                px = swap_rb_abgr(px);
            }
            OLIVEC_PIXEL(g_e2e_canvas, dx, dy) = px;
        }
    }
}

typedef struct {
    int clip_x0, clip_y0, clip_x1, clip_y1;
    uint32_t color_abgr;
} e2e_plot_ctx_t;

static void e2e_plot_cb(void *context, int x, int y, unsigned alpha) {
    const e2e_plot_ctx_t *p = (const e2e_plot_ctx_t *)context;
    if (x < p->clip_x0 || x >= p->clip_x1 || y < p->clip_y0 || y >= p->clip_y1) {
        return;
    }
    const uint32_t c = (p->color_abgr & 0x00FFFFFFU) | ((uint32_t)(alpha & 0xFFU) << 24U);
    olivec_blend_color(&OLIVEC_PIXEL(g_e2e_canvas, x, y), c);
}

static int hook_fb_text_out(void *ctx, int x, int y, int clip_x, int clip_y, int clip_w, int clip_h,
                            const char *utf8, uint32_t fg_abgr, uint32_t bg_abgr, int opaque) {
    (void)ctx;
    struct text_line line;
    if (text_layout(&face_ui, utf8, TEXT_AUTO, &line) != 0) {
        return -1;
    }
    if (opaque && line.width > 0) {
        int x0 = x < clip_x ? clip_x : x;
        int y0 = y < clip_y ? clip_y : y;
        int x1 = (x + line.width) > (clip_x + clip_w) ? (clip_x + clip_w) : (x + line.width);
        int y1 = (y + face_ui.ascent + face_ui.descent) > (clip_y + clip_h)
                     ? (clip_y + clip_h)
                     : (y + face_ui.ascent + face_ui.descent);
        if (x0 < x1 && y0 < y1) {
            hook_fb_fill_rect(NULL, x0, y0, x1 - x0, y1 - y0, bg_abgr);
        }
    }
    e2e_plot_ctx_t pctx;
    pctx.clip_x0 = clip_x < 0 ? 0 : clip_x;
    pctx.clip_y0 = clip_y < 0 ? 0 : clip_y;
    pctx.clip_x1 = (clip_x + clip_w) > E2E_FB_W ? E2E_FB_W : (clip_x + clip_w);
    pctx.clip_y1 = (clip_y + clip_h) > E2E_FB_H ? E2E_FB_H : (clip_y + clip_h);
    pctx.color_abgr = fg_abgr;
    text_render(&face_ui, &line, x, y + face_ui.ascent, e2e_plot_cb, &pctx);
    return 0;
}

static int hook_fb_width(void *ctx) { (void)ctx; return E2E_FB_W; }
static int hook_fb_height(void *ctx) { (void)ctx; return E2E_FB_H; }

static uint32_t hook_console_read(void *ctx, char *buf, size_t cap, size_t *out_len) {
    static const char line[] = "hadeed\n";
    static size_t pos;
    (void)ctx;
    if (buf == NULL || cap == 0U || out_len == NULL) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    size_t n = 0U;
    while (pos < sizeof(line) - 1U && n < cap) {
        buf[n++] = line[pos++];
    }
    *out_len = n;
    return WIN32_ERROR_SUCCESS;
}

#ifdef PE_FREESTANDING
/* ELF harness protect_memory backend. The entry code identity-maps the
 * first 1 GiB with writable 2 MiB pages and leaves NX/WP off, so real
 * enforcement means splitting the pool's 2 MiB pages into 4 KiB leaves
 * and enabling NX (EFER.NXE) and write-protect (CR0.WP). Only the guest
 * pool is valid user memory here; ranges outside it fail. */
#define E2E_PT_POOL_PAGES 8U
static uint64_t g_e2e_pt_pool[E2E_PT_POOL_PAGES][512]
    __attribute__((aligned(4096)));
static size_t g_e2e_pt_used;

#define E2E_PTE_PRESENT (1ULL << 0)
#define E2E_PTE_WRITE   (1ULL << 1)
#define E2E_PTE_USER    (1ULL << 2)
#define E2E_PTE_PS      (1ULL << 7)
#define E2E_PTE_NX      (1ULL << 63)
#define E2E_PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

static uint64_t *e2e_pd_slot(uint64_t va)
{
    uint64_t cr3;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    const uint64_t *pml4 =
        (const uint64_t *)(uintptr_t)(cr3 & E2E_PTE_ADDR_MASK);
    const uint64_t pml4e = pml4[(va >> 39) & 511ULL];
    if ((pml4e & E2E_PTE_PRESENT) == 0ULL) return NULL;
    const uint64_t *pdpt =
        (const uint64_t *)(uintptr_t)(pml4e & E2E_PTE_ADDR_MASK);
    const uint64_t pdpte = pdpt[(va >> 30) & 511ULL];
    if ((pdpte & E2E_PTE_PRESENT) == 0ULL ||
        (pdpte & E2E_PTE_PS) != 0ULL) return NULL;
    uint64_t *pd = (uint64_t *)(uintptr_t)(pdpte & E2E_PTE_ADDR_MASK);
    return &pd[(va >> 21) & 511ULL];
}

static void e2e_invlpg(uint64_t va)
{
    __asm__ volatile ("invlpg (%0)" :: "r"((uintptr_t)va) : "memory");
}

/* Leaf slot for va, splitting its 2 MiB page first when split is set.
 * Splitting is access-neutral: leaves inherit the large page's bits. */
static uint64_t *e2e_leaf_slot(uint64_t va, int split)
{
    uint64_t *pd_slot = e2e_pd_slot(va);
    if (pd_slot == NULL || (*pd_slot & E2E_PTE_PRESENT) == 0ULL) {
        return NULL;
    }
    const uint64_t pde = *pd_slot;
    if ((pde & E2E_PTE_PS) == 0ULL) {
        uint64_t *pt = (uint64_t *)(uintptr_t)(pde & E2E_PTE_ADDR_MASK);
        return &pt[(va >> 12) & 511ULL];
    }
    if (!split || g_e2e_pt_used >= E2E_PT_POOL_PAGES) return NULL;
    uint64_t *pt = g_e2e_pt_pool[g_e2e_pt_used++];
    const uint64_t base = pde & 0x000FFFFFFFE00000ULL;
    const uint64_t flags =
        pde & (E2E_PTE_PRESENT | E2E_PTE_WRITE | E2E_PTE_USER | E2E_PTE_NX);
    for (uint64_t i = 0ULL; i < 512ULL; ++i) {
        pt[i] = (base + i * 4096ULL) | flags;
    }
    *pd_slot = ((uint64_t)(uintptr_t)pt & E2E_PTE_ADDR_MASK) |
               E2E_PTE_PRESENT | E2E_PTE_WRITE | (pde & E2E_PTE_USER);
    e2e_invlpg(va);
    return &pt[(va >> 12) & 511ULL];
}

static int e2e_enable_nx(void)
{
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile ("cpuid"
                      : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                      : "a"(0x80000000U));
    if (eax < 0x80000001U) return -1;
    __asm__ volatile ("cpuid"
                      : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                      : "a"(0x80000001U));
    if ((edx & (1U << 20)) == 0U) return -1; /* no NX: cannot enforce */
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080U));
    if ((lo & (1U << 11)) == 0U) {
        lo |= (1U << 11); /* EFER.NXE */
        __asm__ volatile ("wrmsr" :: "a"(lo), "d"(hi), "c"(0xC0000080U));
    }
    return 0;
}

static void e2e_enable_wp(void)
{
    uint64_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    if ((cr0 & (1ULL << 16)) == 0ULL) {
        cr0 |= (1ULL << 16); /* CR0.WP: supervisor honors read-only */
        __asm__ volatile ("mov %0, %%cr0" :: "r"(cr0) : "memory");
    }
}

static uint32_t hook_protect_memory(void *ctx, uint64_t addr, uint64_t size,
                                    uint32_t protect)
{
    int writable, executable, present;
    (void)ctx;
    switch (protect) {
    case 0x01U: writable = 0; executable = 0; present = 0; break;
    case 0x02U: writable = 0; executable = 0; present = 1; break;
    case 0x04U: writable = 1; executable = 0; present = 1; break;
    case 0x20U: writable = 0; executable = 1; present = 1; break;
    case 0x40U: writable = 1; executable = 1; present = 1; break;
    default: return 50U; /* write-copy/execute-only/modifiers */
    }
    if (size == 0ULL || (addr & 0xFFFULL) != 0ULL ||
        (size & 0xFFFULL) != 0ULL) {
        return 87U;
    }
    const uint64_t pool_base = (uint64_t)(uintptr_t)g_e2e_pool_mem;
    if (addr < pool_base || addr - pool_base >= sizeof(g_e2e_pool_mem) ||
        size > sizeof(g_e2e_pool_mem) - (addr - pool_base)) {
        return 487U;
    }
    if (present && !executable && e2e_enable_nx() != 0) return 50U;
    if (present && !writable) e2e_enable_wp();

    /* First pass: prove every leaf exists, splitting large pages
     * (access-neutral), so a failure changes no access bits. */
    size_t splits = 0U;
    for (uint64_t va = addr & ~0x1FFFFFULL; va < addr + size;
         va += 0x200000ULL) {
        const uint64_t *pd_slot = e2e_pd_slot(va);
        if (pd_slot == NULL || (*pd_slot & E2E_PTE_PRESENT) == 0ULL) {
            return 487U;
        }
        if ((*pd_slot & E2E_PTE_PS) != 0ULL) ++splits;
    }
    if (splits > E2E_PT_POOL_PAGES - g_e2e_pt_used) return 8U;
    for (uint64_t va = addr; va < addr + size; va += 4096ULL) {
        const uint64_t *leaf = e2e_leaf_slot(va, 1);
        if (leaf == NULL || *leaf == 0ULL) return 487U;
    }
    for (uint64_t va = addr; va < addr + size; va += 4096ULL) {
        uint64_t *leaf = e2e_leaf_slot(va, 0);
        uint64_t entry = *leaf & ~(E2E_PTE_PRESENT | E2E_PTE_WRITE |
                                   E2E_PTE_NX);
        if (present) entry |= E2E_PTE_PRESENT;
        if (writable) entry |= E2E_PTE_WRITE;
        if (!executable) entry |= E2E_PTE_NX;
        *leaf = entry;
        e2e_invlpg(va);
    }
    return 0U;
}
#endif

static const win32_platform_hooks_t g_e2e_hooks = {
    NULL,
    hook_log_text,
    hook_console_write,
    hook_file_read,
    hook_fb_fill_rect,
    hook_fb_blit_pixels,
    hook_fb_text_out,
    hook_fb_width,
    hook_fb_height,
    NULL,
    NULL,
    NULL,  /* tick_ms: virtual clock, deterministic guest timing */
    NULL,  /* unix_ms */
    NULL,  /* sleep_ms */
    hook_console_read,  /* console_read: canned line, then EOF */
#ifdef PE_FREESTANDING
    hook_protect_memory,  /* ELF page-table backend above */
#else
    win32_host_protect_memory,
#endif
    NULL,  /* wait_input: no event source, GetMessage ends with WM_QUIT */
    NULL,  /* file_create, file_sync, file_delete, file_write: read-only files */
    NULL,
    NULL,
    NULL,
    NULL,  /* text_measure: an 8 by 16 cell */
    NULL,  /* mem_text_out, fb_restore, fb_read_row, wait_input_for, zone_minutes */
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,  /* path_info, dir_entry, dir_create: no directories */
    NULL,
    NULL
};

static int str_contains(const char *haystack, const char *needle) {
    const size_t nlen = w32_strlen(needle);
    if (nlen == 0U) return 1;
    for (size_t i = 0U; haystack[i] != '\0'; ++i) {
        size_t j = 0U;
        while (j < nlen && haystack[i + j] == needle[j]) ++j;
        if (j == nlen) return 1;
    }
    return 0;
}

static int run_cli_case(const uint8_t *pe, size_t size, int sse_enabled) {
    mem_pool_t pool;
    win32_runtime_t rt;
    uint64_t code = 0ULL;

    cap_reset();
    if (mem_pool_init(&pool, g_e2e_pool_mem, sizeof(g_e2e_pool_mem)) != ERR_OK) return 1;
    if (win32_runtime_init(&rt, &pool, &g_e2e_hooks, "test_cli.exe",
                           "test_cli.exe --probe", sse_enabled) != ERR_OK) return 2;
    if (win32_load_pe_image(&rt, pe, size) != ERR_OK) return 3;
    if (win32_dispatch_unresolved_count() != 0U) return 4;
    if (win32_run_pe_image(&rt, &code) != ERR_OK) return 5;
    if (code != 42ULL) return 6;
    if (!w32_streq(g_console_cap, "WIN32_PE64_CLI_HELLO\n")) return 7;

    /* Negative handle & CreateFileA/ReadFile/CloseHandle checks via kernel32 dispatch */
    const win32_export_entry_t *k32 = NULL;
    size_t k32_n = 0U;
    k32 = win32_kernel32_exports(&k32_n);
    win32_api_fn_t fn_create = NULL, fn_read = NULL, fn_close = NULL, fn_write = NULL;
    win32_api_fn_t fn_get_heap = NULL, fn_heap_alloc = NULL, fn_heap_realloc = NULL, fn_heap_free = NULL;
    for (size_t i = 0U; i < k32_n; ++i) {
        if (w32_streq(k32[i].proc_name, "CreateFileA")) fn_create = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "ReadFile")) fn_read = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "CloseHandle")) fn_close = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "WriteFile")) fn_write = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "GetProcessHeap")) fn_get_heap = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "HeapAlloc")) fn_heap_alloc = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "HeapReAlloc")) fn_heap_realloc = k32[i].fn;
        if (w32_streq(k32[i].proc_name, "HeapFree")) fn_heap_free = k32[i].fn;
    }
    if (!fn_create || !fn_read || !fn_close || !fn_write ||
        !fn_get_heap || !fn_heap_alloc || !fn_heap_realloc || !fn_heap_free) return 8;

    const uint64_t heap_h = fn_get_heap(NULL);
    if (heap_h == 0ULL) return 18;
    uint64_t ha_ovf[3] = { heap_h, WIN32_HEAP_ZERO_MEMORY, (uint64_t)(SIZE_MAX - 14U) };
    if (fn_heap_alloc(ha_ovf) != 0ULL || win32_get_last_error(&rt) != WIN32_ERROR_NOT_ENOUGH_MEMORY) return 18;
    uint64_t ha_ok[3] = { heap_h, WIN32_HEAP_ZERO_MEMORY, 32ULL };
    uint8_t *hptr = (uint8_t *)(uintptr_t)fn_heap_alloc(ha_ok);
    if (hptr == NULL) return 18;
    hptr[0] = 0x5AU;
    uint64_t hr_ovf1[4] = { heap_h, WIN32_HEAP_ZERO_MEMORY, (uint64_t)(uintptr_t)hptr, (uint64_t)(SIZE_MAX - 14U) };
    if (fn_heap_realloc(hr_ovf1) != 0ULL || win32_get_last_error(&rt) != WIN32_ERROR_NOT_ENOUGH_MEMORY) return 19;
    uint64_t hr_ovf2[4] = { heap_h, WIN32_HEAP_ZERO_MEMORY, (uint64_t)(uintptr_t)hptr, (uint64_t)SIZE_MAX };
    if (fn_heap_realloc(hr_ovf2) != 0ULL || win32_get_last_error(&rt) != WIN32_ERROR_NOT_ENOUGH_MEMORY) return 19;
    if (hptr[0] != 0x5AU) return 19;
    uint64_t hf_ok[3] = { heap_h, 0ULL, (uint64_t)(uintptr_t)hptr };
    if (fn_heap_free(hf_ok) != WIN32_TRUE) return 19;

    /* Sub-16-byte in-bucket and cross-bucket HeapReAlloc zeroing with dirty slack */
    uint64_t ha_small[3] = { heap_h, 0ULL, 5ULL };
    uint8_t *sptr = (uint8_t *)(uintptr_t)fn_heap_alloc(ha_small);
    if (sptr == NULL) return 20;
    for (size_t i = 0U; i < 5U; ++i) sptr[i] = (uint8_t)(0x10U + i);
    for (size_t i = 5U; i < 16U; ++i) sptr[i] = 0xA5U;
    uint64_t hr_grow12[4] = { heap_h, WIN32_HEAP_ZERO_MEMORY, (uint64_t)(uintptr_t)sptr, 12ULL };
    uint8_t *sptr12 = (uint8_t *)(uintptr_t)fn_heap_realloc(hr_grow12);
    if (sptr12 != sptr) return 20;
    for (size_t i = 0U; i < 5U; ++i) {
        if (sptr12[i] != (uint8_t)(0x10U + i)) return 20;
    }
    for (size_t i = 5U; i < 12U; ++i) {
        if (sptr12[i] != 0U) return 20;
    }
    /* Shrink 12 -> 5, dirty [5..9], then grow 5 -> 10 with HEAP_ZERO_MEMORY */
    for (size_t i = 5U; i < 12U; ++i) sptr12[i] = 0x5CU;
    uint64_t hr_shrink5[4] = { heap_h, 0ULL, (uint64_t)(uintptr_t)sptr12, 5ULL };
    if ((uint8_t *)(uintptr_t)fn_heap_realloc(hr_shrink5) != sptr12) return 21;
    uint64_t hr_grow10[4] = { heap_h, WIN32_HEAP_ZERO_MEMORY, (uint64_t)(uintptr_t)sptr12, 10ULL };
    uint8_t *sptr10 = (uint8_t *)(uintptr_t)fn_heap_realloc(hr_grow10);
    if (sptr10 != sptr12) return 21;
    for (size_t i = 0U; i < 5U; ++i) {
        if (sptr10[i] != (uint8_t)(0x10U + i)) return 21;
    }
    for (size_t i = 5U; i < 10U; ++i) {
        if (sptr10[i] != 0U) return 21;
    }
    /* Cross-bucket grow 5 -> 20 with HEAP_ZERO_MEMORY must zero [5..19] */
    for (size_t i = 5U; i < 16U; ++i) sptr10[i] = 0x7EU;
    if ((uint8_t *)(uintptr_t)fn_heap_realloc(hr_shrink5) != sptr10) return 22;
    uint64_t hr_grow20[4] = { heap_h, WIN32_HEAP_ZERO_MEMORY, (uint64_t)(uintptr_t)sptr10, 20ULL };
    uint8_t *sptr20 = (uint8_t *)(uintptr_t)fn_heap_realloc(hr_grow20);
    if (sptr20 == NULL) return 22;
    for (size_t i = 0U; i < 5U; ++i) {
        if (sptr20[i] != (uint8_t)(0x10U + i)) return 22;
    }
    for (size_t i = 5U; i < 20U; ++i) {
        if (sptr20[i] != 0U) return 22;
    }
    uint64_t hf_small[3] = { heap_h, 0ULL, (uint64_t)(uintptr_t)sptr20 };
    if (fn_heap_free(hf_small) != WIN32_TRUE) return 22;

    uint64_t bad_args[7] = { (uint64_t)(uintptr_t)"D:\\NOPE.TXT", WIN32_GENERIC_READ, 0, 0, WIN32_OPEN_EXISTING, 0, 0 };
    if (fn_create(bad_args) != WIN32_INVALID_HANDLE_VALUE) return 9;
    if (win32_get_last_error(&rt) != WIN32_ERROR_FILE_NOT_FOUND) return 10;

    uint64_t good_args[7] = { (uint64_t)(uintptr_t)"D:\\PIC.QOI", WIN32_GENERIC_READ, 0, 0, WIN32_OPEN_EXISTING, 0, 0 };
    const uint64_t fh = fn_create(good_args);
    if (fh == WIN32_INVALID_HANDLE_VALUE) return 11;

    uint8_t magic[4] = {0};
    uint32_t got = 0U;
    uint64_t rd_args[5] = { fh, (uint64_t)(uintptr_t)magic, 4ULL, (uint64_t)(uintptr_t)&got, 0ULL };
    if (fn_read(rd_args) != WIN32_TRUE || got != 4U) return 12;
    if (magic[0] != 'q' || magic[1] != 'o' || magic[2] != 'i' || magic[3] != 'f') return 13;

    uint32_t wr_n = 0U;
    uint64_t wr_args[5] = { fh, (uint64_t)(uintptr_t)magic, 4ULL, (uint64_t)(uintptr_t)&wr_n, 0ULL };
    if (fn_write(wr_args) != WIN32_FALSE) return 14; /* read-only handle must reject WriteFile */

    uint64_t cl_args[1] = { fh };
    if (fn_close(cl_args) != WIN32_TRUE) return 15;
    if (fn_close(cl_args) != WIN32_FALSE) return 16; /* double-close must fail */
    if (win32_get_last_error(&rt) != WIN32_ERROR_INVALID_HANDLE) return 17;

    return 0;
}

static int run_gui_case(const uint8_t *pe, size_t size, int sse_enabled,
                        uint64_t *out_checksum, size_t *out_non_bg) {
    mem_pool_t pool;
    win32_runtime_t rt;
    uint64_t code = 1ULL;

    cap_reset();
    g_e2e_canvas = olivec_canvas(g_e2e_fb_pixels, E2E_FB_W, E2E_FB_H, E2E_FB_W);
    olivec_fill(g_e2e_canvas, E2E_BG_ABGR);

    if (mem_pool_init(&pool, g_e2e_pool_mem, sizeof(g_e2e_pool_mem)) != ERR_OK) return 20;
    if (win32_runtime_init(&rt, &pool, &g_e2e_hooks, "test_gui.exe",
                           "test_gui.exe", sse_enabled) != ERR_OK) return 21;
    if (win32_load_pe_image(&rt, pe, size) != ERR_OK) return 22;
    if (win32_dispatch_unresolved_count() != 0U) return 23;
    if (win32_run_pe_image(&rt, &code) != ERR_OK) return 24;
    if (code != 0ULL) return 25;

    /* The window is at (100, 80); its frame puts the client area at (101, 111).
       The filled rect (-10, 10, 110, 70) is clipped there: the frame and what is
       left of it keep their pixels. */
    enum { CX = 100 + 1, CY = 80 + 1 + 30 };
    if (OLIVEC_PIXEL(g_e2e_canvas, 99, CY + 10) != E2E_BG_ABGR) return 26;
    if (OLIVEC_PIXEL(g_e2e_canvas, 100, CY + 10) == 0xFF2030C0U) return 26;
    if (OLIVEC_PIXEL(g_e2e_canvas, CX, CY + 10) != 0xFF2030C0U) return 27;
    if (OLIVEC_PIXEL(g_e2e_canvas, CX + 109, CY + 69) != 0xFF2030C0U) return 28;

    /* Decode QOI fixture with Hadeed media_decode and verify pixel-for-pixel match with BitBlt at client (200, 40). */
    uint8_t qoi[14 + 48 * 2 * 5 + 8];
    size_t qoi_len = 0U;
    build_qoi_fixture(qoi, &qoi_len);
    if (media_probe(qoi, qoi_len) == NULL) return 29;
    static uint32_t qoi_pixels[64 * 48];
    struct media_surface surf = {
        (unsigned char *)qoi_pixels, sizeof(qoi_pixels), 64U * sizeof(uint32_t), 0U, 0U
    };
    if (media_decode(qoi, qoi_len, &surf) != MEDIA_OK || surf.width != 64U || surf.height != 48U) {
        return 30;
    }
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 64; ++x) {
            if (OLIVEC_PIXEL(g_e2e_canvas, CX + 200 + x, CY + 40 + y) != qoi_pixels[y * 64 + x]) {
                return 31;
            }
        }
    }

    /* Verify BiDi TextOutA painted ink pixels inside the text bounding region. */
    size_t ink_pixels = 0U;
    for (int y = CY + 140; y < CY + 168; ++y) {
        for (int x = CX + 24; x < CX + 320; ++x) {
            if (OLIVEC_PIXEL(g_e2e_canvas, x, y) != 0xFFF0EAE6U) {
                ++ink_pixels;
            }
        }
    }
    if (ink_pixels < 50U) return 32;

    /* Negative test: unsupported BitBlt ROP must return FALSE and set WIN32_ERROR_NOT_SUPPORTED. */
    size_t g32_n = 0U;
    const win32_export_entry_t *g32 = win32_gdi32_exports(&g32_n);
    win32_api_fn_t fn_blt = NULL;
    for (size_t i = 0U; i < g32_n; ++i) {
        if (w32_streq(g32[i].proc_name, "BitBlt")) fn_blt = g32[i].fn;
    }
    if (fn_blt == NULL) return 33;
    const uint64_t bad_blt[9] = { 0, 0, 0, 10, 10, 0, 0, 0, 0x00550009ULL };
    win32_log_fn saved_log = g_ext_log;
    const size_t log_before = g_log_len;
    g_ext_log = NULL;
    const uint64_t bad_result = fn_blt(bad_blt);
    g_ext_log = saved_log;
    if (bad_result != WIN32_FALSE || win32_get_last_error(&rt) != WIN32_ERROR_NOT_SUPPORTED ||
        !str_contains(g_log_cap + log_before, "WIN32_GDI_ERROR unsupported BitBlt ROP")) {
        return 34;
    }

    uint64_t hash = 14695981039346656037ULL;
    size_t non_bg = 0U;
    for (size_t i = 0U; i < (size_t)(E2E_FB_W * E2E_FB_H); ++i) {
        const uint32_t px = g_e2e_fb_pixels[i];
        if (px != E2E_BG_ABGR) ++non_bg;
        hash ^= (uint64_t)px;
        hash *= 1099511628211ULL;
    }
    *out_checksum = hash;
    *out_non_bg = non_bg;
    return 0;
}

static int run_trap_case(const uint8_t *pe, size_t size, int sse_enabled) {
    mem_pool_t pool;
    win32_runtime_t rt;
    uint64_t code = 0ULL;

    cap_reset();
    if (mem_pool_init(&pool, g_e2e_pool_mem, sizeof(g_e2e_pool_mem)) != ERR_OK) return 40;
    if (win32_runtime_init(&rt, &pool, &g_e2e_hooks, "test_unresolved.exe",
                           "test_unresolved.exe", sse_enabled) != ERR_OK) return 41;
    if (win32_load_pe_image(&rt, pe, size) != ERR_OK) return 42;
    if (win32_dispatch_unresolved_count() != 1U) return 43;
    win32_dispatch_dump_unresolved();
    if (!str_contains(g_log_cap, "WIN32_UNRESOLVED_API") ||
        !str_contains(g_log_cap, "TotallyFakeApiThatDoesNotExist")) {
        return 44;
    }

    const int rc = win32_run_pe_image(&rt, &code);
    if (rc != ERR_IMPORT_UNRESOLVED) return 45;
    if (!rt.trapped || code != 127ULL) return 46;
    if (win32_get_last_error(&rt) != WIN32_ERROR_PROC_NOT_FOUND) return 47;
    if (!str_contains(g_log_cap, "WIN32_TRAP_UNRESOLVED_API") ||
        !str_contains(g_log_cap, "kernel32.dll") ||
        !str_contains(g_log_cap, "TotallyFakeApiThatDoesNotExist")) {
        return 48;
    }
    return 0;
}

int compat_win32_self_test(
    const uint8_t *cli_pe, size_t cli_sz,
    const uint8_t *gui_pe, size_t gui_sz,
    const uint8_t *trap_pe, size_t trap_sz,
    int sse_enabled,
    win32_log_fn log_fn,
    uint64_t *out_fb_hash,
    size_t *out_fb_non_bg
) {
    g_ext_log = log_fn;
    int rc = run_cli_case(cli_pe, cli_sz, sse_enabled);
    if (rc != 0) return rc;
    if (log_fn != NULL) log_fn("WIN32_CLI_TEST=PASS\n");

    uint64_t fb_hash = 0ULL;
    size_t non_bg = 0U;
    rc = run_gui_case(gui_pe, gui_sz, sse_enabled, &fb_hash, &non_bg);
    if (rc != 0) return rc;
    if (out_fb_hash != NULL) *out_fb_hash = fb_hash;
    if (out_fb_non_bg != NULL) *out_fb_non_bg = non_bg;
    if (log_fn != NULL) log_fn("WIN32_GUI_TEST=PASS\n");

    rc = run_trap_case(trap_pe, trap_sz, sse_enabled);
    if (rc != 0) return rc;
    if (log_fn != NULL) log_fn("WIN32_TRAP_TEST=PASS\n");
    return 0;
}

#ifndef PE_FREESTANDING
static int read_entire_file(const char *path, uint8_t **out_buf, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    const long sz = ftell(f);
    if (sz <= 0 || sz > 16L * 1024L * 1024L || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1U, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out_buf = buf;
    *out_size = (size_t)sz;
    return 0;
}

static int write_ppm_fb(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", E2E_FB_W, E2E_FB_H);
    for (int y = 0; y < E2E_FB_H; ++y) {
        for (int x = 0; x < E2E_FB_W; ++x) {
            const uint32_t abgr = OLIVEC_PIXEL(g_e2e_canvas, x, y);
            const uint8_t rgb[3] = {
                (uint8_t)(abgr & 0xFFU),
                (uint8_t)((abgr >> 8U) & 0xFFU),
                (uint8_t)((abgr >> 16U) & 0xFFU)
            };
            if (fwrite(rgb, 1U, 3U, f) != 3U) {
                fclose(f);
                return -1;
            }
        }
    }
    return fclose(f) == 0 ? 0 : -1;
}

static void host_log_fn(const char *s) {
    fputs(s, stderr);
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s test_cli.exe test_gui.exe test_unresolved.exe [--fb-out out.ppm]\n", argv[0]);
        return 2;
    }
    const char *fb_out = NULL;
    for (int i = 4; i < argc; ++i) {
        if (strcmp(argv[i], "--fb-out") == 0 && (i + 1) < argc) {
            fb_out = argv[++i];
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    uint8_t *cli_pe = NULL, *gui_pe = NULL, *trap_pe = NULL;
    size_t cli_sz = 0U, gui_sz = 0U, trap_sz = 0U;
    if (read_entire_file(argv[1], &cli_pe, &cli_sz) != 0 ||
        read_entire_file(argv[2], &gui_pe, &gui_sz) != 0 ||
        read_entire_file(argv[3], &trap_pe, &trap_sz) != 0) {
        fprintf(stderr, "failed to read input PE32+ fixture(s)\n");
        free(cli_pe); free(gui_pe); free(trap_pe);
        return 1;
    }

    uint64_t fb_hash = 0ULL;
    size_t non_bg = 0U;
    const int rc = compat_win32_self_test(
        cli_pe, cli_sz, gui_pe, gui_sz, trap_pe, trap_sz,
        1, host_log_fn, &fb_hash, &non_bg);

    if (rc == 0 && fb_out != NULL) {
        if (write_ppm_fb(fb_out) != 0) {
            fprintf(stderr, "failed to write %s\n", fb_out);
            free(cli_pe); free(gui_pe); free(trap_pe);
            return 1;
        }
    }

    free(cli_pe);
    free(gui_pe);
    free(trap_pe);

    if (rc != 0) {
        fprintf(stderr, "WIN32_E2E_TEST=FAIL code=%d\n", rc);
        return 1;
    }
    printf("WIN32_E2E_SUMMARY fb_non_bg=%zu fb_fnv1a=0x%016llx\n",
           non_bg, (unsigned long long)fb_hash);
    return 0;
}
#endif
