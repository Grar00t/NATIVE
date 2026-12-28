#ifndef HADEED_MEMORY_H
#define HADEED_MEMORY_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef unsigned long usize;

#define HADEED_PAGE_SIZE 4096UL
#define HADEED_MAX_ORDER 16U
/* Architectural ceiling: 64 GiB in 4 KiB pages. Actual bitmap sizes are
 * computed dynamically from the firmware E820/UEFI memory map at boot. */
#define HADEED_MAX_PHYS_PAGES 16777216UL

extern u64 buddy_order_offsets[HADEED_MAX_ORDER + 2U];
extern u8 *buddy_free_bitmap;
extern u8 *page_usable_bitmap;

#define E820_MAX_ENTRIES 128U
struct e820_entry {
    u64 base;
    u64 length;
    u32 type;
    u32 attributes;
};
_Static_assert(sizeof(struct e820_entry) == 24, "E820 descriptor size");

u64 memory_init(void);
u64 memory_init_map(const struct e820_entry *entries, u32 count);
u64 memory_managed_pages(void);
u64 memory_free_pages(void);
u64 memory_meta_pages(void);
u64 memory_table_pages(void);
u64 memory_mapped_gib(void);
u64 memory_nonusable_mapped_above_1g(void);
int memory_page_is_usable(u64 physical_page);
u32 pages_to_order(u64 pages);
__attribute__((noinline)) u64 page_alloc(u32 order);
__attribute__((noinline)) u64 page_alloc_below(u32 order, u64 limit_bytes);
__attribute__((noinline)) void page_free(u64 physical_page, u32 order);
/* Map a contiguous span within one 512-entry leaf table. */
int map_pages_4k(u64 physical_page, u64 virtual_address, usize count);
__attribute__((noinline)) int map_page_4k(u64 physical_page, u64 virtual_address);
/* MMIO variant: PWT+PCD set, uncacheable. Same span limits. */
int map_mmio_pages_4k(u64 physical_page, u64 virtual_address, usize count);
/* Temporary read-only uncacheable mapping (PWT+PCD, no WRITE). */
int map_ro_uc_pages_4k(u64 physical_page, u64 virtual_address, usize count);
void memory_enable_wc_pat(void);
void memory_sync_wc_pat_ap(void);
int memory_wc_pat_ready(void);
int map_wc_pages_4k(u64 physical_page, u64 virtual_address, usize count);
/* Unmap existing 4 KiB pages and invalidate their TLB entries. */
void unmap_pages_4k(u64 virtual_address, usize count);
/* Change access bits on existing mappings only; splits 2 MiB pages.
   Returns -1 without changing access bits if any page is unmapped or
   non-executable cannot be enforced (no NX support). */
int memory_protect_4k(u64 virtual_address, usize count,
                      int writable, int executable, int present);

#ifdef HADEED_HOST_TEST
int memory_find_meta_region(const struct e820_entry *entries, u32 count,
                            u64 need_pages, u64 *out_start_page);
int memory_build_identity_above_1g(void);
void memory_host_cleanup(void);
#endif

#endif
