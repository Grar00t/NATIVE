#include "memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE HADEED_PAGE_SIZE
/* First allocatable byte: memory.c reserves everything below LOW_RESERVED_END,
 * 4 MiB since commit 29e138e raised the desktop kernel's load limit. The page
 * just below BASE is reserved, which overlap_and_rounding and
 * allocation_lifetime rely on. */
#define BASE (4UL * 1024 * 1024)
#define LIMIT (HADEED_MAX_PHYS_PAGES * PAGE)
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#include <stdint.h>
#define TEST_RAM_PAGES 64U
static _Alignas(4096) u64 test_pml4[512];
static _Alignas(4096) u8 test_ram[TEST_RAM_PAGES][PAGE];
static u64 *pool_ptrs[24];
static u32 pool_ptr_count;

u64 *hadeed_test_pml4(void)
{
    return test_pml4;
}

u64 *hadeed_test_phys_to_ptr(u64 phys)
{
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
    CHECK(pages_to_order(HADEED_MAX_PHYS_PAGES + 1) > HADEED_MAX_ORDER);
    CHECK(page_alloc(HADEED_MAX_ORDER + 1) == 0);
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
}

int main(void)
{
    overlap_and_rounding();
    address_limits();
    allocation_lifetime();
    page_table_fallback();
    puts("E820 overlap, address limits, buddy lifetime and >24 page-table fallback passed");
    return 0;
}
