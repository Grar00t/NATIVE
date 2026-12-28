/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "acpi_madt.h"
#include "apic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static void fix_checksum(uint8_t *buf, uint32_t len, uint32_t csum_off)
{
    uint8_t sum = 0U;
    buf[csum_off] = 0U;
    for (uint32_t i = 0; i < len; ++i) sum = (uint8_t)(sum + buf[i]);
    buf[csum_off] = (uint8_t)(0U - sum);
}

static void test_madt_entries_and_isos(void)
{
    uint8_t buf[256];
    memset(buf, 0, sizeof buf);
    memcpy(buf, "APIC", 4);
    wr32(buf + 36, 0xFEE00000U);
    wr32(buf + 40, 1U); /* PCAT_COMPAT */

    uint32_t p = 44U;
    /* Enabled CPU 0 (APIC ID 0) */
    buf[p] = 0U; buf[p + 1] = 8U; buf[p + 2] = 0U; buf[p + 3] = 0U; wr32(buf + p + 4, 1U); p += 8U;
    /* Disabled CPU 1 (flags=0: must be skipped) */
    buf[p] = 0U; buf[p + 1] = 8U; buf[p + 2] = 1U; buf[p + 3] = 2U; wr32(buf + p + 4, 0U); p += 8U;
    /* Online-capable CPU 2 (flags=2: must be kept) */
    buf[p] = 0U; buf[p + 1] = 8U; buf[p + 2] = 2U; buf[p + 3] = 4U; wr32(buf + p + 4, 2U); p += 8U;
    /* APIC ID 0xFF, the xAPIC broadcast, marked enabled: must be skipped */
    buf[p] = 0U; buf[p + 1] = 8U; buf[p + 2] = 3U; buf[p + 3] = 0xFFU; wr32(buf + p + 4, 1U); p += 8U;
    /* IOAPIC 0 at 0xFEC00000, GSI base 0 */
    buf[p] = 1U; buf[p + 1] = 12U; buf[p + 2] = 1U; wr32(buf + p + 4, 0xFEC00000U); wr32(buf + p + 8, 0U); p += 12U;
    /* ISO: IRQ 0 -> GSI 2 (default flags=0) */
    buf[p] = 2U; buf[p + 1] = 10U; buf[p + 2] = 0U; buf[p + 3] = 0U; wr32(buf + p + 4, 2U); wr16(buf + p + 8, 0U); p += 10U;
    /* ISO: IRQ 9 -> GSI 9 (active-low=3, level-triggered=3 -> 0x0F) */
    buf[p] = 2U; buf[p + 1] = 10U; buf[p + 2] = 0U; buf[p + 3] = 9U; wr32(buf + p + 4, 9U); wr16(buf + p + 8, 0x000FU); p += 10U;
    /* 64-bit LAPIC address override */
    buf[p] = 5U; buf[p + 1] = 12U; wr64(buf + p + 4, 0x00000001FEE00000ULL); p += 12U;

    wr32(buf + 4, p);
    fix_checksum(buf, p, 9U);

    struct acpi_madt madt;
    CHECK(acpi_madt_parse(buf, p, &madt) == 1);
    CHECK(madt.lapic_addr == 0x00000001FEE00000ULL);
    CHECK(madt.flags == 1U);
    CHECK(madt.cpu_count == 2U);
    CHECK(madt.cpus[0].apic_id == 0U);
    CHECK(madt.cpus[1].apic_id == 4U);
    CHECK(madt.ioapic_count == 1U);
    CHECK(madt.ioapics[0].mmio_addr == 0xFEC00000U);
    CHECK(madt.ioapics[0].gsi_base == 0U);
    CHECK(madt.iso_count == 2U);

    uint32_t gsi = 99U, flags = 99U;
    acpi_madt_resolve_isa_irq(&madt, 0U, &gsi, &flags);
    CHECK(gsi == 2U && flags == 0U);

    acpi_madt_resolve_isa_irq(&madt, 1U, &gsi, &flags);
    CHECK(gsi == 1U && flags == 0U);

    acpi_madt_resolve_isa_irq(&madt, 9U, &gsi, &flags);
    CHECK(gsi == 9U && flags == (IOAPIC_FLAG_ACTIVE_LOW | IOAPIC_FLAG_LEVEL_TRIGGERED));

    /* Corrupt checksum must be rejected. */
    buf[9] ^= 1U;
    CHECK(acpi_madt_parse(buf, p, &madt) == 0);
    buf[9] ^= 1U;

    /* Truncated entry length must be rejected. */
    buf[45] = 1U;
    fix_checksum(buf, p, 9U);
    CHECK(acpi_madt_parse(buf, p, &madt) == 0);
}

static void test_rsdp_xsdt_walk(void)
{
    uint8_t rsdp[36], xsdt[44], madt_raw[64];
    memset(rsdp, 0, sizeof rsdp);
    memset(xsdt, 0, sizeof xsdt);
    memset(madt_raw, 0, sizeof madt_raw);

    memcpy(madt_raw, "APIC", 4);
    wr32(madt_raw + 36, 0xFEE00000U);
    uint32_t m = 44U;
    madt_raw[m] = 0U; madt_raw[m + 1] = 8U; madt_raw[m + 3] = 0U; wr32(madt_raw + m + 4, 1U); m += 8U;
    madt_raw[m] = 1U; madt_raw[m + 1] = 12U; wr32(madt_raw + m + 4, 0xFEC00000U); m += 12U;
    wr32(madt_raw + 4, m);
    fix_checksum(madt_raw, m, 9U);

    memcpy(xsdt, "XSDT", 4);
    wr32(xsdt + 4, 44U);
    wr64(xsdt + 36, (uint64_t)(uintptr_t)madt_raw);
    fix_checksum(xsdt, 44U, 9U);

    memcpy(rsdp, "RSD PTR ", 8);
    rsdp[15] = 2U;
    wr32(rsdp + 20, 36U);
    wr64(rsdp + 24, (uint64_t)(uintptr_t)xsdt);
    fix_checksum(rsdp, 20U, 8U);
    fix_checksum(rsdp, 36U, 32U);

    struct acpi_madt out;
    CHECK(acpi_madt_read((uint64_t)(uintptr_t)rsdp, ~0ULL, &out) == 1);
    CHECK(out.cpu_count == 1U && out.ioapic_count == 1U);
    CHECK(out.lapic_addr == 0xFEE00000ULL);
}

static void test_x2apic_and_hpet(void)
{
    uint8_t rsdp[36], xsdt[52], madt_raw[96], hpet_raw[56];
    memset(rsdp, 0, sizeof rsdp);
    memset(xsdt, 0, sizeof xsdt);
    memset(madt_raw, 0, sizeof madt_raw);
    memset(hpet_raw, 0, sizeof hpet_raw);

    /* MADT with Type 0 (APIC ID 0) + duplicate Type 9 (ID 0) + Type 9 (ID 260) + IOAPIC */
    memcpy(madt_raw, "APIC", 4);
    wr32(madt_raw + 36, 0xFEE00000U);
    uint32_t m = 44U;
    madt_raw[m] = 0U; madt_raw[m + 1] = 8U; madt_raw[m + 3] = 0U; wr32(madt_raw + m + 4, 1U); m += 8U;
    madt_raw[m] = 9U; madt_raw[m + 1] = 16U; wr32(madt_raw + m + 4, 0U); wr32(madt_raw + m + 8, 1U); m += 16U;
    madt_raw[m] = 9U; madt_raw[m + 1] = 16U; wr32(madt_raw + m + 4, 260U); wr32(madt_raw + m + 8, 1U); m += 16U;
    madt_raw[m] = 1U; madt_raw[m + 1] = 12U; wr32(madt_raw + m + 4, 0xFEC00000U); m += 12U;
    wr32(madt_raw + 4, m);
    fix_checksum(madt_raw, m, 9U);

    /* HPET table with System Memory GAS at 0xFED00000 */
    memcpy(hpet_raw, "HPET", 4);
    wr32(hpet_raw + 4, 56U);
    hpet_raw[40] = 0U; /* System Memory */
    wr64(hpet_raw + 44, 0xFED00000ULL);
    fix_checksum(hpet_raw, 56U, 9U);

    memcpy(xsdt, "XSDT", 4);
    wr32(xsdt + 4, 52U);
    wr64(xsdt + 36, (uint64_t)(uintptr_t)madt_raw);
    wr64(xsdt + 44, (uint64_t)(uintptr_t)hpet_raw);
    fix_checksum(xsdt, 52U, 9U);

    memcpy(rsdp, "RSD PTR ", 8);
    rsdp[15] = 2U;
    wr32(rsdp + 20, 36U);
    wr64(rsdp + 24, (uint64_t)(uintptr_t)xsdt);
    fix_checksum(rsdp, 20U, 8U);
    fix_checksum(rsdp, 36U, 32U);

    struct acpi_madt out;
    CHECK(acpi_madt_read((uint64_t)(uintptr_t)rsdp, ~0ULL, &out) == 1);
    CHECK(out.cpu_count == 2U);
    CHECK(out.cpus[0].apic_id == 0U && out.cpus[1].apic_id == 260U);

    uint64_t hpet_base = 0ULL;
    CHECK(acpi_hpet_read((uint64_t)(uintptr_t)rsdp, ~0ULL, &hpet_base) == 1);
    CHECK(hpet_base == 0xFED00000ULL);

    /* Reject non-memory HPET address space. */
    hpet_raw[40] = 1U;
    fix_checksum(hpet_raw, 56U, 9U);
    CHECK(acpi_hpet_read((uint64_t)(uintptr_t)rsdp, ~0ULL, &hpet_base) == 0);
}

static void test_hpet_counter_width(void)
{
    /* 32-bit counter across its wrap, and the same readings at 64 bits. */
    CHECK(hpet_elapsed(0ULL, 0xFFFFFFF0ULL, 0x10ULL) == 0x20ULL);
    CHECK(hpet_elapsed(0ULL, 100ULL, 350ULL) == 250ULL);
    CHECK(hpet_elapsed(HPET_CAP_64BIT, 0xFFFFFFF0ULL, 0x100000010ULL) == 0x20ULL);
}

static void test_ioapic_gsi_selection(void)
{
    uint8_t pin = 0xFFU;
    /* Two IOAPICs listed out of GSI order: IOAPIC 0 owns 24..47, IOAPIC 1 owns 0..23. */
    const struct ioapic_range unordered[2] = {
        { 24U, 24U },
        {  0U, 24U },
    };
    CHECK(ioapic_find_gsi(unordered, 2U, 1U, &pin) == 1 && pin == 1U);
    CHECK(ioapic_find_gsi(unordered, 2U, 12U, &pin) == 1 && pin == 12U);
    CHECK(ioapic_find_gsi(unordered, 2U, 24U, &pin) == 0 && pin == 0U);
    CHECK(ioapic_find_gsi(unordered, 2U, 47U, &pin) == 0 && pin == 23U);
    CHECK(ioapic_find_gsi(unordered, 2U, 48U, &pin) == -1);

    /* Gap between two IOAPICs (16..23 unowned) must reject, and empty entries skipped. */
    const struct ioapic_range gapped[3] = {
        {  0U, 16U },
        { 16U,  0U },
        { 24U, 24U },
    };
    CHECK(ioapic_find_gsi(gapped, 3U, 15U, &pin) == 0 && pin == 15U);
    CHECK(ioapic_find_gsi(gapped, 3U, 20U, &pin) == -1);
    CHECK(ioapic_find_gsi(gapped, 3U, 24U, &pin) == 2 && pin == 0U);
}

int main(void)
{
    test_hpet_counter_width();
    test_ioapic_gsi_selection();
    test_madt_entries_and_isos();
    test_rsdp_xsdt_walk();
    test_x2apic_and_hpet();
    puts("acpi_madt_test: MADT entries, IOAPIC GSI selection, broadcast ID, HPET wrap, x2APIC IDs, ISOs, 64-bit LAPIC override, HPET table, XSDT walk and corrupt-table rejection passed");
    return 0;
}
