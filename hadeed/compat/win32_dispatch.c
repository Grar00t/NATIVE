/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"
#include "kernel32_extra.h"

typedef struct {
    const win32_export_entry_t *entry;
    uint32_t                    diag_index;
} win32_slot_binding_t;

static win32_runtime_t      *g_active_rt = NULL;
static win32_slot_binding_t  g_slots[WIN32_MAX_IMPORT_SLOTS];
static uint32_t              g_slot_count = 0U;
static win32_import_diag_t   g_diags[WIN32_MAX_IMPORT_DIAG];
static uint32_t              g_diag_count = 0U;
static uint32_t              g_unresolved_slots[WIN32_MAX_UNRESOLVED_SLOTS];
static uint32_t              g_unresolved_count = 0U;
static win32_last_shim_t     g_last_shim;

#define WIN32_MAX_DISK_DLLS 16U
typedef struct {
    int               loaded;
    int               loading;
    uint32_t          ref_count;
    char              name[64];
    char              path[260];
    pe_loaded_image_t image;
} win32_disk_dll_t;

static win32_disk_dll_t g_disk_dlls[WIN32_MAX_DISK_DLLS];
static int              g_disk_dll_cycle_detected = 0;

static int win32_apply_image_permissions(const win32_runtime_t *rt, const pe_loaded_image_t *img)
{
    if (rt == NULL || rt->hooks == NULL || rt->hooks->protect_memory == NULL ||
        img == NULL || img->image_base == NULL) {
        return ERR_OK;
    }
    for (uint32_t p = 0U; p < img->permissions.count; ++p) {
        const uint8_t f = img->permissions.flags[p];
        uint32_t prot = 0x01U; /* PAGE_NOACCESS */
        if ((f & PE_PERM_EXEC) != 0U) {
            prot = ((f & PE_PERM_WRITE) != 0U) ? 0x40U : 0x20U;
        } else if ((f & PE_PERM_WRITE) != 0U) {
            prot = 0x04U;
        } else if ((f & PE_PERM_READ) != 0U) {
            prot = 0x02U;
        }
        if (rt->hooks->protect_memory(rt->hooks->ctx,
                                      (uint64_t)(uintptr_t)(img->image_base + (size_t)p * PE_PERM_PAGE_SIZE),
                                      PE_PERM_PAGE_SIZE, prot) != WIN32_ERROR_SUCCESS) {
            return ERR_PROTECT_FAILED;
        }
    }
    return ERR_OK;
}

static const char *win32_dll_basename(const char *p)
{
    const char *base = p;
    if (p == NULL) return "";
    for (; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    return base;
}

static int win32_disk_dll_reader(void *ctx, const char *dll_name, uint8_t *buf, size_t cap, size_t *out_size)
{
    win32_runtime_t *rt = (win32_runtime_t *)ctx;
    if (rt == NULL || rt->hooks == NULL || rt->hooks->file_read == NULL || dll_name == NULL) {
        return ERR_INVALID_ARG;
    }
    char cand[260];
    static const char *const prefixes[] = { "", "D:\\", "C:\\" };
    const size_t nlen = w32_strlen(dll_name);
    int has_ext = 0;
    for (size_t i = nlen; i > 0U; --i) {
        if (dll_name[i - 1U] == '\\' || dll_name[i - 1U] == '/') break;
        if (dll_name[i - 1U] == '.') { has_ext = 1; break; }
    }
    for (size_t p = 0U; p < 3U; ++p) {
        if (p > 0U && nlen >= 2U && dll_name[1] == ':') continue;
        for (int add_dll = 0; add_dll < (has_ext ? 1 : 2); ++add_dll) {
            size_t pos = 0U;
            const char *pre = prefixes[p];
            while (*pre != '\0' && pos + 1U < sizeof(cand)) cand[pos++] = *pre++;
            for (size_t k = 0U; dll_name[k] != '\0' && pos + 1U < sizeof(cand); ++k)
                cand[pos++] = dll_name[k];
            if (add_dll) {
                static const char ext[] = ".dll";
                for (size_t k = 0U; ext[k] != '\0' && pos + 1U < sizeof(cand); ++k)
                    cand[pos++] = ext[k];
            }
            cand[pos] = '\0';
            size_t got = 0U;
            if (rt->hooks->file_read(rt->hooks->ctx, cand, buf, cap, &got) == WIN32_ERROR_SUCCESS &&
                got > 0U && got <= cap) {
                if (out_size != NULL) *out_size = got;
                return ERR_OK;
            }
        }
    }
    return ERR_MODULE_NOT_FOUND;
}

static int win32_is_disk_dll_loading(const char *dll_name)
{
    if (dll_name == NULL || dll_name[0] == '\0') return 0;
    const char *base = win32_dll_basename(dll_name);
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        if (g_disk_dlls[i].loading &&
            (w32_strieq(g_disk_dlls[i].name, base) || w32_strieq(g_disk_dlls[i].path, dll_name))) {
            return 1;
        }
    }
    return 0;
}

uint64_t win32_load_disk_dll(win32_runtime_t *rt, const char *dll_name)
{
    if (rt == NULL || rt->pool == NULL || rt->hooks == NULL || rt->hooks->file_read == NULL ||
        dll_name == NULL || dll_name[0] == '\0') {
        return 0ULL;
    }
    const char *base = win32_dll_basename(dll_name);
    int any_loading = 0;
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        if (g_disk_dlls[i].loading) {
            any_loading = 1;
            if (w32_strieq(g_disk_dlls[i].name, base) || w32_strieq(g_disk_dlls[i].path, dll_name)) {
                g_disk_dll_cycle_detected = 1;
                return 0ULL;
            }
        } else if (g_disk_dlls[i].loaded &&
                   (w32_strieq(g_disk_dlls[i].name, base) || w32_strieq(g_disk_dlls[i].path, dll_name))) {
            ++g_disk_dlls[i].ref_count;
            return (uint64_t)(uintptr_t)g_disk_dlls[i].image.image_base;
        }
    }
    if (!any_loading) {
        g_disk_dll_cycle_detected = 0;
    }
    uint32_t slot = WIN32_MAX_DISK_DLLS;
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        if (!g_disk_dlls[i].loaded && !g_disk_dlls[i].loading) { slot = i; break; }
    }
    if (slot == WIN32_MAX_DISK_DLLS) return 0ULL;

    win32_disk_dll_t *d = &g_disk_dlls[slot];
    memset(d, 0, sizeof(*d));
    d->loading = 1;
    w32_strlcpy(d->name, base, sizeof(d->name));
    w32_strlcpy(d->path, dll_name, sizeof(d->path));

    pe_loaded_image_t img;
    memset(&img, 0, sizeof(img));
    if (pe_load_dll_on_disk(dll_name, win32_disk_dll_reader, rt, rt->pool,
                            win32_import_resolver, rt, &img) != ERR_OK) {
        memset(d, 0, sizeof(*d));
        if (!any_loading) g_disk_dll_cycle_detected = 0;
        return 0ULL;
    }
    if (win32_apply_image_permissions(rt, &img) != ERR_OK) {
        memset(d, 0, sizeof(*d));
        if (!any_loading) g_disk_dll_cycle_detected = 0;
        return 0ULL;
    }
    d->loading = 0;
    d->loaded = 1;
    d->ref_count = 1U;
    d->image = img;
    if (!any_loading) g_disk_dll_cycle_detected = 0;

    if (img.entry_point_rva != 0U) {
        const void *entry = img.image_base + img.entry_point_rva;
        const uint64_t ok = win32_call_guest(entry, (uint64_t)(uintptr_t)img.image_base, 1ULL, 0ULL, 0ULL);
        if (ok == 0ULL) {
            memset(d, 0, sizeof(*d));
            return 0ULL;
        }
    }
    return (uint64_t)(uintptr_t)img.image_base;
}

int win32_is_disk_dll_handle(uint64_t handle)
{
    if (handle == 0ULL) return 0;
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        if (g_disk_dlls[i].loaded &&
            (uint64_t)(uintptr_t)g_disk_dlls[i].image.image_base == handle) {
            return 1;
        }
    }
    return 0;
}

const char *win32_disk_dll_path(uint64_t handle)
{
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        if (g_disk_dlls[i].loaded &&
            (uint64_t)(uintptr_t)g_disk_dlls[i].image.image_base == handle) {
            return g_disk_dlls[i].path;
        }
    }
    return NULL;
}

int win32_free_disk_dll(win32_runtime_t *rt, uint64_t handle)
{
    (void)rt;
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        win32_disk_dll_t *d = &g_disk_dlls[i];
        if (d->loaded && (uint64_t)(uintptr_t)d->image.image_base == handle) {
            if (d->ref_count > 1U) {
                --d->ref_count;
                return 1;
            }
            if (d->image.entry_point_rva != 0U) {
                const void *entry = d->image.image_base + d->image.entry_point_rva;
                (void)win32_call_guest(entry, handle, 0ULL, 0ULL, 0ULL);
            }
            d->loaded = 0;
            d->ref_count = 0U;
            return 1;
        }
    }
    return 0;
}

void *win32_disk_dll_proc(win32_runtime_t *rt, uint64_t handle, const char *func_name, uint32_t ordinal)
{
    (void)rt;
    for (uint32_t i = 0U; i < WIN32_MAX_DISK_DLLS; ++i) {
        const win32_disk_dll_t *d = &g_disk_dlls[i];
        if (!d->loaded || (uint64_t)(uintptr_t)d->image.image_base != handle) continue;
        void *addr = NULL;
        const char *fwd = NULL;
        if (pe_find_export(&d->image, func_name, 0xFFFFU, ordinal, &addr, &fwd) == ERR_OK &&
            addr != NULL) {
            return addr;
        }
        return NULL;
    }
    return NULL;
}

#define WIN32_MAX_PROTECT_RANGES 64U
static win32_protect_range_t g_protect_ranges[WIN32_MAX_PROTECT_RANGES];
static size_t                g_protect_range_count;

int win32_protect_valid(uint32_t protect)
{
    const uint32_t modifiers = 0x100U | 0x200U | 0x400U;
    if (protect & ~(0xFFU | modifiers)) return 0;
    if ((protect & 0x200U) && (protect & 0x400U)) return 0;
    switch (protect & 0xFFU) {
    case 0x01U: case 0x02U: case 0x04U: case 0x08U:
    case 0x10U: case 0x20U: case 0x40U: case 0x80U:
        return 1;
    default:
        return 0;
    }
}

static int protect_range_same_meta(const win32_protect_range_t *a,
                                   const win32_protect_range_t *b)
{
    return a->protect == b->protect && a->state == b->state &&
           a->type == b->type &&
           a->allocation_base == b->allocation_base &&
           a->allocation_protect == b->allocation_protect;
}

static int protect_ranges_touch(const win32_protect_range_t *a, const win32_protect_range_t *b)
{
    return protect_range_same_meta(a, b) &&
           (a->base + a->size == b->base || b->base + b->size == a->base);
}

/* Whether record can store range: how many records are left once what it
 * covers is cut out of the others, and whether it then joins a neighbour. */
int win32_protect_track_mergeable(const win32_protect_range_t *range)
{
    size_t left = 0U;
    int joins = 0;
    if (range == NULL || range->base == 0ULL || range->size == 0ULL)
        return 0;
    const uint64_t end = range->base + range->size;
    for (size_t i = 0U; i < g_protect_range_count; ++i) {
        const win32_protect_range_t *r = &g_protect_ranges[i];
        const uint64_t r_end = r->base + r->size;
        if (r_end <= range->base || r->base >= end) {
            ++left;
            joins |= protect_ranges_touch(r, range);
        } else {
            left += (size_t)(r->base < range->base) + (size_t)(r_end > end);
        }
    }
    return left + (joins ? 0U : 1U) <= WIN32_MAX_PROTECT_RANGES;
}

/* One record at most covers a page: the new one replaces what it overlaps, so
 * a change to a whole region also changes the pages recorded one by one. */
void win32_protect_track_record(const win32_protect_range_t *range)
{
    const uint64_t end = range->base + range->size;
    if (!win32_protect_track_mergeable(range))
        return;
    size_t kept = 0U, tails = 0U;
    win32_protect_range_t tail = { 0 };
    for (size_t i = 0U; i < g_protect_range_count; ++i) {
        win32_protect_range_t r = g_protect_ranges[i];
        const uint64_t r_end = r.base + r.size;
        if (r_end > range->base && r.base < end) {
            if (r_end > end) {              /* at most one record reaches past the end */
                tail = r;
                tail.base = end;
                tail.size = r_end - end;
                tails = 1U;
            }
            if (r.base >= range->base)
                continue;
            r.size = range->base - r.base;
        }
        g_protect_ranges[kept++] = r;
    }
    if (tails != 0U)
        g_protect_ranges[kept++] = tail;
    g_protect_range_count = kept;
    for (size_t i = 0U; i < kept; ++i) {
        win32_protect_range_t *r = &g_protect_ranges[i];
        if (!protect_ranges_touch(r, range))
            continue;
        if (range->base < r->base)
            r->base = range->base;
        r->size += range->size;
        return;
    }
    g_protect_ranges[g_protect_range_count++] = *range;
}

int win32_protect_track_find(uint64_t addr, win32_protect_range_t *out_range)
{
    size_t i = g_protect_range_count;
    while (i > 0U) {
        --i;
        if (addr >= g_protect_ranges[i].base &&
            addr - g_protect_ranges[i].base < g_protect_ranges[i].size) {
            if (out_range != NULL)
                *out_range = g_protect_ranges[i];
            return 1;
        }
    }
    return 0;
}

void win32_protect_track_reset(void)
{
    g_protect_range_count = 0U;
}

static uint32_t rd_u32_le(const uint8_t *p) {
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

static uint64_t rd_u64_le(const uint8_t *p) {
    return ((uint64_t)rd_u32_le(p)) | ((uint64_t)rd_u32_le(p + 4U) << 32U);
}

#ifdef PE_FREESTANDING
static uint64_t rdmsr_u64(uint32_t msr) {
    uint32_t lo = 0U, hi = 0U;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32U) | (uint64_t)lo;
}

static void wrmsr_u64(uint32_t msr, uint64_t val) {
    const uint32_t lo = (uint32_t)(val & 0xFFFFFFFFU);
    const uint32_t hi = (uint32_t)(val >> 32U);
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"(lo), "d"(hi));
}

int win32_bind_teb_gs(const WIN32_TEB *teb, uint64_t *out_prev_gs) {
    if (teb == NULL) {
        return -1;
    }
    if (out_prev_gs != NULL) {
        *out_prev_gs = rdmsr_u64(0xC0000101U);
    }
    wrmsr_u64(0xC0000101U, (uint64_t)(uintptr_t)teb);
    return 0;
}

void win32_restore_gs(uint64_t prev_gs) {
    wrmsr_u64(0xC0000101U, prev_gs);
}
#else
static long host_arch_prctl(int code, unsigned long addr) {
    long ret = 0;
    __asm__ volatile (
        "syscall"
        : "=a"(ret)
        : "a"(158L), "D"((long)code), "S"(addr)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static long host_mprotect(void *addr, size_t len, int prot) {
    long ret = 0;
    __asm__ volatile (
        "syscall"
        : "=a"(ret)
        : "a"(10L), "D"(addr), "S"(len), "d"((long)prot)
        : "rcx", "r11", "memory"
    );
    return ret;
}

uint32_t win32_host_protect_memory(void *ctx, uint64_t addr, uint64_t size,
                                   uint32_t protect)
{
    int prot;
    (void)ctx;
    switch (protect) {
    case 0x01U: prot = 0; break; /* PAGE_NOACCESS */
    case 0x02U: prot = 1; break; /* PAGE_READONLY */
    case 0x04U: prot = 3; break; /* PAGE_READWRITE */
    case 0x20U: prot = 5; break; /* PAGE_EXECUTE_READ */
    case 0x40U: prot = 7; break; /* PAGE_EXECUTE_READWRITE */
    default: return 50U; /* write-copy/execute-only/modifiers: not enforced */
    }
    if (host_mprotect((void *)(uintptr_t)addr, (size_t)size, prot) != 0L)
        return 487U; /* ERROR_INVALID_ADDRESS */
    return 0U;
}

int win32_bind_teb_gs(const WIN32_TEB *teb, uint64_t *out_prev_gs) {
    unsigned long prev = 0UL;
    if (teb == NULL) {
        return -1;
    }
    if (host_arch_prctl(0x1004, (unsigned long)(uintptr_t)&prev) != 0L) {
        prev = 0UL;
    }
    if (out_prev_gs != NULL) {
        *out_prev_gs = (uint64_t)prev;
    }
    if (host_arch_prctl(0x1001, (unsigned long)(uintptr_t)teb) != 0L) {
        return -1;
    }
    return 0;
}

void win32_restore_gs(uint64_t prev_gs) {
    (void)host_arch_prctl(0x1001, (unsigned long)prev_gs);
}
#endif

void win32_runtime_set_active(win32_runtime_t *rt) {
    g_active_rt = rt;
}

win32_runtime_t *win32_runtime_active(void) {
    return g_active_rt;
}

void win32_set_last_error(win32_runtime_t *rt, uint32_t err) {
    if (rt == NULL) {
        return;
    }
    rt->last_error = err;
    if (rt->teb != NULL) {
        rt->teb->LastErrorValue = err;
    }
}

uint32_t win32_get_last_error(const win32_runtime_t *rt) {
    if (rt == NULL) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    return (rt->teb != NULL) ? rt->teb->LastErrorValue : rt->last_error;
}

static const win32_export_entry_t *lookup_in_table(
    const win32_export_entry_t *tbl,
    size_t                      count,
    const char                 *dll_name,
    const char                 *func_name,
    uint64_t                    ordinal
) {
    for (size_t i = 0U; i < count; ++i) {
        if (dll_name != NULL && !w32_strieq(tbl[i].dll_name, dll_name)) {
            continue;
        }
        if (func_name != NULL) {
            if (w32_streq(tbl[i].proc_name, func_name)) {
                return &tbl[i];
            }
        } else if (tbl[i].ordinal != 0U && (uint64_t)tbl[i].ordinal == ordinal) {
            return &tbl[i];
        }
    }
    return NULL;
}

/* What an import points at itself, without a call bridge: C library data, or
 * machine code for the guest. */
static void *win32_direct_import(const char *dll_name, const char *func_name)
{
    void *data = win32_msvcrt_lookup_data(dll_name, func_name);
    if (data == NULL) data = (void *)(uintptr_t)win32_msvcp60_lookup_data(dll_name, func_name);
    return data != NULL ? data : (void *)(uintptr_t)win32_native_export(dll_name, func_name);
}

static const win32_export_entry_t *win32_lookup_export(
    const char *dll_name,
    const char *func_name,
    uint64_t    ordinal
) {
    size_t n = 0U;
    const win32_export_entry_t *tbl = NULL;
    const win32_export_entry_t *hit = NULL;

    tbl = win32_kernel32_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_kernel32_extra_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_user32_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_user32_text_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_gdi32_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_msvcrt_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_more_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_extra_dlls1_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_shlwapi_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_shell32_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_msvcp60_exports(&n);
    hit = lookup_in_table(tbl, n, dll_name, func_name, ordinal);
    if (hit != NULL) {
        return hit;
    }

    tbl = win32_media_net_exports(&n);
    return lookup_in_table(tbl, n, dll_name, func_name, ordinal);
}

uint64_t win32_call_export(const char *dll_name, const char *func_name, const uint64_t *args)
{
    static const uint64_t none[WIN32_MAX_TRAMP_ARGS];
    const win32_export_entry_t *e = win32_lookup_export(dll_name, func_name, 0ULL);
    return e != NULL ? e->fn(args != NULL ? args : none) : 0ULL;
}

static void *win32_bind_resolved_export(
    const char                 *dll_name,
    const char                 *func_name,
    uint64_t                    ordinal,
    const win32_export_entry_t *exp,
    int                        *error
) {
    if (error == NULL) {
        return NULL;
    }
    if (g_slot_count >= WIN32_MAX_IMPORT_SLOTS || g_diag_count >= WIN32_MAX_IMPORT_DIAG) {
        *error = 1;
        return NULL;
    }
    const uint32_t slot = g_slot_count++;
    const uint32_t d_idx = g_diag_count++;
    win32_import_diag_t *d = &g_diags[d_idx];
    w32_strlcpy(d->dll_name, dll_name, sizeof(d->dll_name));
    if (func_name != NULL) {
        w32_strlcpy(d->func_name, func_name, sizeof(d->func_name));
        d->is_ordinal = 0U;
    } else {
        d->func_name[0] = '\0';
        d->is_ordinal = 1U;
    }
    d->ordinal = ordinal;
    d->slot = slot;
    d->resolved = 1U;
    g_slots[slot].entry = exp;
    g_slots[slot].diag_index = d_idx;
    *error = 0;
    return win32_get_thunk_ptr(slot);
}

int win32_runtime_init(
    win32_runtime_t              *rt,
    mem_pool_t                   *pool,
    const win32_platform_hooks_t *hooks,
    const char                   *module_name,
    const char                   *cmdline,
    int                           sse_enabled
) {
    void *ptr = NULL;
    int rc = ERR_OK;

    if (rt == NULL || pool == NULL) {
        return ERR_INVALID_ARG;
    }
    memset(rt, 0, sizeof(*rt));
    rt->pool = pool;
    rt->hooks = hooks;
    w32_strlcpy(rt->module_name, (module_name != NULL) ? module_name : "app.exe",
                sizeof(rt->module_name));

    /* A previous guest in this pool may have left pages inaccessible or
     * read-only (reserve/release/decommit, section protections). The new
     * runtime owns the whole pool, so restore every fully-contained page
     * to RWX before the first allocation writes into it. The loader and
     * VirtualAlloc reapply real protections from there. */
    if (hooks != NULL && hooks->protect_memory != NULL) {
        const uint64_t restore_size =
            (uint64_t)pool->capacity & ~0xFFFULL;
        if (restore_size != 0ULL &&
            hooks->protect_memory(hooks->ctx,
                                  (uint64_t)(uintptr_t)pool->base,
                                  restore_size, 0x40U) != 0U) {
            return ERR_PROTECT_FAILED;
        }
    }
    win32_protect_track_reset();

    win32_trampoline_sse = sse_enabled ? 1U : 0U;

    rc = mem_pool_alloc_zero(pool, sizeof(WIN32_TEB), 64U, &ptr);
    if (rc != ERR_OK) {
        return rc;
    }
    rt->teb = (WIN32_TEB *)ptr;

    rc = mem_pool_alloc_zero(pool, sizeof(WIN32_PEB), 64U, &ptr);
    if (rc != ERR_OK) {
        return rc;
    }
    rt->peb = (WIN32_PEB *)ptr;

    const char *cl = (cmdline != NULL) ? cmdline : rt->module_name;
    const size_t cl_len = w32_strlen(cl) + 1U;
    rc = mem_pool_alloc_zero(pool, cl_len, 16U, &ptr);
    if (rc != ERR_OK) {
        return rc;
    }
    rt->cmdline_ptr = (char *)ptr;
    memcpy(rt->cmdline_ptr, cl, cl_len);

    rt->teb->Self = (uint64_t)(uintptr_t)rt->teb;
    rt->teb->ProcessEnvironmentBlock = (uint64_t)(uintptr_t)rt->peb;
    rt->teb->LastErrorValue = 0U;
    rt->peb->ProcessHeap = 0x00000000BEEF0001ULL;

    g_slot_count = 0U;
    g_diag_count = 0U;
    g_unresolved_count = 0U;
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_diags, 0, sizeof(g_diags));
    memset(g_unresolved_slots, 0, sizeof(g_unresolved_slots));
    memset(&g_last_shim, 0, sizeof(g_last_shim));
    memset(g_disk_dlls, 0, sizeof(g_disk_dlls));
    g_disk_dll_cycle_detected = 0;

    g_active_rt = rt;
    win32_protect_track_reset();
    win32_kernel32_reset(rt);
    win32_kernel32_extra_reset();
    win32_user32_gdi_reset(rt);
    win32_msvcrt_reset(rt);
    win32_msvcp60_reset();
    win32_media_net_reset();
    return ERR_OK;
}

void *win32_import_resolver(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint16_t    hint,
    uint64_t    ordinal,
    int        *error
) {
    win32_runtime_t *rt = (win32_runtime_t *)ctx;
    (void)hint;

    if (error == NULL || rt == NULL || dll_name == NULL) {
        if (error != NULL) {
            *error = 1;
        }
        return NULL;
    }

    if (dll_name != NULL && func_name != NULL) {
        void *data_ptr = win32_direct_import(dll_name, func_name);
        if (data_ptr != NULL) {
            if (error != NULL) {
                *error = 0;
            }
            win32_module_note_import(dll_name);
            return data_ptr;
        }
    }

    const win32_export_entry_t *exp = win32_lookup_export(dll_name, func_name, ordinal);
    if (exp != NULL) {
        void *thunk = win32_bind_resolved_export(dll_name, func_name, ordinal, exp, error);
        if (thunk != NULL) {
            win32_module_note_import(dll_name);
        }
        return thunk;
    }

    /* Fall back to loading an on-disk PE32+ .dll and resolving its export table. */
    if (rt->hooks != NULL && rt->hooks->file_read != NULL) {
        if (win32_is_disk_dll_loading(dll_name)) {
            g_disk_dll_cycle_detected = 1;
            *error = 1;
            return NULL;
        }
        const uint64_t hmod = win32_load_disk_dll(rt, dll_name);
        if (g_disk_dll_cycle_detected) {
            *error = 1;
            return NULL;
        }
        if (hmod != 0ULL) {
            void *proc = win32_disk_dll_proc(rt, hmod, func_name, (uint32_t)ordinal);
            if (proc != NULL) {
                *error = 0;
                return proc;
            }
        }
    }

    if (rt->strict_imports) {
        *error = 1;
        return NULL;
    }

    if (g_unresolved_count >= WIN32_MAX_UNRESOLVED_SLOTS || g_diag_count >= WIN32_MAX_IMPORT_DIAG) {
        *error = 1;
        return NULL;
    }

    const uint32_t uslot = g_unresolved_count++;
    const uint32_t d_idx = g_diag_count++;
    win32_import_diag_t *d = &g_diags[d_idx];
    w32_strlcpy(d->dll_name, dll_name, sizeof(d->dll_name));
    if (func_name != NULL) {
        w32_strlcpy(d->func_name, func_name, sizeof(d->func_name));
        d->is_ordinal = 0U;
    } else {
        d->func_name[0] = '\0';
        d->is_ordinal = 1U;
    }
    d->ordinal = ordinal;
    d->slot = uslot;
    d->resolved = 0U;
    g_unresolved_slots[uslot] = d_idx;

    *error = 0;
    return win32_get_unresolved_ptr(uslot);
}

void *win32_resolve_import(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint64_t    ordinal,
    int        *error
) {
    win32_runtime_t *rt = (win32_runtime_t *)ctx;
    const win32_export_entry_t *exp;

    if (error == NULL) {
        return NULL;
    }
    if (rt == NULL) {
        *error = 1;
        return NULL;
    }
    g_active_rt = rt;

    /* Reuse the thunk if this DLL/export was already bound (imported earlier). */
    if (dll_name != NULL) {
        for (uint32_t i = 0U; i < g_diag_count; ++i) {
            const win32_import_diag_t *d = &g_diags[i];
            if (d->resolved == 0U || !w32_strieq(d->dll_name, dll_name)) {
                continue;
            }
            if (func_name != NULL) {
                if (d->is_ordinal != 0U || !w32_streq(d->func_name, func_name)) {
                    continue;
                }
            } else if (d->is_ordinal == 0U || d->ordinal != ordinal) {
                continue;
            }
            *error = 0;
            return win32_get_thunk_ptr(d->slot);
        }
    }

    if (dll_name != NULL && func_name != NULL) {
        void *data_ptr = win32_direct_import(dll_name, func_name);
        if (data_ptr != NULL) {
            *error = 0;
            return data_ptr;
        }
    }

    exp = win32_lookup_export(dll_name, func_name, ordinal);
    if (exp == NULL) {
        *error = 1;
        return NULL;
    }
    return win32_bind_resolved_export(dll_name, func_name, ordinal, exp, error);
}

static void win32_annotate_iat_rvas(const pe_loaded_image_t *img) {
    if (img == NULL || img->image_base == NULL) {
        return;
    }
    if (img->opt.number_of_rva_and_sizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) {
        return;
    }
    const image_data_directory_t dir = img->opt.data_directory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.virtual_address == 0U || dir.size == 0U) {
        return;
    }
    const size_t dir_rva = (size_t)dir.virtual_address;
    const size_t dir_end = dir_rva + (size_t)dir.size;
    for (size_t off = dir_rva; off + sizeof(image_import_descriptor_t) <= dir_end;
         off += sizeof(image_import_descriptor_t)) {
        const uint8_t *d = img->image_base + off;
        const uint32_t oft  = rd_u32_le(d + 0U);
        const uint32_t ts   = rd_u32_le(d + 4U);
        const uint32_t fwd  = rd_u32_le(d + 8U);
        const uint32_t name = rd_u32_le(d + 12U);
        const uint32_t ft   = rd_u32_le(d + 16U);
        if (oft == 0U && ts == 0U && fwd == 0U && name == 0U && ft == 0U) {
            break;
        }
        size_t iat_rva = (size_t)ft;
        while (iat_rva + sizeof(uint64_t) <= img->image_size) {
            const uint64_t val = rd_u64_le(img->image_base + iat_rva);
            if (val == 0ULL) {
                break;
            }
            for (uint32_t i = 0U; i < g_diag_count; ++i) {
                const void *ptr = g_diags[i].resolved
                                      ? win32_get_thunk_ptr(g_diags[i].slot)
                                      : win32_get_unresolved_ptr(g_diags[i].slot);
                if ((uint64_t)(uintptr_t)ptr == val && g_diags[i].iat_rva == 0U) {
                    g_diags[i].iat_rva = (uint32_t)iat_rva;
                    break;
                }
            }
            iat_rva += sizeof(uint64_t);
        }
    }
}

int win32_load_pe_image(
    win32_runtime_t *rt,
    const uint8_t   *pe_bytes,
    size_t           pe_size
) {
    if (rt == NULL || rt->pool == NULL || pe_bytes == NULL) {
        return ERR_INVALID_ARG;
    }
    g_active_rt = rt;
    const int rc = pe_load_image(pe_bytes, pe_size, rt->pool, win32_import_resolver, rt, &rt->image);
    if (rc != ERR_OK) {
        return rc;
    }
    if (rt->peb != NULL) {
        rt->peb->ImageBaseAddress = (uint64_t)(uintptr_t)rt->image.image_base;
    }
    win32_annotate_iat_rvas(&rt->image);
    const int perm_rc = win32_apply_image_permissions(rt, &rt->image);
    if (perm_rc != ERR_OK) {
        memset(&rt->image, 0, sizeof(rt->image));
        return perm_rc;
    }
    return ERR_OK;
}

#define WIN32_GUEST_STACK_BYTES (1024U * 1024U)
#define WIN32_STACK_POOL_MIN    (8U * 1024U * 1024U)

int win32_run_pe_image(win32_runtime_t *rt, uint64_t *out_exit_code) {
    if (rt == NULL || rt->image.image_base == NULL || rt->image.entry_point_rva == 0U) {
        return ERR_INVALID_ARG;
    }
    g_active_rt = rt;
    rt->exited = 0;
    rt->exit_code = 0U;
    rt->trapped = 0;

#ifndef PE_FREESTANDING
    if (rt->hooks == NULL || rt->hooks->protect_memory == NULL) {
        const uintptr_t start = (uintptr_t)rt->image.image_base & ~(uintptr_t)0xFFFULL;
        const uintptr_t end =
            ((uintptr_t)rt->image.image_base + rt->image.image_size + 0xFFFULL) & ~(uintptr_t)0xFFFULL;
        if (host_mprotect((void *)start, (size_t)(end - start), 7) != 0L) {
            return ERR_INVALID_ARG;
        }
    }
#endif

    uint64_t prev_gs = 0ULL;
    if (win32_bind_teb_gs(rt->teb, &prev_gs) != 0) {
        return ERR_INVALID_ARG;
    }

    /* A large pool gives the program a stack of the size Windows programs
     * expect; the caller's (64 KiB in the kernel) is too small for many. */
    void *stack = NULL;
    win32_guest_stack_top = 0ULL;
    if (rt->pool->capacity >= WIN32_STACK_POOL_MIN &&
        mem_pool_alloc(rt->pool, WIN32_GUEST_STACK_BYTES, 4096U, &stack) == ERR_OK) {
        const uint64_t limit = (uint64_t)(uintptr_t)stack, top = limit + WIN32_GUEST_STACK_BYTES;
        win32_guest_stack_top = top;
        memcpy(rt->teb->reserved0 + 0x08, &top, sizeof top);     /* TEB.StackBase */
        memcpy(rt->teb->reserved0 + 0x10, &limit, sizeof limit); /* TEB.StackLimit */
    }

    const void *entry = (const void *)(rt->image.image_base + rt->image.entry_point_rva);
    const uint64_t ret = win32_call_guest(
        entry, (uint64_t)(uintptr_t)rt->peb, 0ULL, 0ULL, 0ULL);

    win32_restore_gs(prev_gs);

    if (out_exit_code != NULL) {
        *out_exit_code = rt->exited ? (uint64_t)rt->exit_code : ret;
    }
    return rt->trapped ? ERR_IMPORT_UNRESOLVED : ERR_OK;
}

uint64_t win32_dispatch_invoke(uint32_t slot, const uint64_t *args) {
    if (slot >= g_slot_count || g_slots[slot].entry == NULL || g_slots[slot].entry->fn == NULL) {
        win32_unresolved_trap(slot);
        return 0ULL;
    }
    g_last_shim.dll_name = g_slots[slot].entry->dll_name;
    g_last_shim.proc_name = g_slots[slot].entry->proc_name;
    g_last_shim.slot = slot;
    g_last_shim.call_count++;
    g_last_shim.valid = 1;
    return g_slots[slot].entry->fn(args);
}

static void format_diag_line(char *buf, size_t cap, const char *prefix, const win32_import_diag_t *d) {
    size_t pos = 0U;
    pos = w32_fmt_str(buf, pos, cap, prefix);
    pos = w32_fmt_str(buf, pos, cap, " dll=");
    pos = w32_fmt_str(buf, pos, cap, d->dll_name);
    pos = w32_fmt_str(buf, pos, cap, " sym=");
    if (d->is_ordinal) {
        pos = w32_fmt_str(buf, pos, cap, "#");
        pos = w32_fmt_u64(buf, pos, cap, d->ordinal);
    } else {
        pos = w32_fmt_str(buf, pos, cap, d->func_name);
    }
    pos = w32_fmt_str(buf, pos, cap, " iat_rva=0x");
    pos = w32_fmt_hex(buf, pos, cap, (uint64_t)d->iat_rva);
    pos = w32_fmt_str(buf, pos, cap, " slot=");
    pos = w32_fmt_u64(buf, pos, cap, (uint64_t)d->slot);
    (void)w32_fmt_str(buf, pos, cap, "\n");
}

void win32_unresolved_trap(uint32_t slot) {
    win32_runtime_t *rt = g_active_rt;
    char line[256];

    if (rt != NULL) {
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        rt->trapped = 1;
        rt->exited = 1;
        rt->exit_code = 127U;
    }

    if (slot < g_unresolved_count && g_unresolved_slots[slot] < g_diag_count) {
        const win32_import_diag_t *d = &g_diags[g_unresolved_slots[slot]];
        g_last_shim.dll_name = d->dll_name;
        g_last_shim.proc_name = d->is_ordinal ? NULL : d->func_name;
        g_last_shim.slot = slot;
        g_last_shim.call_count++;
        g_last_shim.valid = 1;
        format_diag_line(line, sizeof(line), "WIN32_TRAP_UNRESOLVED_API",
                         &g_diags[g_unresolved_slots[slot]]);
    } else {
        size_t pos = 0U;
        pos = w32_fmt_str(line, pos, sizeof(line), "WIN32_TRAP_UNRESOLVED_API slot=");
        pos = w32_fmt_u64(line, pos, sizeof(line), (uint64_t)slot);
        (void)w32_fmt_str(line, pos, sizeof(line), "\n");
    }

    w32_log(rt, line);
    if (rt != NULL && rt->hooks != NULL && rt->hooks->abort_trap != NULL) {
        rt->hooks->abort_trap(rt->hooks->ctx, line);
    }
    win32_guest_exit(127U);
}

uint32_t win32_dispatch_resolved_count(void) {
    return g_slot_count;
}

uint32_t win32_dispatch_unresolved_count(void) {
    return g_unresolved_count;
}

const win32_import_diag_t *win32_dispatch_get_diag(uint32_t index) {
    if (index >= g_diag_count) {
        return NULL;
    }
    return &g_diags[index];
}

const win32_last_shim_t *win32_dispatch_last_shim(void) {
    return &g_last_shim;
}

void win32_dispatch_dump_unresolved(void) {
    const win32_runtime_t *rt = g_active_rt;
    char line[256];
    for (uint32_t i = 0U; i < g_unresolved_count; ++i) {
        const uint32_t d_idx = g_unresolved_slots[i];
        if (d_idx < g_diag_count) {
            format_diag_line(line, sizeof(line), "WIN32_UNRESOLVED_API", &g_diags[d_idx]);
            w32_log(rt, line);
        }
    }
}