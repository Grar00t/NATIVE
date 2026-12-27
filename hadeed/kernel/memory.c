#include "memory.h"

#define E820_INFO_ADDR 0x5000UL
#define E820_ENTRIES_ADDR 0x5010UL
#define E820_USABLE 1U
/* The end the linker script and boot/uefi/loader.c reserve for the kernel. */
#define LOW_RESERVED_END 0x00800000UL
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
#define BUDDY_TOTAL_BITS 131071UL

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

__attribute__((used, section(".rodata.m4")))
const u32 buddy_order_offsets[HADEED_MAX_ORDER + 2U] = {
    0U, 65536U, 98304U, 114688U, 122880U, 126976U,
    129024U, 130048U, 130560U, 130816U, 130944U, 131008U,
    131040U, 131056U, 131064U, 131068U, 131070U, 131071U
};

__attribute__((used, section(".m4meta"), aligned(64)))
u8 buddy_free_bitmap[16384];

__attribute__((section(".m4meta"), aligned(64)))
static u8 buddy_allocated_bitmap[sizeof buddy_free_bitmap];

__attribute__((used, section(".m4meta"), aligned(64)))
u8 page_usable_bitmap[8192];

__attribute__((used, section(".m4pt"), aligned(4096)))
static u64 page_table_pool[PT_POOL_TABLES][512];

__attribute__((section(".m4meta")))
static u32 page_table_pool_used;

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

static u64 buddy_bit(u32 order, u64 page)
{
    return (u64)buddy_order_offsets[order] + (page >> order);
}

static int buddy_is_free(u64 page, u32 order)
{
    return bit_get(buddy_free_bitmap, buddy_bit(order, page));
}

static void buddy_mark_free(u64 page, u32 order)
{
    bit_set(buddy_free_bitmap, buddy_bit(order, page));
}

static void buddy_mark_used(u64 page, u32 order)
{
    bit_clear(buddy_free_bitmap, buddy_bit(order, page));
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

/* Only complete usable pages may be allocated. Any reserved byte excludes a page. */
static void apply_e820(const struct e820_entry *entry, int usable)
{
    const u64 limit = HADEED_MAX_PHYS_PAGES * HADEED_PAGE_SIZE;
    const u64 mask = HADEED_PAGE_SIZE - 1UL;
    u64 end, first, last, page;

    if ((entry->attributes & 1U) == 0U || entry->length == 0UL || entry->base >= limit)
        return;
    end = entry->length > limit - entry->base ? limit : entry->base + entry->length;
    first = (entry->base + (usable ? mask : 0UL)) / HADEED_PAGE_SIZE;
    last = (end + (usable ? 0UL : mask)) / HADEED_PAGE_SIZE;
    for (page = first; page < last; ++page) {
        if (usable) bit_set(page_usable_bitmap, page);
        else bit_clear(page_usable_bitmap, page);
    }
}

u64 memory_init(void)
{
    const volatile u32 *const info = (const volatile u32 *)E820_INFO_ADDR;
    const struct e820_entry *entries = (const struct e820_entry *)E820_ENTRIES_ADDR;
    return memory_init_map(entries, info[1] == sizeof *entries ? info[0] : 0U);
}

u64 memory_init_map(const struct e820_entry *entries, u32 count)
{
    u64 usable_pages = 0UL;
    u64 page;
    u32 i;

    bytes_zero(buddy_free_bitmap, sizeof buddy_free_bitmap);
    bytes_zero(buddy_allocated_bitmap, sizeof buddy_allocated_bitmap);
    bytes_zero(page_usable_bitmap, sizeof page_usable_bitmap);
    page_table_pool_used = 0U;
    if (!entries || count > E820_MAX_ENTRIES) return 0UL;

    for (i = 0U; i < count; ++i) {
        if (entries[i].type == E820_USABLE) apply_e820(&entries[i], 1);
    }
    for (i = 0U; i < count; ++i) {
        if (entries[i].type != E820_USABLE) apply_e820(&entries[i], 0);
    }

    for (page = 0UL; page < LOW_RESERVED_END / HADEED_PAGE_SIZE; ++page) {
        bit_clear(page_usable_bitmap, page);
    }

    page = LOW_RESERVED_END / HADEED_PAGE_SIZE;
    while (page < HADEED_MAX_PHYS_PAGES) {
        u64 run_start;
        if (!bit_get(page_usable_bitmap, page)) {
            ++page;
            continue;
        }
        run_start = page;
        while (page < HADEED_MAX_PHYS_PAGES && bit_get(page_usable_bitmap, page)) {
            ++usable_pages;
            ++page;
        }
        add_usable_run(run_start, page);
    }

    return usable_pages;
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

__attribute__((noinline)) u64 page_alloc(u32 order)
{
    u32 current;
    if (order > HADEED_MAX_ORDER) return 0UL;
    for (current = order; current <= HADEED_MAX_ORDER; ++current) {
        const u64 blocks = HADEED_MAX_PHYS_PAGES >> current;
        u64 block;
        for (block = 0UL; block < blocks; ++block) {
            const u64 page = block << current;
            if (!buddy_is_free(page, current)) continue;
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
    return 0UL;
}

__attribute__((noinline)) void page_free(u64 physical_page, u32 order)
{
    u64 page;
    if (order > HADEED_MAX_ORDER || (physical_page & (HADEED_PAGE_SIZE - 1UL)) != 0UL) return;
    page = physical_page / HADEED_PAGE_SIZE;
    if (page >= HADEED_MAX_PHYS_PAGES || (page & ((1UL << order) - 1UL)) != 0UL) return;

    if (!bit_get(buddy_allocated_bitmap, buddy_bit(order, page))) return;
    bit_clear(buddy_allocated_bitmap, buddy_bit(order, page));

    while (order < HADEED_MAX_ORDER) {
        const u64 buddy = page ^ (1UL << order);
        if (buddy >= HADEED_MAX_PHYS_PAGES || !buddy_is_free(buddy, order)) break;
        buddy_mark_used(buddy, order);
        if (buddy < page) page = buddy;
        ++order;
    }
    buddy_mark_free(page, order);
}

static u64 *alloc_page_table(u64 *out_phys, int *from_buddy)
{
    u64 *table;
    if (page_table_pool_used < PT_POOL_TABLES) {
        table = page_table_pool[page_table_pool_used++];
        *out_phys = PTR_TO_PHYS(table);
        *from_buddy = 0;
    } else {
        const u64 phys = page_alloc(0U);
        if (!phys) return 0;
        *out_phys = phys;
        *from_buddy = 1;
        table = PHYS_TO_PTR(phys);
    }
    bytes_zero((u8 *)table, HADEED_PAGE_SIZE);
    return table;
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
            int from_buddy[3];
            const u32 saved_pool_used = page_table_pool_used;
            unsigned k;
            for (k = 0U; k < needed; ++k) {
                tables[k] = alloc_page_table(&table_phys[k], &from_buddy[k]);
                if (!tables[k]) {
                    while (k > 0U) {
                        --k;
                        if (from_buddy[k]) page_free(table_phys[k], 0U);
                    }
                    page_table_pool_used = saved_pool_used;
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
            int from_buddy;
            u64 *pt;
            u64 base;
            u64 flags;
            unsigned i;

            if (shift != 21U || !split) return -1;
            pt = alloc_page_table(&table_phys, &from_buddy);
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
    usize i;

    if (count == 0UL || (virtual_address & (HADEED_PAGE_SIZE - 1UL)) != 0UL ||
        (top != 0UL && top != 0x1ffffUL) ||
        count - 1UL > (~(u64)0 - virtual_address) / HADEED_PAGE_SIZE) return;

    for (i = 0UL; i < count; ++i) {
        const u64 va = virtual_address + i * HADEED_PAGE_SIZE;
        u64 *leaf = 0;
        if (memory_walk_leaf(va, 0, 0, &leaf) == 0 && (*leaf & PTE_PRESENT) != 0UL) {
            *leaf = 0UL;
            memory_invlpg(va);
        }
    }
}
