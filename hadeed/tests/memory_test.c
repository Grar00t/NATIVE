#include "dma.h"
#include "memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE HADEED_PAGE_SIZE
/* First allocatable byte: memory.c reserves everything below LOW_RESERVED_END,
 * 8 MiB, as desktop/linker.ld and boot/uefi/loader.c do. The page
 * just below BASE is reserved, which overlap_and_rounding and
 * allocation_lifetime rely on. */
#define BASE (8UL * 1024 * 1024)
#define LIMIT (HADEED_MAX_PHYS_PAGES * PAGE)
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#include <stdint.h>
#define TEST_RAM_PAGES 64U
static _Alignas(4096) u64 test_pml4[512];
static _Alignas(4096) u64 test_pdpt[512];
static _Alignas(4096) u8 test_ram[TEST_RAM_PAGES][PAGE];
static u64 *pool_ptrs[24];
static u32 pool_ptr_count;

u64 *hadeed_test_pml4(void)
{
    return test_pml4;
}

u64 *hadeed_test_phys_to_ptr(u64 phys)
{
    if (phys == 0x0000a000UL) {
        return test_pdpt;
    }
    if (phys >= BASE && phys < BASE + TEST_RAM_PAGES * PAGE) {
        return (u64 *)(void *)test_ram[(phys - BASE) / PAGE];
    }
    if (phys >= 0x10000000UL && phys < 0x10000000UL + (u64)pool_ptr_count * PAGE) {
        return pool_ptrs[(phys - 0x10000000UL) / PAGE];
    }
    fprintf(stderr, "unexpected phys_to_ptr(0x%lx)\n", phys);
    exit(1);
}

u64 hadeed_test_ptr_to_phys(const void *ptr)
{
    const uintptr_t p = (uintptr_t)ptr;
    const uintptr_t ram_base = (uintptr_t)test_ram;
    if (p >= ram_base && p < ram_base + sizeof test_ram) {
        return BASE + (u64)(p - ram_base);
    }
    for (u32 i = 0U; i < pool_ptr_count; ++i) {
        if ((uintptr_t)pool_ptrs[i] == p) return 0x10000000UL + (u64)i * PAGE;
    }
    if (pool_ptr_count < 24U) {
        pool_ptrs[pool_ptr_count] = (u64 *)p;
        return 0x10000000UL + (u64)(pool_ptr_count++) * PAGE;
    }
    fprintf(stderr, "unexpected ptr_to_phys(%p)\n", ptr);
    exit(1);
}

static void overlap_and_rounding(void)
{
    const struct e820_entry available = {BASE - PAGE, 9 * PAGE, 1, 1};
    const struct e820_entry reserved = {BASE + 3 * PAGE - 1, 2, 2, 1};
    struct e820_entry map[] = {
        available, reserved, {BASE, 8 * PAGE, 2, 0}, {BASE + PAGE, 0, 3, 1},
        {BASE + 8 * PAGE, PAGE, 1, 0}, {LIMIT, ~0UL, 1, 1}
    };
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned seen = 0;
        CHECK(memory_init_map(map, 6) == 6);
        for (unsigned i = 0; i < 6; ++i) {
            u64 addr = page_alloc(0);
            CHECK(addr >= BASE && addr < BASE + 8 * PAGE);
            unsigned bit = 1U << ((addr - BASE) / PAGE);
            CHECK((seen & bit) == 0);
            seen |= bit;
        }
        CHECK(seen == 0xf3U && page_alloc(0) == 0);
        map[0] = reserved;
        map[1] = available;
    }
    const struct e820_entry partial = {BASE + 1, 3 * PAGE - 2, 1, 1};
    CHECK(memory_init_map(&partial, 1) == 1);
    CHECK(page_alloc(0) == BASE + PAGE);
    CHECK(page_alloc(0) == 0);
}

static void address_limits(void)
{
    struct e820_entry map[] = {
        {LIMIT - 4 * PAGE, ~0UL, 1, 1}, {LIMIT - PAGE - 1, ~0UL, 2, 1}
    };
    CHECK(memory_init_map(map, 2) == 2);
    CHECK(page_alloc(1) == LIMIT - 4 * PAGE);
    CHECK(page_alloc(0) == 0);
    struct e820_entry full[E820_MAX_ENTRIES] = {{BASE, PAGE, 1, 1}};
    CHECK(memory_init_map(full, E820_MAX_ENTRIES) == 1);
    CHECK(memory_init_map(full, E820_MAX_ENTRIES + 1U) == 0);
    CHECK(page_alloc(0) == 0);
    CHECK(memory_init_map(NULL, 1) == 0);
    CHECK(memory_init_map(full, 0) == 0);
}

static void allocation_lifetime(void)
{
    const struct e820_entry map = {BASE, 16 * PAGE, 1, 1};
    CHECK(memory_init_map(&map, 1) == 16);
    CHECK(page_alloc(4) == BASE);
    page_free(BASE, 3);
    page_free(BASE + PAGE, 0);
    page_free(BASE - PAGE, 0);
    CHECK(page_alloc(0) == 0);
    page_free(BASE, 4);
    page_free(BASE, 4);
    CHECK(page_alloc(3) == BASE);
    CHECK(page_alloc(3) == BASE + 8 * PAGE);
    CHECK(page_alloc(0) == 0);
    page_free(BASE + 8 * PAGE, 3);
    page_free(BASE, 3);
    CHECK(page_alloc(4) == BASE);
    CHECK(page_alloc(0) == 0);
    CHECK(pages_to_order(0) > HADEED_MAX_ORDER);
    CHECK(pages_to_order((1UL << HADEED_MAX_ORDER) + 1UL) > HADEED_MAX_ORDER);
    CHECK(page_alloc(HADEED_MAX_ORDER + 1) == 0);
}

static void multi_gib_maps(void)
{
    const u64 gib = 1024UL * 1024UL * 1024UL;
    const u64 mib = 1024UL * 1024UL;

    /* 512 MiB contiguous map: all usable pages above 8 MiB must be managed. */
    const struct e820_entry map_512m = {0UL, 512UL * mib, 1U, 1U};
    const u64 u512 = memory_init_map(&map_512m, 1U);
    CHECK(u512 == (512UL - 8UL) * 256UL);
    CHECK(memory_free_pages() == u512);
    CHECK(memory_mapped_gib() == 1UL);

    /* 4 GiB with 3 GiB PCI hole (3 GiB low + 1 GiB above 4 GiB). */
    const struct e820_entry map_4g[] = {
        {0UL, 3UL * gib, 1U, 1U},
        {3UL * gib, 1UL * gib, 2U, 1U},
        {4UL * gib, 1UL * gib, 1U, 1U}
    };
    const u64 u4g = memory_init_map(map_4g, 3U);
    CHECK(u4g == (4UL * gib - BASE) / PAGE);
    CHECK(memory_free_pages() == u4g);
    CHECK(memory_mapped_gib() == 4UL);

    /* Allocate and free order-16 (256 MiB) blocks across the 4 GiB boundary. */
    u64 big[15];
    for (unsigned i = 0; i < 15U; ++i) {
        big[i] = page_alloc(HADEED_MAX_ORDER);
        CHECK(big[i] != 0UL);
    }
    /* High-first: the 4 blocks above 4 GiB are allocated first, then fallback < 3 GiB. */
    CHECK(big[0] >= 4UL * gib && big[3] >= 4UL * gib);
    CHECK(big[4] < 3UL * gib && big[14] < 3UL * gib);
    for (unsigned i = 0; i < 15U; ++i) page_free(big[i], HADEED_MAX_ORDER);
    CHECK(memory_free_pages() == u4g);

    /* 16 GiB (H510M-H shape: 3 GiB low + 13 GiB above 4 GiB -> 16 GiB mapped, hole skipped). */
    const struct e820_entry map_16g[] = {
        {0UL, 3UL * gib, 1U, 1U},
        {3UL * gib, 1UL * gib, 2U, 1U},
        {4UL * gib, 13UL * gib, 1U, 1U}
    };
    const u64 u16g = memory_init_map(map_16g, 3U);
    CHECK(u16g == (16UL * gib - BASE) / PAGE);
    CHECK(memory_mapped_gib() == 16UL);

    /* 64 GiB ceiling test: 63 GiB usable across 63 GiB slots (3-4 GiB hole skipped). */
    const struct e820_entry map_64g[] = {
        {0UL, 3UL * gib, 1U, 1U},
        {3UL * gib, 1UL * gib, 2U, 1U},
        {4UL * gib, 60UL * gib, 1U, 1U}
    };
    const u64 u64g = memory_init_map(map_64g, 3U);
    CHECK(u64g == (63UL * gib - BASE) / PAGE);
    CHECK(memory_mapped_gib() == 63UL);

    /* Bare-metal metadata placement must skip reserved holes in [8 MiB, 1 GiB). */
    const struct e820_entry hole_map[] = {
        {0UL, 64UL * mib, 1U, 1U},
        {BASE, 4UL * PAGE, 2U, 1U},
        {BASE + 16UL * PAGE, 2UL * PAGE, 2U, 1U}
    };
    u64 start_page = 0UL;
    CHECK(memory_find_meta_region(hole_map, 3U, 16UL, &start_page) == 0);
    CHECK(start_page == (BASE / PAGE) + 18UL);
}

static void pci_hole_and_straddle_identity_map(void)
{
    const u64 gib = 1024UL * 1024UL * 1024UL;
    const u64 two_mib = 2UL * 1024UL * 1024UL;
    /* 4 GiB system with:
     * - usable low RAM at BASE..BASE+64*PAGE (so table pages come from test_ram)
     * - usable RAM 1..2 GiB (with a 3-page reserved hole straddling 1 GiB + 2 MiB)
     * - usable RAM 2..3 GiB (full 2 MiB WB pages)
     * - 3..4 GiB PCI MMIO hole (reserved: MUST remain completely not present!)
     * - usable RAM 4..5 GiB (stops 12 KiB short of 4 GiB + 6 MiB to test tail straddle) */
    const struct e820_entry map[] = {
        {BASE, TEST_RAM_PAGES * PAGE, 1U, 1U},
        {1UL * gib, 2UL * gib, 1U, 1U},
        {1UL * gib + two_mib + 5UL * PAGE, 3UL * PAGE, 2U, 1U},
        {3UL * gib, 1UL * gib, 2U, 1U},
        {4UL * gib, 3UL * two_mib - 3UL * PAGE, 1U, 1U}
    };
    memset(test_pml4, 0, sizeof test_pml4);
    memset(test_pdpt, 0, sizeof test_pdpt);
    test_pml4[0] = 0x0000a000UL | 0x003UL;
    test_pdpt[0] = 0x0000b000UL | 0x003UL;

    CHECK(memory_init_map(map, 5U) > 0UL);
    CHECK(memory_build_identity_above_1g() == 0);

    /* GiBs 0, 1, 2, 4 present -> 4 GiB mapped; GiB 3 (3-4 GiB PCI hole) NOT present! */
    CHECK(memory_mapped_gib() == 4UL);
    CHECK((test_pdpt[1] & 1UL) != 0UL);
    CHECK((test_pdpt[2] & 1UL) != 0UL);
    CHECK(test_pdpt[3] == 0UL);
    CHECK((test_pdpt[4] & 1UL) != 0UL);
    CHECK(test_pdpt[5] == 0UL);

    /* Check GiB 1: slot 0 is a 2 MiB WB large page; slot 1 straddles the 3-page hole -> split 4 KiB PT. */
    const u64 *pd1 = hadeed_test_phys_to_ptr(test_pdpt[1] & 0x000ffffffffff000UL);
    CHECK((pd1[0] & 0x083UL) == 0x083UL);
    CHECK((pd1[1] & 0x083UL) == 0x003UL); /* present, writable, NOT large page */
    const u64 *pt1_1 = hadeed_test_phys_to_ptr(pd1[1] & 0x000ffffffffff000UL);
    CHECK((pt1_1[4] & 0x003UL) == 0x003UL);
    CHECK(pt1_1[5] == 0UL);
    CHECK(pt1_1[6] == 0UL);
    CHECK(pt1_1[7] == 0UL);
    CHECK((pt1_1[8] & 0x003UL) == 0x003UL);

    /* Check GiB 4: slots 0..1 are 2 MiB WB; slot 2 is split 4 KiB with last 3 pages not present; slot 3..511 not present. */
    const u64 *pd4 = hadeed_test_phys_to_ptr(test_pdpt[4] & 0x000ffffffffff000UL);
    CHECK((pd4[0] & 0x083UL) == 0x083UL);
    CHECK((pd4[1] & 0x083UL) == 0x083UL);
    CHECK((pd4[2] & 0x083UL) == 0x003UL);
    CHECK(pd4[3] == 0UL);
    CHECK(pd4[511] == 0UL);
    const u64 *pt4_2 = hadeed_test_phys_to_ptr(pd4[2] & 0x000ffffffffff000UL);
    CHECK((pt4_2[508] & 0x003UL) == 0x003UL);
    CHECK(pt4_2[509] == 0UL);
    CHECK(pt4_2[510] == 0UL);
    CHECK(pt4_2[511] == 0UL);

    /* Global invariant: zero non-usable pages mapped anywhere above 1 GiB. */
    CHECK(memory_nonusable_mapped_above_1g() == 0UL);

    /* Temporary RO+UC (PCD|PWT, no WRITE) 4 KiB mapping inside the 3-4 GiB hole, then unmap
     * and verify empty PT/PD pages are freed and parent entries cleared. */
    const u64 tables_before = memory_table_pages();
    const u64 free_before = memory_free_pages();
    const u64 acpi_page = 3UL * gib + 16UL * PAGE;
    const u64 acpi_page2 = 3UL * gib + two_mib + 4UL * PAGE;
    const u64 acpi_page3 = 4UL * gib + 3UL * two_mib + 2UL * PAGE;
    CHECK(memory_page_is_usable(acpi_page) == 0);
    CHECK(memory_page_is_usable(gib) == 1);
    CHECK(map_ro_uc_pages_4k(acpi_page, acpi_page, 1UL) == 0);
    CHECK(map_ro_uc_pages_4k(acpi_page2, acpi_page2, 1UL) == 0);
    CHECK(map_ro_uc_pages_4k(acpi_page3, acpi_page3, 1UL) == 0);
    CHECK(memory_table_pages() == tables_before + 4UL);
    CHECK((test_pdpt[3] & 1UL) != 0UL);
    const u64 *pd3 = hadeed_test_phys_to_ptr(test_pdpt[3] & 0x000ffffffffff000UL);
    CHECK((pd3[0] & 0x083UL) == 0x003UL);
    const u64 *pt3_0 = hadeed_test_phys_to_ptr(pd3[0] & 0x000ffffffffff000UL);
    /* Present (0x1), PWT (0x8), PCD (0x10), NOT writable (0x2 == 0). */
    CHECK((pt3_0[16] & 0x01bUL) == 0x019UL);
    CHECK((pt3_0[16] & 0x000ffffffffff000UL) == acpi_page);
    CHECK(memory_nonusable_mapped_above_1g() == 3UL);

    unmap_pages_4k(acpi_page, 1UL);
    CHECK(pd3[0] == 0UL);
    CHECK((test_pdpt[3] & 1UL) != 0UL); /* pd3[1] still holds acpi_page2 */
    unmap_pages_4k(acpi_page2, 1UL);
    CHECK(test_pdpt[3] == 0UL);         /* pd3 became empty: cleared and freed */
    unmap_pages_4k(acpi_page3, 1UL);
    CHECK(pd4[3] == 0UL);               /* pt4_3 became empty: cleared and freed */
    CHECK((pd4[0] & 0x083UL) == 0x083UL);
    CHECK(memory_nonusable_mapped_above_1g() == 0UL);
    CHECK(memory_table_pages() == tables_before);
    CHECK(memory_free_pages() == free_before);
}

static void low_memory_preservation(void)
{
    const u64 gib = 1024UL * 1024UL * 1024UL;
    const u64 four_gib = 4UL * gib;
    /* 16 GiB map: 3 GiB below 4 GiB + 13 GiB at 4..17 GiB (3-4 GiB PCI hole). */
    const struct e820_entry map[] = {
        {0UL, 3UL * gib, 1U, 1U},
        {3UL * gib, 1UL * gib, 2U, 1U},
        {four_gib, 13UL * gib, 1U, 1U},
    };
    const u64 expected = (3UL * gib - BASE) / PAGE + (13UL * gib) / PAGE;
    u64 got[1000];
    CHECK(memory_init_map(map, 3U) == expected);

    /* 1000 general page_alloc(0) calls must all draw from >= 4 GiB. */
    for (unsigned i = 0U; i < 1000U; ++i) {
        got[i] = page_alloc(0U);
        CHECK(got[i] >= four_gib);
    }

    /* Low memory (< 1 GiB) remains available for page_alloc_below(). */
    const u64 low = page_alloc_below(0U, gib);
    CHECK(low >= BASE && low + PAGE <= gib);

    page_free(low, 0U);
    for (unsigned i = 0U; i < 1000U; ++i) page_free(got[i], 0U);
    CHECK(memory_free_pages() == expected);
}

static void dma_alloc_below_limits(void)
{
    const u64 ONE_GIB = 1024UL * 1024UL * 1024UL;
    const u64 FOUR_GIB = 4UL * ONE_GIB;
    const u64 SIXTEEN_MIB = 16UL * 1024UL * 1024UL;
    /* 16 GiB system with a small usable window below 4 GiB and bulk RAM above 4 GiB. */
    const struct e820_entry map[] = {
        {BASE, 4UL * PAGE, 1, 1},                 /* 4 pages below 4 GiB (at 8 MiB) */
        {FOUR_GIB, 2UL * ONE_GIB, 1, 1},          /* 2 GiB above 4 GiB */
    };
    const u64 expected_pages = 4UL + (2UL * ONE_GIB) / PAGE;
    CHECK(memory_init_map(map, 2U) == expected_pages);

    /* Reject degenerate limits. */
    CHECK(dma_alloc_pages_below(0U, 0ULL) == 0ULL);
    CHECK(dma_alloc_pages_below(0U, PAGE - 1UL) == 0ULL);

    /* Non-256-MiB-aligned limit (16 MiB) must succeed from the 8 MiB window. */
    const u64 low_blk = dma_alloc_pages_below(1U, SIXTEEN_MIB);
    CHECK(low_blk == BASE);
    CHECK(low_blk + 2UL * PAGE <= SIXTEEN_MIB);

    /* Remaining 2 pages below 4 GiB succeed under 32-bit DMA limit. */
    const u64 p1 = dma_alloc_pages_below(0U, HADEED_DMA_LIMIT_32BIT);
    const u64 p2 = dma_alloc_pages_below(0U, HADEED_DMA_LIMIT_32BIT);
    CHECK(p1 != 0ULL && p1 + PAGE <= HADEED_DMA_LIMIT_32BIT);
    CHECK(p2 != 0ULL && p2 + PAGE <= HADEED_DMA_LIMIT_32BIT);

    /* Below 4 GiB is now exhausted: 32-bit DMA must fail while 64-bit DMA succeeds >= 4 GiB. */
    CHECK(dma_alloc_pages_below(0U, HADEED_DMA_LIMIT_32BIT) == 0ULL);
    const u64 hi = dma_alloc_pages_below(3U, HADEED_DMA_LIMIT_64BIT);
    CHECK(hi >= FOUR_GIB);
    const u64 hi2 = dma_alloc_pages(0U);
    CHECK(hi2 >= FOUR_GIB);

    /* Freeing a low page restores 32-bit DMA allocation below 4 GiB. */
    page_free(p1, 0U);
    const u64 p3 = dma_alloc_pages_below(0U, HADEED_DMA_LIMIT_32BIT);
    CHECK(p3 == p1);

    page_free(low_blk, 1U);
    page_free(p2, 0U);
    page_free(p3, 0U);
    page_free(hi, 3U);
    page_free(hi2, 0U);
    CHECK(memory_free_pages() == expected_pages);

    /* Single large 512 MiB region: non-aligned 16 MiB limit splits order-16 block below limit. */
    const struct e820_entry big = {0UL, 512UL * 1024UL * 1024UL, 1, 1};
    CHECK(memory_init_map(&big, 1U) == (512UL * 1024UL * 1024UL - BASE) / PAGE);
    const u64 split_low = dma_alloc_pages_below(2U, SIXTEEN_MIB);
    CHECK(split_low >= BASE && split_low + 4UL * PAGE <= SIXTEEN_MIB);
    page_free(split_low, 2U);
}

static void page_table_fallback(void)
{
    const struct e820_entry map = {BASE, TEST_RAM_PAGES * PAGE, 1, 1};
    u64 held[TEST_RAM_PAGES];
    unsigned held_count = 0U;
    CHECK(memory_init_map(&map, 1) == TEST_RAM_PAGES);
    memset(test_pml4, 0, sizeof test_pml4);
    pool_ptr_count = 0U;

    /* 1 PDPT + 1 PD + 30 PTs = 32 page tables (> PT_POOL_TABLES=24), so 8 come from buddy. */
    for (u64 i = 0UL; i < 30UL; ++i) {
        const u64 va = 0xffff800000000000UL + i * (2UL * 1024UL * 1024UL);
        CHECK(map_page_4k(BASE, va) == 0);
    }
    for (unsigned i = 0U; i < TEST_RAM_PAGES - 8U; ++i) {
        const u64 p = page_alloc(0);
        CHECK(p != 0UL);
        held[held_count++] = p;
    }
    CHECK(page_alloc(0) == 0UL);

    /* Mapping under a new PDPT slot requires 3 tables; 2 free pages must fail atomically. */
    page_free(held[--held_count], 0);
    page_free(held[--held_count], 0);
    CHECK(map_page_4k(BASE, 0xffff808000000000UL) == -1);
    /* Neither of the 2 free pages was leaked during the failed 3-table allocation. */
    page_free(held[--held_count], 0);
    CHECK(map_page_4k(BASE, 0xffff808000000000UL) == 0);
    CHECK(page_alloc(0) == 0UL);

    /* Unmapping a page backed by buddy-allocated PT/PD frees the empty PT and PD back to buddy. */
    const u64 tables_before_unmap = memory_table_pages();
    unmap_pages_4k(0xffff808000000000UL, 1UL);
    CHECK(memory_table_pages() == tables_before_unmap - 2UL);
    CHECK(memory_free_pages() == 2UL);
}

int main(void)
{
    overlap_and_rounding();
    address_limits();
    allocation_lifetime();
    page_table_fallback();
    multi_gib_maps();
    pci_hole_and_straddle_identity_map();
    low_memory_preservation();
    dma_alloc_below_limits();
    memory_host_cleanup();
    puts("E820 overlap, address limits, buddy lifetime, multi-GiB (up to 64 GiB), PCI hole / 4K straddle + RO-UC reclaim, low-RAM preservation, DMA32/64 limits and >24 page-table fallback passed");
    return 0;
}
