#include "memory.h"

#ifdef HADEED_HOST_TEST
#include <stdlib.h>
#endif

#define E820_INFO_ADDR 0x5000UL
#define E820_ENTRIES_ADDR 0x5010UL
#define E820_USABLE 1U
/* The end the linker script and boot/uefi/loader.c reserve for the kernel. */
#define LOW_RESERVED_END 0x00800000UL
#define ONE_GIB 0x40000000UL
#define TWO_MIB 0x00200000UL
#define PML4_ADDR 0x00009000UL
#define PTE_PRESENT 0x001UL
#define PTE_WRITE 0x002UL
#define PTE_PWT 0x008UL
#define PTE_PCD 0x010UL
#define PTE_PS 0x080UL
#define PTE_PAT 0x080UL
#define MEM_PTE_USER 0x004UL
#define MEM_PTE_GLOBAL 0x100UL
#define MEM_PTE_NX (1ULL << 63)
#define PTE_ADDR_MASK 0x000ffffffffff000UL
#define PT_POOL_TABLES 24U
#define MAX_IDENTITY_GIB 512UL

#ifdef HADEED_HOST_TEST
extern u64 *hadeed_test_pml4(void);
extern u64 *hadeed_test_phys_to_ptr(u64 phys);
extern u64 hadeed_test_ptr_to_phys(const void *ptr);
#define PML4_PTR() hadeed_test_pml4()
#define PHYS_TO_PTR(phys) hadeed_test_phys_to_ptr(phys)
#define PTR_TO_PHYS(ptr) hadeed_test_ptr_to_phys(ptr)
#else
#define PML4_PTR() ((u64 *)PML4_ADDR)
#define PHYS_TO_PTR(phys) ((u64 *)(usize)(phys))
#define PTR_TO_PHYS(ptr) ((u64)(usize)(ptr))
#endif

__attribute__((used, section(".rodata.m4")))
const u64 m4_e820_info_addr = E820_INFO_ADDR;
__attribute__((used, section(".rodata.m4")))
const u64 m4_e820_entries_addr = E820_ENTRIES_ADDR;

__attribute__((used, section(".m4meta"), aligned(64)))
u64 buddy_order_offsets[HADEED_MAX_ORDER + 2U];

__attribute__((used, section(".m4meta")))
u8 *buddy_free_bitmap;

__attribute__((section(".m4meta")))
static u8 *buddy_allocated_bitmap;

__attribute__((used, section(".m4meta")))
u8 *page_usable_bitmap;

__attribute__((section(".m4meta")))
static u64 managed_pages;

__attribute__((section(".m4meta")))
static u64 total_free_pages;

__attribute__((section(".m4meta")))
static u64 buddy_free_counts[HADEED_MAX_ORDER + 1U];

__attribute__((section(".m4meta")))
static u64 meta_reserved_pages;

__attribute__((section(".m4meta")))
static u64 mapped_gib = 1UL;

__attribute__((used, section(".m4pt"), aligned(4096)))
static u64 page_table_pool[PT_POOL_TABLES][512];

__attribute__((section(".m4meta")))
static u32 page_table_pool_mask;

__attribute__((section(".m4meta")))
static u64 table_pages_in_use;

#ifdef HADEED_HOST_TEST
static u8 *host_meta_buf;
static usize host_meta_cap;

void memory_host_cleanup(void)
{
    free(host_meta_buf);
    host_meta_buf = 0;
    host_meta_cap = 0UL;
    page_usable_bitmap = 0;
    buddy_free_bitmap = 0;
    buddy_allocated_bitmap = 0;
}
#endif

static u64 align_up_u64(u64 v, u64 a)
{
    return (v + a - 1UL) & ~(a - 1UL);
}

static void bytes_zero(u8 *p, usize n)
{
    usize i;
    for (i = 0UL; i < n; ++i) p[i] = 0U;
}

static int bit_get(const u8 *map, u64 bit)
{
    return (map[bit >> 3] >> (bit & 7UL)) & 1U;
}

static void bit_set(u8 *map, u64 bit)
{
    map[bit >> 3] = (u8)(map[bit >> 3] | (u8)(1U << (bit & 7UL)));
}

static void bit_clear(u8 *map, u64 bit)
{
    map[bit >> 3] = (u8)(map[bit >> 3] & (u8)~(u8)(1U << (bit & 7UL)));
}

static void bit_fill_range(u8 *map, u64 first, u64 last, int set)
{
    u64 p = first;
    while (p < last && (p & 7UL) != 0UL) {
        if (set) bit_set(map, p);
        else bit_clear(map, p);
        ++p;
    }
    if (p + 8UL <= last) {
        const u8 byte = set ? 0xffU : 0x00U;
        u64 b = p >> 3;
        const u64 b_end = last >> 3;
        while (b < b_end) {
            map[b++] = byte;
        }
        p = b_end << 3;
    }
    while (p < last) {
        if (set) bit_set(map, p);
        else bit_clear(map, p);
        ++p;
    }
}

static u64 buddy_bit(u32 order, u64 page)
{
    return buddy_order_offsets[order] + (page >> order);
}

static int buddy_is_free(u64 page, u32 order)
{
    return bit_get(buddy_free_bitmap, buddy_bit(order, page));
}

static void buddy_mark_free(u64 page, u32 order)
{
    const u64 bit = buddy_bit(order, page);
    if (!bit_get(buddy_free_bitmap, bit)) {
        bit_set(buddy_free_bitmap, bit);
        ++buddy_free_counts[order];
        total_free_pages += 1UL << order;
    }
}

static void buddy_mark_used(u64 page, u32 order)
{
    const u64 bit = buddy_bit(order, page);
    if (bit_get(buddy_free_bitmap, bit)) {
        bit_clear(buddy_free_bitmap, bit);
        --buddy_free_counts[order];
        total_free_pages -= 1UL << order;
    }
}

static void add_usable_run(u64 start_page, u64 end_page)
{
    u64 page = start_page;
    while (page < end_page) {
        u32 order = 0U;
        while (order < HADEED_MAX_ORDER) {
            const u64 next_pages = 1UL << (order + 1U);
            if ((page & (next_pages - 1UL)) != 0UL || page + next_pages > end_page) break;
            ++order;
        }
        buddy_mark_free(page, order);
        page += 1UL << order;
    }
}

/* Locate a contiguous span of need_pages inside [LOW_RESERVED_END, 1 GiB)
 * covered by an E820_USABLE entry and clear of every non-usable entry.
 * Both BIOS stage1 and UEFI loader identity-map [0, 1 GiB) before calling
 * memory_init(), so this region is immediately addressable. */
static int find_meta_region_impl(const struct e820_entry *entries, u32 count,
                                 u64 need_pages, u64 *out_start_page)
{
    const u64 mask = HADEED_PAGE_SIZE - 1UL;
    const u64 min_page = LOW_RESERVED_END / HADEED_PAGE_SIZE;
    const u64 max_page = ONE_GIB / HADEED_PAGE_SIZE;
    u32 i;

    if (!entries || !out_start_page || need_pages == 0UL || need_pages > max_page - min_page)
        return -1;

    for (i = 0U; i < count; ++i) {
        const struct e820_entry *e = &entries[i];
        u64 end, first, last, cand;

        if (e->type != E820_USABLE || (e->attributes & 1U) == 0U || e->length == 0UL)
            continue;
        if (e->base >= ONE_GIB)
            continue;
        end = e->length > ONE_GIB - e->base ? ONE_GIB : e->base + e->length;
        if (end <= LOW_RESERVED_END)
            continue;
        first = (e->base < LOW_RESERVED_END ? LOW_RESERVED_END : e->base);
        first = (first + mask) / HADEED_PAGE_SIZE;
        last = end / HADEED_PAGE_SIZE;
        if (last <= first || last - first < need_pages)
            continue;

        cand = first;
        while (cand + need_pages <= last) {
            u64 conflict_end = 0UL;
            u32 j;
            for (j = 0U; j < count; ++j) {
                const struct e820_entry *r = &entries[j];
                u64 rend, rfirst, rlast;
                if (r->type == E820_USABLE || (r->attributes & 1U) == 0U || r->length == 0UL)
                    continue;
                if (r->base >= ONE_GIB)
                    continue;
                rend = r->length > ONE_GIB - r->base ? ONE_GIB : r->base + r->length;
                rfirst = r->base / HADEED_PAGE_SIZE;
                rlast = (rend + mask) / HADEED_PAGE_SIZE;
                if (rlast > cand && rfirst < cand + need_pages) {
                    if (rlast > conflict_end) conflict_end = rlast;
                }
            }
            if (conflict_end == 0UL) {
                *out_start_page = cand;
                return 0;
            }
            cand = conflict_end;
        }
    }
    return -1;
}

#ifndef HADEED_HOST_TEST
/* Minimal BIOS stage1 only identity-maps [0, 2 MiB); desktop/UEFI loaders
 * already map [0, 1 GiB). Fill any missing 2 MiB PD slots below 1 GiB that
 * overlap an E820_USABLE span before writing the dynamically carved bitmaps. */
static void ensure_low_1g_usable_mapped(const struct e820_entry *entries, u32 count)
{
    u64 *const pml4 = PML4_PTR();
    u64 *pdpt;
    u64 *pd;
    u32 s;
    int changed = 0;

    if ((pml4[0] & PTE_PRESENT) == 0UL) return;
    pdpt = PHYS_TO_PTR(pml4[0] & PTE_ADDR_MASK);
    if ((pdpt[0] & PTE_PRESENT) == 0UL || (pdpt[0] & PTE_PS) != 0UL) return;
    pd = PHYS_TO_PTR(pdpt[0] & PTE_ADDR_MASK);

    for (s = 1U; s < 512U; ++s) {
        const u64 slot_lo = (u64)s * TWO_MIB;
        const u64 slot_hi = slot_lo + TWO_MIB;
        u32 i;
        if ((pd[s] & PTE_PRESENT) != 0UL) continue;
        for (i = 0U; i < count; ++i) {
            const struct e820_entry *e = &entries[i];
            u64 end;
            if (e->type != E820_USABLE || (e->attributes & 1U) == 0U || e->length == 0UL)
                continue;
            if (e->base >= slot_hi) continue;
            end = e->length > ONE_GIB - e->base ? ONE_GIB : e->base + e->length;
            if (end > slot_lo) {
                pd[s] = slot_lo | PTE_PRESENT | PTE_WRITE | PTE_PS;
                changed = 1;
                break;
            }
        }
    }
    if (changed) {
        u64 cr3;
        __asm__ volatile ("mov %%cr3, %0\n\tmov %0, %%cr3" : "=&r"(cr3) : : "memory");
    }
}
#endif

#ifdef HADEED_HOST_TEST
int memory_find_meta_region(const struct e820_entry *entries, u32 count,
                            u64 need_pages, u64 *out_start_page)
{
    return find_meta_region_impl(entries, count, need_pages, out_start_page);
}
#endif

/* Only complete usable pages may be allocated. Any reserved byte excludes a page. */
static void apply_e820(const struct e820_entry *entry, int usable)
{
    const u64 limit = managed_pages * HADEED_PAGE_SIZE;
    const u64 mask = HADEED_PAGE_SIZE - 1UL;
    u64 end, first, last;

    if ((entry->attributes & 1U) == 0U || entry->length == 0UL || entry->base >= limit)
        return;
    end = entry->length > limit - entry->base ? limit : entry->base + entry->length;
    first = (entry->base + (usable ? mask : 0UL)) / HADEED_PAGE_SIZE;
    last = (end + (usable ? 0UL : mask)) / HADEED_PAGE_SIZE;
    if (last > managed_pages) last = managed_pages;
    if (first < last) bit_fill_range(page_usable_bitmap, first, last, usable);
}

static u64 count_usable_span(u64 first_page, u64 count_pages)
{
    u64 end_page = first_page + count_pages;
    u64 p = first_page;
    u64 total = 0UL;

    if (!page_usable_bitmap || first_page >= managed_pages) return 0UL;
    if (end_page > managed_pages) end_page = managed_pages;
    while (p < end_page && (p & 7UL) != 0UL) {
        if (bit_get(page_usable_bitmap, p)) ++total;
        ++p;
    }
    while (p + 8UL <= end_page) {
        u8 byte = page_usable_bitmap[p >> 3];
        if (byte == 0xffU) {
            total += 8UL;
        } else if (byte != 0U) {
            for (u32 b = 0U; b < 8U; ++b) {
                if ((byte >> b) & 1U) ++total;
            }
        }
        p += 8UL;
    }
    while (p < end_page) {
        if (bit_get(page_usable_bitmap, p)) ++total;
        ++p;
    }
    return total;
}

static int has_any_usable_span(u64 first_page, u64 count_pages)
{
    u64 end_page = first_page + count_pages;
    u64 p = first_page;

    if (!page_usable_bitmap || first_page >= managed_pages) return 0;
    if (end_page > managed_pages) end_page = managed_pages;
    while (p < end_page && (p & 7UL) != 0UL) {
        if (bit_get(page_usable_bitmap, p)) return 1;
        ++p;
    }
    while (p + 8UL <= end_page) {
        if (page_usable_bitmap[p >> 3] != 0U) return 1;
        p += 8UL;
    }
    while (p < end_page) {
        if (bit_get(page_usable_bitmap, p)) return 1;
        ++p;
    }
    return 0;
}

static u64 alloc_low_table_page(void)
{
    const u64 phys = page_alloc_below(0U, ONE_GIB);
    if (!phys) return 0UL;
    bytes_zero((u8 *)PHYS_TO_PTR(phys), HADEED_PAGE_SIZE);
    ++meta_reserved_pages;
    ++table_pages_in_use;
    return phys;
}

/* Map only E820_USABLE physical pages above 1 GiB:
 * - A GiB with zero usable pages (e.g. 3-4 GiB PCI hole) stays not present.
 * - A 2 MiB slot with zero usable pages stays not present.
 * - A 2 MiB slot with all 512 pages usable is mapped as a WB 2 MiB page.
 * - A 2 MiB slot that straddles a usable/reserved boundary is split into a
 *   4 KiB PT mapping only the usable 4 KiB pages (non-usable left not present). */
static int build_identity_above_1g_impl(void)
{
    u64 *const pml4 = PML4_PTR();
    u64 *pdpt;
    u64 max_gib, g;
    u64 present_gibs = 1UL;

    if ((pml4[0] & PTE_PRESENT) == 0UL) return -1;
    pdpt = PHYS_TO_PTR(pml4[0] & PTE_ADDR_MASK);
    max_gib = (managed_pages * HADEED_PAGE_SIZE + ONE_GIB - 1UL) / ONE_GIB;
    if (max_gib < 1UL) max_gib = 1UL;
    if (max_gib > MAX_IDENTITY_GIB) max_gib = MAX_IDENTITY_GIB;

    for (g = 1UL; g < max_gib; ++g) {
        const u64 gib_page = g * (ONE_GIB / HADEED_PAGE_SIZE);
        u64 pd_phys;
        u64 *pd;
        u32 i;

        if (!has_any_usable_span(gib_page, ONE_GIB / HADEED_PAGE_SIZE)) {
            pdpt[g] = 0UL;
            continue;
        }
        if ((pdpt[g] & PTE_PRESENT) != 0UL) {
            ++present_gibs;
            continue;
        }
        pd_phys = alloc_low_table_page();
        if (!pd_phys) return -1;
        pd = PHYS_TO_PTR(pd_phys);

        for (i = 0U; i < 512U; ++i) {
            const u64 p0 = gib_page + (u64)i * 512UL;
            const u64 cnt = count_usable_span(p0, 512UL);
            if (cnt == 0UL) {
                pd[i] = 0UL;
            } else if (cnt == 512UL) {
                pd[i] = (p0 * HADEED_PAGE_SIZE) | PTE_PRESENT | PTE_WRITE | PTE_PS;
            } else {
                const u64 pt_phys = alloc_low_table_page();
                u64 *pt;
                u32 k;
                if (!pt_phys) return -1;
                pt = PHYS_TO_PTR(pt_phys);
                for (k = 0U; k < 512U; ++k) {
                    if (p0 + k < managed_pages && bit_get(page_usable_bitmap, p0 + k)) {
                        pt[k] = ((p0 + k) * HADEED_PAGE_SIZE) | PTE_PRESENT | PTE_WRITE;
                    } else {
                        pt[k] = 0UL;
                    }
                }
                pd[i] = pt_phys | PTE_PRESENT | PTE_WRITE;
            }
        }
        pdpt[g] = pd_phys | PTE_PRESENT | PTE_WRITE;
        ++present_gibs;
    }

    mapped_gib = present_gibs;
#ifndef HADEED_HOST_TEST
    {
        u64 cr3;
        __asm__ volatile ("mov %%cr3, %0\n\tmov %0, %%cr3" : "=&r"(cr3) : : "memory");
    }
#endif
    return 0;
}

#ifdef HADEED_HOST_TEST
int memory_build_identity_above_1g(void)
{
    return build_identity_above_1g_impl();
}
#endif

u64 memory_nonusable_mapped_above_1g(void)
{
    u64 *const pml4 = PML4_PTR();
    u64 *pdpt;
    u64 g;
    u64 bad = 0UL;

    if (!page_usable_bitmap || (pml4[0] & PTE_PRESENT) == 0UL) return 0UL;
    pdpt = PHYS_TO_PTR(pml4[0] & PTE_ADDR_MASK);
    for (g = 1UL; g < MAX_IDENTITY_GIB; ++g) {
        u64 *pd;
        u32 i;
        if ((pdpt[g] & PTE_PRESENT) == 0UL) continue;
        pd = PHYS_TO_PTR(pdpt[g] & PTE_ADDR_MASK);
        for (i = 0U; i < 512U; ++i) {
            const u64 pde = pd[i];
            if ((pde & PTE_PRESENT) == 0UL) continue;
            if ((pde & PTE_PS) != 0UL) {
                const u64 p0 = (pde & 0x000fffffffe00000UL) / HADEED_PAGE_SIZE;
                const u64 cnt = count_usable_span(p0, 512UL);
                if (cnt < 512UL) bad += 512UL - cnt;
            } else {
                u64 *const pt = PHYS_TO_PTR(pde & PTE_ADDR_MASK);
                u32 k;
                for (k = 0U; k < 512U; ++k) {
                    const u64 pte = pt[k];
                    u64 p;
                    if ((pte & PTE_PRESENT) == 0UL) continue;
                    p = (pte & PTE_ADDR_MASK) / HADEED_PAGE_SIZE;
                    if (p >= managed_pages || !bit_get(page_usable_bitmap, p)) ++bad;
                }
            }
        }
    }
    return bad;
}

u64 memory_init(void)
{
    const volatile u32 *const info = (const volatile u32 *)E820_INFO_ADDR;
    const struct e820_entry *entries = (const struct e820_entry *)E820_ENTRIES_ADDR;
    return memory_init_map(entries, info[1] == sizeof *entries ? info[0] : 0U);
}

u64 memory_init_map(const struct e820_entry *entries, u32 count)
{
    const u64 hard_limit = HADEED_MAX_PHYS_PAGES * HADEED_PAGE_SIZE;
    u64 max_end = 0UL;
    u64 usable_bytes, buddy_bits, buddy_bytes, total_meta_bytes;
    u64 meta_pages;
    u64 meta_base_page = 0UL;
    u64 usable_pages = 0UL;
    u64 page;
    u32 i;

    managed_pages = 0UL;
    total_free_pages = 0UL;
    meta_reserved_pages = 0UL;
    mapped_gib = 1UL;
    page_table_pool_mask = 0U;
    table_pages_in_use = 0UL;
    page_usable_bitmap = 0;
    buddy_free_bitmap = 0;
    buddy_allocated_bitmap = 0;
    for (i = 0U; i <= HADEED_MAX_ORDER; ++i) {
        buddy_free_counts[i] = 0UL;
        buddy_order_offsets[i] = 0UL;
    }
    buddy_order_offsets[HADEED_MAX_ORDER + 1U] = 0UL;

    if (!entries || count == 0U || count > E820_MAX_ENTRIES) return 0UL;

    for (i = 0U; i < count; ++i) {
        const struct e820_entry *e = &entries[i];
        u64 end;
        if (e->type != E820_USABLE || (e->attributes & 1U) == 0U || e->length == 0UL)
            continue;
        if (e->base >= hard_limit) continue;
        end = e->length > hard_limit - e->base ? hard_limit : e->base + e->length;
        if (end > max_end) max_end = end;
    }
    if (max_end <= LOW_RESERVED_END) return 0UL;

    managed_pages = max_end / HADEED_PAGE_SIZE;
    if (managed_pages > HADEED_MAX_PHYS_PAGES) managed_pages = HADEED_MAX_PHYS_PAGES;

    usable_bytes = align_up_u64((managed_pages + 7UL) / 8UL, 64UL);
    buddy_bits = 0UL;
    for (i = 0U; i <= HADEED_MAX_ORDER; ++i) {
        buddy_order_offsets[i] = buddy_bits;
        buddy_bits += managed_pages >> i;
    }
    buddy_order_offsets[HADEED_MAX_ORDER + 1U] = buddy_bits;
    buddy_bytes = align_up_u64((buddy_bits + 7UL) / 8UL, 64UL);
    total_meta_bytes = usable_bytes + 2UL * buddy_bytes;
    meta_pages = (total_meta_bytes + HADEED_PAGE_SIZE - 1UL) / HADEED_PAGE_SIZE;

#ifdef HADEED_HOST_TEST
    if (total_meta_bytes > host_meta_cap) {
        u8 *nbuf = (u8 *)malloc((size_t)total_meta_bytes);
        if (!nbuf) {
            managed_pages = 0UL;
            return 0UL;
        }
        free(host_meta_buf);
        host_meta_buf = nbuf;
        host_meta_cap = (usize)total_meta_bytes;
    }
    page_usable_bitmap = host_meta_buf;
    buddy_free_bitmap = host_meta_buf + usable_bytes;
    buddy_allocated_bitmap = host_meta_buf + usable_bytes + buddy_bytes;
    meta_reserved_pages = 0UL;
    (void)meta_base_page;
    (void)meta_pages;
#else
    if (find_meta_region_impl(entries, count, meta_pages, &meta_base_page) != 0) {
        managed_pages = 0UL;
        return 0UL;
    }
    ensure_low_1g_usable_mapped(entries, count);
    {
        u8 *const base = (u8 *)(usize)(meta_base_page * HADEED_PAGE_SIZE);
        page_usable_bitmap = base;
        buddy_free_bitmap = base + usable_bytes;
        buddy_allocated_bitmap = base + usable_bytes + buddy_bytes;
    }
    meta_reserved_pages = meta_pages;
#endif

    bytes_zero(page_usable_bitmap, (usize)usable_bytes);
    bytes_zero(buddy_free_bitmap, (usize)buddy_bytes);
    bytes_zero(buddy_allocated_bitmap, (usize)buddy_bytes);

    for (i = 0U; i < count; ++i) {
        if (entries[i].type == E820_USABLE) apply_e820(&entries[i], 1);
    }
    for (i = 0U; i < count; ++i) {
        if (entries[i].type != E820_USABLE) apply_e820(&entries[i], 0);
    }

    bit_fill_range(page_usable_bitmap, 0UL, LOW_RESERVED_END / HADEED_PAGE_SIZE, 0);
#ifndef HADEED_HOST_TEST
    bit_fill_range(page_usable_bitmap, meta_base_page, meta_base_page + meta_pages, 0);
#endif

    page = LOW_RESERVED_END / HADEED_PAGE_SIZE;
    while (page < managed_pages) {
        u64 run_start;
        while (page + 8UL <= managed_pages && (page & 7UL) == 0UL &&
               page_usable_bitmap[page >> 3] == 0U) {
            page += 8UL;
        }
        if (page >= managed_pages) break;
        if (!bit_get(page_usable_bitmap, page)) {
            ++page;
            continue;
        }
        run_start = page;
        while (page < managed_pages && bit_get(page_usable_bitmap, page)) {
            if ((page & 7UL) == 0UL && page + 8UL <= managed_pages &&
                page_usable_bitmap[page >> 3] == 0xffU) {
                page += 8UL;
            } else {
                ++page;
            }
        }
        usable_pages += page - run_start;
        add_usable_run(run_start, page);
    }

#ifdef HADEED_HOST_TEST
    {
        const u64 max_gib = (managed_pages * HADEED_PAGE_SIZE + ONE_GIB - 1UL) / ONE_GIB;
        u64 g;
        mapped_gib = 1UL;
        for (g = 1UL; g < max_gib && g < MAX_IDENTITY_GIB; ++g) {
            if (has_any_usable_span(g * (ONE_GIB / HADEED_PAGE_SIZE), ONE_GIB / HADEED_PAGE_SIZE))
                ++mapped_gib;
        }
    }
#else
    if (build_identity_above_1g_impl() != 0) {
        managed_pages = 0UL;
        total_free_pages = 0UL;
        return 0UL;
    }
    usable_pages = total_free_pages;
#endif

    return usable_pages;
}

u64 memory_managed_pages(void)
{
    return managed_pages;
}

u64 memory_free_pages(void)
{
    return total_free_pages;
}

u64 memory_meta_pages(void)
{
    return meta_reserved_pages;
}

u64 memory_table_pages(void)
{
    return table_pages_in_use;
}

u64 memory_mapped_gib(void)
{
    return mapped_gib;
}

int memory_page_is_usable(u64 physical_page)
{
    const u64 page = physical_page / HADEED_PAGE_SIZE;
    if (!page_usable_bitmap || page >= managed_pages) return 0;
    return bit_get(page_usable_bitmap, page);
}

u32 pages_to_order(u64 pages)
{
    u32 order = 0U;
    u64 block = 1UL;
    if (pages == 0UL) return HADEED_MAX_ORDER + 1U;
    while (block < pages && order < HADEED_MAX_ORDER) {
        block <<= 1;
        ++order;
    }
    if (block < pages) return HADEED_MAX_ORDER + 1U;
    return order;
}

static u64 page_alloc_range(u32 order, u64 min_bytes, u64 limit_bytes)
{
    u32 current;
    u64 min_pages;
    u64 limit_pages;
    u64 need;
    if (order > HADEED_MAX_ORDER || !buddy_free_bitmap || managed_pages == 0UL) return 0UL;
    need = 1UL << order;
    limit_pages = limit_bytes / HADEED_PAGE_SIZE;
    if (limit_pages > managed_pages) limit_pages = managed_pages;
    if (limit_pages < need) return 0UL;
    if (min_bytes > limit_pages * HADEED_PAGE_SIZE) return 0UL;
    min_pages = (min_bytes + HADEED_PAGE_SIZE - 1UL) / HADEED_PAGE_SIZE;
    if (min_pages > limit_pages - need) return 0UL;
    for (current = order; current <= HADEED_MAX_ORDER; ++current) {
        const u64 span = 1UL << current;
        const u64 start_block = (min_pages + span - 1UL) >> current;
        const u64 max_blocks = ((limit_pages - need) >> current) + 1UL;
        const u64 total_blocks = managed_pages >> current;
        const u64 blocks = max_blocks < total_blocks ? max_blocks : total_blocks;
        const u64 base_bit = buddy_order_offsets[current];
        u64 block = start_block;
        if (buddy_free_counts[current] == 0UL || start_block >= blocks) continue;
        while (block < blocks) {
            const u64 bit = base_bit + block;
            if ((bit & 7UL) == 0UL && block + 8UL <= blocks &&
                buddy_free_bitmap[bit >> 3] == 0U) {
                block += 8UL;
                continue;
            }
            if (!bit_get(buddy_free_bitmap, bit)) {
                ++block;
                continue;
            }
            {
                const u64 page = block << current;
                buddy_mark_used(page, current);
                while (current > order) {
                    const u64 split_page = page + (1UL << (current - 1U));
                    --current;
                    buddy_mark_free(split_page, current);
                }
                bit_set(buddy_allocated_bitmap, buddy_bit(order, page));
                return page * HADEED_PAGE_SIZE;
            }
        }
    }
    return 0UL;
}

__attribute__((noinline)) u64 page_alloc_below(u32 order, u64 limit_bytes)
{
    return page_alloc_range(order, 0UL, limit_bytes);
}

__attribute__((noinline)) u64 page_alloc(u32 order)
{
    const u64 four_gib = 4UL * ONE_GIB;
    const u64 limit = managed_pages * HADEED_PAGE_SIZE;
    if (limit > four_gib) {
        const u64 hi = page_alloc_range(order, four_gib, limit);
        if (hi) return hi;
    }
    return page_alloc_range(order, 0UL, limit);
}

__attribute__((noinline)) void page_free(u64 physical_page, u32 order)
{
    u64 page;
    if (order > HADEED_MAX_ORDER || !buddy_allocated_bitmap ||
        (physical_page & (HADEED_PAGE_SIZE - 1UL)) != 0UL) return;
    page = physical_page / HADEED_PAGE_SIZE;
    if (page >= managed_pages || (page & ((1UL << order) - 1UL)) != 0UL ||
        page + (1UL << order) > managed_pages) return;

    if (!bit_get(buddy_allocated_bitmap, buddy_bit(order, page))) return;
    bit_clear(buddy_allocated_bitmap, buddy_bit(order, page));

    while (order < HADEED_MAX_ORDER) {
        const u64 span = 1UL << order;
        const u64 buddy = page ^ span;
        if (buddy + span > managed_pages || !buddy_is_free(buddy, order)) break;
        buddy_mark_used(buddy, order);
        if (buddy < page) page = buddy;
        ++order;
    }
    buddy_mark_free(page, order);
}

static u64 *alloc_page_table(u64 *out_phys)
{
    u64 *table = 0;
    u32 i;
    for (i = 0U; i < PT_POOL_TABLES; ++i) {
        if ((page_table_pool_mask & (1U << i)) == 0U) {
            page_table_pool_mask |= 1U << i;
            table = page_table_pool[i];
            *out_phys = PTR_TO_PHYS(table);
            break;
        }
    }
    if (!table) {
        u64 phys = page_alloc_below(0U, ONE_GIB);
        if (!phys) phys = page_alloc(0U);
        if (!phys) return 0;
        *out_phys = phys;
        table = PHYS_TO_PTR(phys);
    }
    bytes_zero((u8 *)table, HADEED_PAGE_SIZE);
    ++table_pages_in_use;
    return table;
}

static void free_page_table(u64 phys)
{
    u32 i;
    for (i = 0U; i < PT_POOL_TABLES; ++i) {
        if ((page_table_pool_mask & (1U << i)) != 0U &&
            PTR_TO_PHYS(page_table_pool[i]) == phys) {
            page_table_pool_mask &= ~(1U << i);
            if (table_pages_in_use > 0UL) --table_pages_in_use;
            return;
        }
    }
    if (buddy_allocated_bitmap && (phys & (HADEED_PAGE_SIZE - 1UL)) == 0UL) {
        const u64 page = phys / HADEED_PAGE_SIZE;
        if (page < managed_pages && bit_get(buddy_allocated_bitmap, buddy_bit(0U, page))) {
            page_free(phys, 0U);
            if (table_pages_in_use > 0UL) --table_pages_in_use;
        }
    }
}

static int table_is_empty(const u64 *table)
{
    unsigned i;
    for (i = 0U; i < 512U; ++i) {
        if ((table[i] & PTE_PRESENT) != 0UL) return 0;
    }
    return 1;
}

static void memory_flush_tlb_all(void)
{
#ifndef HADEED_HOST_TEST
    u64 cr3;
    __asm__ volatile ("mov %%cr3, %0\n\tmov %0, %%cr3" : "=&r"(cr3) : : "memory");
#endif
}

static int map_pages_flags(u64 physical_page, u64 virtual_address, usize count, u64 flags)
{
    const u64 first = (virtual_address >> 12) & 511UL;
    const u64 top = virtual_address >> 47;
    u64 *table = PML4_PTR();
    unsigned shift;
    usize i;

    if (count == 0 || count > 512UL - first || (top != 0 && top != 0x1ffffUL) ||
        (virtual_address & (HADEED_PAGE_SIZE - 1UL)) != 0 ||
        (physical_page & ~PTE_ADDR_MASK) != 0 ||
        count - 1UL > (PTE_ADDR_MASK - physical_page) / HADEED_PAGE_SIZE) return -1;

    for (shift = 39; shift >= 21; shift -= 9) {
        u64 *slot = &table[(virtual_address >> shift) & 511UL];
        if ((*slot & PTE_PRESENT) != 0) {
            if ((*slot & PTE_PS) != 0 || (*slot & PTE_WRITE) == 0) return -1;
            table = PHYS_TO_PTR(*slot & PTE_ADDR_MASK);
            continue;
        }
        /* Below the first absent entry the rest of the subtree is empty. */
        {
            const unsigned needed = (shift - 12U) / 9U;
            u64 *tables[3];
            u64 table_phys[3];
            unsigned k;
            for (k = 0U; k < needed; ++k) {
                tables[k] = alloc_page_table(&table_phys[k]);
                if (!tables[k]) {
                    while (k > 0U) {
                        --k;
                        free_page_table(table_phys[k]);
                    }
                    return -1;
                }
            }
            for (k = 0U; k < needed; ++k) {
                table = tables[k];
                *slot = table_phys[k] | PTE_PRESENT | PTE_WRITE;
                shift -= 9U;
                slot = &table[(virtual_address >> shift) & 511UL];
            }
        }
        break;
    }

    for (i = 0; i < count; ++i) {
        u64 entry = table[first + i];
        u64 expected = physical_page + i * HADEED_PAGE_SIZE;
        if ((entry & PTE_PRESENT) && ((entry & PTE_ADDR_MASK) != expected ||
            (entry & (PTE_PRESENT | PTE_WRITE | PTE_PWT | PTE_PCD | PTE_PAT)) != flags))
            return -1;
    }
    for (i = 0; i < count; ++i) {
#ifndef HADEED_HOST_TEST
        u64 va = virtual_address + i * HADEED_PAGE_SIZE;
#endif
        if (!(table[first + i] & PTE_PRESENT)) {
            table[first + i] = (physical_page + i * HADEED_PAGE_SIZE) | flags;
#ifndef HADEED_HOST_TEST
            __asm__ volatile ("invlpg (%0)" : : "r" (va) : "memory");
#endif
        }
    }
    return 0;
}

__attribute__((noinline)) int map_pages_4k(u64 physical_page, u64 virtual_address, usize count)
{
    return map_pages_flags(physical_page, virtual_address, count, PTE_PRESENT | PTE_WRITE);
}

int map_mmio_pages_4k(u64 physical_page, u64 virtual_address, usize count)
{
    return map_pages_flags(physical_page, virtual_address, count,
                           PTE_PRESENT | PTE_WRITE | PTE_PWT | PTE_PCD);
}

int map_ro_uc_pages_4k(u64 physical_page, u64 virtual_address, usize count)
{
    return map_pages_flags(physical_page, virtual_address, count,
                           PTE_PRESENT | PTE_PWT | PTE_PCD);
}

static int g_pat_wc_ready = 0;

int map_wc_pages_4k(u64 physical_page, u64 virtual_address, usize count)
{
    const u64 flags = PTE_PRESENT | PTE_WRITE | (g_pat_wc_ready ? PTE_PAT : 0UL);
    return map_pages_flags(physical_page, virtual_address, count, flags);
}

int map_page_4k(u64 physical_page, u64 virtual_address)
{
    return map_pages_4k(physical_page, virtual_address, 1);
}

#ifndef HADEED_HOST_TEST
static u64 memory_read_msr(u32 msr)
{
    u32 lo;
    u32 hi;
    __asm__ volatile ("rdmsr" : "=a" (lo), "=d" (hi) : "c" (msr));
    return ((u64)hi << 32) | (u64)lo;
}

static void memory_write_msr(u32 msr, u64 value)
{
    __asm__ volatile ("wrmsr" : : "c" (msr), "a" ((u32)value),
                      "d" ((u32)(value >> 32)));
}

void memory_enable_wc_pat(void)
{
    u32 eax, ebx, ecx, edx;
    u64 pat;
    __asm__ volatile ("cpuid" : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
                      : "a" (1U));
    (void)eax; (void)ebx; (void)ecx;
    if ((edx & (1U << 16)) == 0U) return;
    pat = memory_read_msr(0x277U);
    pat = (pat & ~(0xFFULL << 32)) | (0x01ULL << 32);
    memory_write_msr(0x277U, pat);
    g_pat_wc_ready = 1;
}

void memory_sync_wc_pat_ap(void)
{
    u64 pat;
    if (!g_pat_wc_ready) return;
    pat = memory_read_msr(0x277U);
    pat = (pat & ~(0xFFULL << 32)) | (0x01ULL << 32);
    memory_write_msr(0x277U, pat);
}

int memory_wc_pat_ready(void)
{
    return g_pat_wc_ready;
}

static int memory_enable_nx(void)
{
    u32 eax, ebx, ecx, edx;
    u64 efer;
    __asm__ volatile ("cpuid" : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
                      : "a" (0x80000000U));
    if (eax < 0x80000001U) return -1;
    __asm__ volatile ("cpuid" : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
                      : "a" (0x80000001U));
    (void)ebx; (void)ecx;
    if ((edx & (1U << 20)) == 0U) return -1;
    efer = memory_read_msr(0xC0000080U);
    if ((efer & (1ULL << 11)) == 0ULL)
        memory_write_msr(0xC0000080U, efer | (1ULL << 11));
    return 0;
}

static void memory_enable_write_protect(void)
{
    u64 cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r" (cr0));
    if ((cr0 & 0x00010000UL) == 0UL) {
        __asm__ volatile ("mov %0, %%cr0" : : "r" (cr0 | 0x00010000UL) : "memory");
    }
}
#endif

static void memory_invlpg(u64 va)
{
#ifndef HADEED_HOST_TEST
    __asm__ volatile ("invlpg (%0)" : : "r" (va) : "memory");
#else
    (void)va;
#endif
}

/* Walk to the leaf entry for va, splitting a 2 MiB page when split is set.
   Intermediate entries are normalized (writable, executable) only when
   normalize is set, so the leaf alone decides access. */
static int memory_walk_leaf(u64 va, int split, int normalize, u64 **out_leaf)
{
    u64 *table = PML4_PTR();
    unsigned shift;

    for (shift = 39U; shift >= 21U; shift -= 9U) {
        u64 *slot = &table[(va >> shift) & 511UL];
        const u64 entry = *slot;

        if ((entry & PTE_PRESENT) == 0UL) return -1;
        if ((entry & PTE_PS) != 0UL) {
            u64 table_phys;
            u64 *pt;
            u64 base;
            u64 flags;
            unsigned i;

            if (shift != 21U || !split) return -1;
            pt = alloc_page_table(&table_phys);
            if (!pt) return -1;
            base = entry & 0x000fffffffe00000UL;
            flags = entry & (PTE_PRESENT | PTE_WRITE | MEM_PTE_USER |
                             PTE_PWT | PTE_PCD | MEM_PTE_GLOBAL | MEM_PTE_NX);
            for (i = 0U; i < 512U; ++i) {
                pt[i] = (base + (u64)i * HADEED_PAGE_SIZE) | flags;
            }
            *slot = table_phys | PTE_PRESENT | PTE_WRITE | (entry & MEM_PTE_USER);
            memory_invlpg(va);
            table = pt;
            break;
        }
        if (normalize) {
            *slot = (entry | PTE_WRITE) & ~MEM_PTE_NX;
        }
        table = PHYS_TO_PTR(entry & PTE_ADDR_MASK);
    }
    *out_leaf = &table[(va >> 12) & 511UL];
    return 0;
}

int memory_protect_4k(u64 virtual_address, usize count,
                      int writable, int executable, int present)
{
    const u64 top = virtual_address >> 47;
    usize i;

    if (count == 0UL || (virtual_address & (HADEED_PAGE_SIZE - 1UL)) != 0UL ||
        (top != 0UL && top != 0x1ffffUL) ||
        count - 1UL > (~(u64)0 - virtual_address) / HADEED_PAGE_SIZE) return -1;

#ifndef HADEED_HOST_TEST
    if (present && !executable && memory_enable_nx() != 0) return -1;
    if (present && !writable) memory_enable_write_protect();
#endif

    /* First pass splits large pages (access-neutral) and proves every
       leaf exists, so a failure changes no access bits. */
    for (i = 0UL; i < count; ++i) {
        u64 *leaf = 0;
        if (memory_walk_leaf(virtual_address + i * HADEED_PAGE_SIZE, 1, 0, &leaf) != 0 ||
            *leaf == 0UL) return -1;
    }
    for (i = 0UL; i < count; ++i) {
        const u64 va = virtual_address + i * HADEED_PAGE_SIZE;
        u64 *leaf = 0;
        u64 entry;

        if (memory_walk_leaf(va, 0, 1, &leaf) != 0) return -1;
        entry = *leaf & ~(PTE_PRESENT | PTE_WRITE | MEM_PTE_NX);
        if (present) entry |= PTE_PRESENT;
        if (writable) entry |= PTE_WRITE;
        if (!executable) entry |= MEM_PTE_NX;
        *leaf = entry;
        memory_invlpg(va);
    }
    return 0;
}

void unmap_pages_4k(u64 virtual_address, usize count)
{
    const u64 top = virtual_address >> 47;
    u64 *const pml4 = PML4_PTR();
    usize i;

    if (count == 0UL || (virtual_address & (HADEED_PAGE_SIZE - 1UL)) != 0UL ||
        (top != 0UL && top != 0x1ffffUL) ||
        count - 1UL > (~(u64)0 - virtual_address) / HADEED_PAGE_SIZE) return;

    for (i = 0UL; i < count; ++i) {
        const u64 va = virtual_address + i * HADEED_PAGE_SIZE;
        const u64 pml4_i = (va >> 39) & 511UL;
        const u64 pdpt_i = (va >> 30) & 511UL;
        const u64 pd_i = (va >> 21) & 511UL;
        const u64 pt_i = (va >> 12) & 511UL;
        u64 *pdpt, *pd, *pt;
        u64 pd_phys, pt_phys;

        if ((pml4[pml4_i] & PTE_PRESENT) == 0UL || (pml4[pml4_i] & PTE_PS) != 0UL) continue;
        pdpt = PHYS_TO_PTR(pml4[pml4_i] & PTE_ADDR_MASK);
        if ((pdpt[pdpt_i] & PTE_PRESENT) == 0UL || (pdpt[pdpt_i] & PTE_PS) != 0UL) continue;
        pd_phys = pdpt[pdpt_i] & PTE_ADDR_MASK;
        pd = PHYS_TO_PTR(pd_phys);
        if ((pd[pd_i] & PTE_PRESENT) == 0UL || (pd[pd_i] & PTE_PS) != 0UL) continue;
        pt_phys = pd[pd_i] & PTE_ADDR_MASK;
        pt = PHYS_TO_PTR(pt_phys);

        if ((pt[pt_i] & PTE_PRESENT) != 0UL) {
            pt[pt_i] = 0UL;
            memory_invlpg(va);
        }

        if (table_is_empty(pt)) {
            pd[pd_i] = 0UL;
            if (!(pml4_i == 0UL && pdpt_i == 0UL) && table_is_empty(pd)) {
                pdpt[pdpt_i] = 0UL;
                memory_flush_tlb_all();
                free_page_table(pt_phys);
                free_page_table(pd_phys);
            } else {
                memory_flush_tlb_all();
                free_page_table(pt_phys);
            }
        }
    }
}
