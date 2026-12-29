/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "power.h"
#include "acpi_madt.h"
#include "acpi_power.h"
#include "boot_info.h"
#include "delay.h"
#include "hw_io.h"
#include "memory.h"
#include <stddef.h>

/* Identity-map limit: 1 GiB initially. When BIOS ACPI tables live above 1 GiB
 * (regardless of E820 type, e.g. SeaBIOS E820_RESERVED), map only the exact
 * 4 KiB pages reached by RSDP -> RSDT/XSDT -> entries (FADT/SSDT) -> DSDT as
 * temporary read-only uncacheable (PCD|PWT) pages, excluding allocator-owned
 * E820_USABLE pages, and unmap them immediately after acpi_power_read(). */
#define LOW_MAPPED_LIMIT 0x40000000ULL
#define ACPI_MAPPED_LIMIT (HADEED_MAX_PHYS_PAGES * HADEED_PAGE_SIZE)
#define ACPI_RSDP_BYTES 20U
#define ACPI_TABLE_HEADER 36U
#define ACPI_TABLE_MAX (4U << 20)
#define ACPI_FADT_DSDT 40U
#define ACPI_FADT_BYTES_V1 116U
#define ACPI_FADT_X_DSDT 140U
#define ACPI_TEMP_MAX_PAGES 512U
#define EBDA_SEGMENT 0x40eU
#define EBDA_SEARCH 1024U
#define BIOS_AREA 0xe0000ULL
#define BIOS_AREA_END 0x100000ULL

#define PM1_ACPI_MODE 0x0001U
#define PM1_SLEEP_TYPE_SHIFT 10U
#define PM1_SLEEP_TYPE (7U << PM1_SLEEP_TYPE_SHIFT)
#define PM1_SLEEP (1U << 13)
#define PM1_STATUS_CLEAR 0xffffU
#define WAIT_ACPI_MODE 3000U
#define WAIT_OFF 3000U
#define WAIT_RESET 100U
#define CHIPSET_RESET 0xcf9U
#define CHIPSET_RESET_HARD 0x02U
#define CHIPSET_RESET_GO 0x06U
#define KEYBOARD_COMMAND 0x64U
#define KEYBOARD_PULSE_RESET 0xfeU

static struct acpi_power acpi;

struct acpi_temp_map {
    u64 pages[ACPI_TEMP_MAX_PAGES];
    u32 count;
};

static struct acpi_temp_map acpi_tm;

static uint32_t acpi_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t acpi_rd64(const uint8_t *p)
{
    return (uint64_t)acpi_rd32(p) | ((uint64_t)acpi_rd32(p + 4) << 32);
}

static int acpi_sig_eq(const uint8_t *p, const char *s)
{
    while (*s) {
        if (*p++ != (uint8_t)*s++) return 0;
    }
    return 1;
}

static int acpi_checksum_ok(const uint8_t *p, uint32_t bytes)
{
    uint8_t sum = 0U;
    while (bytes--) sum = (uint8_t)(sum + *p++);
    return sum == 0U;
}

static int acpi_temp_map_page(struct acpi_temp_map *tm, u64 page_addr)
{
    page_addr &= ~(HADEED_PAGE_SIZE - 1UL);
    if (page_addr < LOW_MAPPED_LIMIT) return 0;
    if (page_addr >= ACPI_MAPPED_LIMIT) return -1;
    if (memory_page_is_usable(page_addr)) return 0;
    for (u32 i = 0U; i < tm->count; ++i) {
        if (tm->pages[i] == page_addr) return 0;
    }
    if (tm->count >= ACPI_TEMP_MAX_PAGES) return -1;
    if (map_ro_uc_pages_4k(page_addr, page_addr, 1U) != 0) return -1;
    tm->pages[tm->count++] = page_addr;
    return 0;
}

static int acpi_temp_map_range(struct acpi_temp_map *tm, u64 addr, u64 bytes)
{
    if (!addr || bytes == 0UL || addr >= ACPI_MAPPED_LIMIT ||
        bytes > ACPI_MAPPED_LIMIT - addr)
        return -1;
    u64 p = addr & ~(HADEED_PAGE_SIZE - 1UL);
    const u64 end = (addr + bytes + HADEED_PAGE_SIZE - 1UL) & ~(HADEED_PAGE_SIZE - 1UL);
    for (; p < end; p += HADEED_PAGE_SIZE) {
        if (acpi_temp_map_page(tm, p) != 0) return -1;
    }
    return 0;
}

static int acpi_temp_map_table(struct acpi_temp_map *tm, u64 addr, uint32_t *out_len)
{
    *out_len = 0U;
    if (acpi_temp_map_range(tm, addr, ACPI_TABLE_HEADER) != 0) return -1;
    const uint8_t *t = (const uint8_t *)(uintptr_t)addr;
    const uint32_t len = acpi_rd32(t + 4);
    if (len < ACPI_TABLE_HEADER || len > ACPI_TABLE_MAX || len > ACPI_MAPPED_LIMIT - addr)
        return 0;
    if (acpi_temp_map_range(tm, addr, len) != 0) return -1;
    *out_len = len;
    return 0;
}

static void unmap_bios_acpi_tables(struct acpi_temp_map *tm)
{
    for (u32 i = 0U; i < tm->count; ++i) {
        unmap_pages_4k(tm->pages[i], 1U);
    }
    tm->count = 0U;
}

static uint64_t map_bios_acpi_tables(uint64_t rsdp, struct acpi_temp_map *tm)
{
    tm->count = 0U;
    if (!rsdp || rsdp >= ACPI_MAPPED_LIMIT || ACPI_MAPPED_LIMIT - rsdp < ACPI_TABLE_HEADER)
        return LOW_MAPPED_LIMIT;
    if (acpi_temp_map_range(tm, rsdp, ACPI_TABLE_HEADER) != 0) {
        unmap_bios_acpi_tables(tm);
        return LOW_MAPPED_LIMIT;
    }
    const uint8_t *r = (const uint8_t *)(uintptr_t)rsdp;
    if (!acpi_sig_eq(r, "RSD PTR ") || !acpi_checksum_ok(r, ACPI_RSDP_BYTES)) {
        unmap_bios_acpi_tables(tm);
        return LOW_MAPPED_LIMIT;
    }

    uint64_t root_addr = 0ULL;
    uint32_t root_len = 0U;
    uint32_t entry_size = 8U;

    if (r[15] >= 2U) {
        const uint32_t ext_len = acpi_rd32(r + 20);
        if (ext_len >= 36U && ext_len <= 1024U && ext_len <= ACPI_MAPPED_LIMIT - rsdp) {
            if (acpi_temp_map_range(tm, rsdp, ext_len) != 0) {
                unmap_bios_acpi_tables(tm);
                return LOW_MAPPED_LIMIT;
            }
            if (acpi_checksum_ok(r, ext_len)) {
                const uint64_t xsdt = acpi_rd64(r + 24);
                if (xsdt && xsdt < ACPI_MAPPED_LIMIT) {
                    uint32_t len = 0U;
                    if (acpi_temp_map_table(tm, xsdt, &len) != 0) {
                        unmap_bios_acpi_tables(tm);
                        return LOW_MAPPED_LIMIT;
                    }
                    if (len >= ACPI_TABLE_HEADER &&
                        acpi_checksum_ok((const uint8_t *)(uintptr_t)xsdt, len)) {
                        root_addr = xsdt;
                        root_len = len;
                    }
                }
            }
        }
    }
    if (!root_addr) {
        const uint64_t rsdt = acpi_rd32(r + 16);
        entry_size = 4U;
        if (rsdt && rsdt < ACPI_MAPPED_LIMIT) {
            uint32_t len = 0U;
            if (acpi_temp_map_table(tm, rsdt, &len) != 0) {
                unmap_bios_acpi_tables(tm);
                return LOW_MAPPED_LIMIT;
            }
            if (len >= ACPI_TABLE_HEADER &&
                acpi_checksum_ok((const uint8_t *)(uintptr_t)rsdt, len)) {
                root_addr = rsdt;
                root_len = len;
            }
        }
    }
    if (!root_addr) return LOW_MAPPED_LIMIT;

    const uint8_t *root = (const uint8_t *)(uintptr_t)root_addr;
    for (uint32_t i = ACPI_TABLE_HEADER; i + entry_size <= root_len; i += entry_size) {
        const uint64_t a = entry_size == 8U ? acpi_rd64(root + i) : acpi_rd32(root + i);
        uint32_t tlen = 0U;
        if (!a || a >= ACPI_MAPPED_LIMIT) continue;
        if (acpi_temp_map_table(tm, a, &tlen) != 0) {
            unmap_bios_acpi_tables(tm);
            return LOW_MAPPED_LIMIT;
        }
        if (tlen >= ACPI_FADT_BYTES_V1 &&
            acpi_sig_eq((const uint8_t *)(uintptr_t)a, "FACP") &&
            acpi_checksum_ok((const uint8_t *)(uintptr_t)a, tlen)) {
            const uint8_t *fadt = (const uint8_t *)(uintptr_t)a;
            const uint64_t x_dsdt = tlen >= ACPI_FADT_X_DSDT + 8U ? acpi_rd64(fadt + ACPI_FADT_X_DSDT) : 0ULL;
            const uint64_t dsdt = acpi_rd32(fadt + ACPI_FADT_DSDT);
            uint32_t dlen = 0U;
            if (x_dsdt && x_dsdt < ACPI_MAPPED_LIMIT &&
                acpi_temp_map_table(tm, x_dsdt, &dlen) != 0) {
                unmap_bios_acpi_tables(tm);
                return LOW_MAPPED_LIMIT;
            }
            if (dsdt && dsdt < ACPI_MAPPED_LIMIT &&
                acpi_temp_map_table(tm, dsdt, &dlen) != 0) {
                unmap_bios_acpi_tables(tm);
                return LOW_MAPPED_LIMIT;
            }
        }
    }
    return ACPI_MAPPED_LIMIT;
}

static uint64_t find_rsdp_phys(void)
{
    const volatile struct boot_info *info = (const volatile struct boot_info *)BOOT_INFO_ADDR;
    if (info->magic == BOOT_INFO_UEFI) {
        return info->rsdp;
    }
    uint16_t segment;
    __asm__ volatile("movw (%1), %0" : "=r"(segment) : "r"((uintptr_t)EBDA_SEGMENT) : "memory");
    const uint64_t ebda = (uint64_t)segment << 4;
    uint64_t rsdp = ebda >= 0x80000U && ebda < 0xa0000U
                        ? acpi_find_rsdp(ebda, ebda + EBDA_SEARCH) : 0U;
    if (!rsdp) rsdp = acpi_find_rsdp(BIOS_AREA, BIOS_AREA_END);
    return rsdp;
}

int power_read_madt_checked(struct acpi_madt *out, int simulate_corrupt)
{
    if (!out) return 0;
    const uint64_t rsdp = find_rsdp_phys();
    if (!rsdp) return 0;
    const uint64_t scan_limit = map_bios_acpi_tables(rsdp, &acpi_tm);
    int ok = 0;
    if (!simulate_corrupt) {
        ok = acpi_madt_read(rsdp, scan_limit, out);
    } else {
        /* Copy the real MADT (or synthetic header) and flip its checksum bit to test rejection. */
        static uint8_t bad_madt[64];
        for (unsigned i = 0U; i < sizeof bad_madt; ++i) bad_madt[i] = 0U;
        bad_madt[0] = 'A'; bad_madt[1] = 'P'; bad_madt[2] = 'I'; bad_madt[3] = 'C';
        bad_madt[4] = 44U;
        bad_madt[9] = 0x5AU; /* invalid checksum */
        ok = acpi_madt_parse(bad_madt, 44U, out);
    }
    unmap_bios_acpi_tables(&acpi_tm);
    return ok;
}

int power_read_madt(struct acpi_madt *out)
{
    return power_read_madt_checked(out, 0);
}

int power_read_hpet(uint64_t *out_mmio_addr)
{
    if (!out_mmio_addr) return 0;
    *out_mmio_addr = 0ULL;
    const uint64_t rsdp = find_rsdp_phys();
    if (!rsdp) return 0;
    const uint64_t scan_limit = map_bios_acpi_tables(rsdp, &acpi_tm);
    const int ok = acpi_hpet_read(rsdp, scan_limit, out_mmio_addr);
    unmap_bios_acpi_tables(&acpi_tm);
    return ok;
}

void power_init(void)
{
    const volatile struct boot_info *info = (const volatile struct boot_info *)BOOT_INFO_ADDR;
    const u64 tables_before = memory_table_pages();
    if (info->magic == BOOT_INFO_UEFI) {
        const volatile uint8_t *from = (const volatile uint8_t *)&info->power;
        uint8_t *to = (uint8_t *)&acpi;
        for (size_t i = 0; i < sizeof acpi; ++i) to[i] = from[i];
    } else {
        const uint64_t rsdp = find_rsdp_phys();
        const uint64_t scan_limit = map_bios_acpi_tables(rsdp, &acpi_tm);
        (void)acpi_power_read(rsdp, scan_limit, &acpi);
        unmap_bios_acpi_tables(&acpi_tm);
    }
    const u64 tables_after = memory_table_pages();
    const u64 tables_delta = tables_after >= tables_before ? tables_after - tables_before : tables_before - tables_after;
    hw_debug_str("POWER_ACPI off=");
    hw_debug_dec(acpi.can_power_off);
    hw_debug_str(" pm1a=");
    hw_debug_hex(acpi.pm1a_control, 4);
    hw_debug_str(" s5=");
    hw_debug_dec(acpi.s5_type_a);
    hw_debug_str(" reset=");
    hw_debug_hex(acpi.reset_port, 4);
    hw_debug_str(" tbl_delta=");
    hw_debug_dec(tables_delta);
    hw_debug_str("\n");
}

int power_can_off(void) { return acpi.can_power_off; }

/* Status bits are cleared and enables turned off, so that a wake event left
 * over from the firmware does not start the machine again. */
static void quiet_pm1(uint16_t port)
{
    if (!port || acpi.pm1_event_bytes < 4U) return;
    hw_outw((uint16_t)(port + acpi.pm1_event_bytes / 2U), 0U);
    hw_outw(port, PM1_STATUS_CLEAR);
}

static void quiet_gpe(uint16_t port, unsigned bytes)
{
    if (!port) return;
    for (unsigned i = 0; i < bytes / 2U; ++i) {
        hw_outb((uint16_t)(port + bytes / 2U + i), 0U);
        hw_outb((uint16_t)(port + i), 0xffU);
    }
}

static void sleep_control(uint16_t port, unsigned type, unsigned go)
{
    if (!port) return;
    const unsigned kept = hw_inw(port) & ~(PM1_SLEEP_TYPE | PM1_SLEEP);
    hw_outw(port, (uint16_t)(kept | type << PM1_SLEEP_TYPE_SHIFT | go));
}

void power_off(void)
{
    if (!acpi.can_power_off) return;
    hw_debug_str("POWER_OFF\n");
    if (!(hw_inw(acpi.pm1a_control) & PM1_ACPI_MODE) && acpi.smi_command && acpi.acpi_enable) {
        const uint64_t end = delay_deadline(WAIT_ACPI_MODE);
        hw_outb(acpi.smi_command, acpi.acpi_enable);
        while (!(hw_inw(acpi.pm1a_control) & PM1_ACPI_MODE) && !delay_passed(end))
            __asm__ volatile("pause");
    }
    __asm__ volatile("cli" : : : "memory");
    quiet_gpe(acpi.gpe0, acpi.gpe0_bytes);
    quiet_gpe(acpi.gpe1, acpi.gpe1_bytes);
    quiet_pm1(acpi.pm1a_event);
    quiet_pm1(acpi.pm1b_event);
    /* The sleep type first, then the same value with the go bit. */
    sleep_control(acpi.pm1a_control, acpi.s5_type_a, 0U);
    sleep_control(acpi.pm1b_control, acpi.s5_type_b, 0U);
    sleep_control(acpi.pm1a_control, acpi.s5_type_a, PM1_SLEEP);
    sleep_control(acpi.pm1b_control, acpi.s5_type_b, PM1_SLEEP);
    delay_ms(WAIT_OFF);
    __asm__ volatile("sti" : : : "memory");
    hw_debug_str("POWER_OFF_FAILED\n");
}

void power_restart(void)
{
    static const struct __attribute__((packed)) { uint16_t limit; uint64_t base; } no_idt;
    hw_debug_str("POWER_RESTART\n");
    __asm__ volatile("cli" : : : "memory");
    if (acpi.reset_port) {
        hw_outb(acpi.reset_port, acpi.reset_value);
        delay_ms(WAIT_RESET);
    }
    hw_outb(CHIPSET_RESET, CHIPSET_RESET_HARD);
    delay_ms(1U);
    hw_outb(CHIPSET_RESET, CHIPSET_RESET_GO);
    delay_ms(WAIT_RESET);
    hw_outb(KEYBOARD_COMMAND, KEYBOARD_PULSE_RESET);
    delay_ms(WAIT_RESET);
    __asm__ volatile("lidt %0; int3" : : "m"(no_idt));
    for (;;) __asm__ volatile("hlt");
}
