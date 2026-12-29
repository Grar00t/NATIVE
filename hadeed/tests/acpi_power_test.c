/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * kernel/acpi_power.c on tables built here. The reader takes addresses, so
 * the tables live in a low mapping that 32-bit pointers can name. */
#define _GNU_SOURCE
#include "acpi_power.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

#define BASE 0x10000000UL
#define BYTES 0x10000UL
#define RSDP (BASE + 0x100)
#define RSDT (BASE + 0x200)
#define XSDT (BASE + 0x400)
#define FADT (BASE + 0x600)
#define DSDT (BASE + 0x1000)
#define SSDT (BASE + 0x2000)
#define END (BASE + BYTES)

static uint8_t *m(unsigned long a) { return (uint8_t *)a; }
static void w32(unsigned long a, uint32_t v) { memcpy(m(a), &v, 4); }
static void w64(unsigned long a, uint64_t v) { memcpy(m(a), &v, 8); }

static void fix(unsigned long a, size_t n, size_t at)
{
    uint8_t sum = 0;
    m(a)[at] = 0;
    for (size_t i = 0; i < n; ++i) sum = (uint8_t)(sum + m(a)[i]);
    m(a)[at] = (uint8_t)-sum;
}

static void head(unsigned long a, const char *name, uint32_t bytes)
{
    memcpy(m(a), name, 4);
    w32(a + 4, bytes);
    fix(a, bytes, 9);
}

static void aml(unsigned long a, const char *name, const uint8_t *code, size_t n)
{
    memset(m(a), 0, 0x200);
    memcpy(m(a + 36 + 10), code, n);
    head(a, name, (uint32_t)(36 + 10 + n + 6));
}

static void build(int revision)
{
    static const uint8_t code[] = {0x08, '_', 'S', '5', '_', 0x12, 0x07, 0x04, 0x0a, 0x07, 0x0a, 0x05, 0x00, 0x00};
    memset(m(BASE), 0, BYTES);
    aml(DSDT, "DSDT", code, sizeof code);
    w32(FADT + 40, DSDT);
    w32(FADT + 48, 0xb2); m(FADT)[52] = 0xa0;
    w32(FADT + 56, 0x1800); w32(FADT + 64, 0x1804); w32(FADT + 80, 0x1860);
    m(FADT)[88] = 4; m(FADT)[92] = 32;
    w32(FADT + 112, 1U << 10);
    m(FADT)[116] = 1; w64(FADT + 120, 0xcf9); m(FADT)[128] = 6;
    head(FADT, "FACP", 244);
    w32(RSDT + 36, SSDT); w32(RSDT + 40, FADT); head(RSDT, "RSDT", 44);
    w64(XSDT + 36, SSDT); w64(XSDT + 44, FADT); head(XSDT, "XSDT", 52);
    memcpy(m(RSDP), "RSD PTR ", 8);
    m(RSDP)[15] = (uint8_t)revision;
    w32(RSDP + 16, RSDT);
    fix(RSDP, 20, 8);
    if (revision >= 2) {
        w32(RSDP + 20, 36);
        w64(RSDP + 24, XSDT);
        fix(RSDP, 36, 32);
    }
}

int main(void)
{
    struct acpi_power p;
    if (mmap(m(BASE), BYTES, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != m(BASE)) {
        perror("mmap");
        return 2;
    }
    for (int revision = 0; revision <= 2; revision += 2) {
        build(revision);
        CHECK(acpi_find_rsdp(BASE, END) == RSDP);
        CHECK(acpi_power_read(RSDP, END, &p));
        CHECK(p.can_power_off && p.s5_type_a == 7 && p.s5_type_b == 5);
        CHECK(p.pm1a_control == 0x1804 && p.pm1b_control == 0 && p.pm1a_event == 0x1800);
        CHECK(p.gpe0 == 0x1860 && p.gpe0_bytes == 32 && p.pm1_event_bytes == 4);
        CHECK(p.smi_command == 0xb2 && p.acpi_enable == 0xa0);
        CHECK(p.reset_port == 0xcf9 && p.reset_value == 6);
    }
    /* \_S5_ with a two byte length and One, in an SSDT only. */
    static const uint8_t other[] = {0x08, 0x5c, '_', 'S', '5', '_', 0x12, 0x46, 0x00, 0x02, 0x01, 0x01};
    static const uint8_t nothing[] = {'_', 'S', '5', '_', 0x12, 0x07, 0x04, 0x0a, 0x07};
    aml(DSDT, "DSDT", nothing, sizeof nothing);
    CHECK(acpi_power_read(RSDP, END, &p) && !p.can_power_off && p.reset_port == 0xcf9);
    aml(SSDT, "SSDT", other, sizeof other);
    CHECK(acpi_power_read(RSDP, END, &p) && p.can_power_off && p.s5_type_a == 1 && p.s5_type_b == 1);

    /* Damage and limits. */
    build(2);
    CHECK(!acpi_power_read(0, END, &p) && !p.can_power_off);
    CHECK(!acpi_power_read(RSDP, RSDP, &p));
    CHECK(!acpi_power_read(RSDP, FADT + 100, &p));
    CHECK(acpi_power_read(RSDP, DSDT + 40, &p) && !p.can_power_off);
    m(FADT)[64] ^= 1;
    CHECK(!acpi_power_read(RSDP, END, &p) && !p.pm1a_control);
    build(2);
    m(RSDP)[9] ^= 1;
    CHECK(!acpi_power_read(RSDP, END, &p) && !acpi_find_rsdp(BASE, END));
    /* Corrupted ACPI v2 extended checksum rejects XSDT and falls back to RSDT. */
    build(2);
    w32(RSDP + 16, 0); /* remove RSDT fallback so only XSDT could succeed */
    fix(RSDP, 20, 8);
    fix(RSDP, 36, 32);
    CHECK(acpi_power_read(RSDP, END, &p) && p.can_power_off);
    m(RSDP)[32] ^= 1; /* break extended checksum */
    CHECK(!acpi_power_read(RSDP, END, &p));

    /* Random damage to the FADT and the AML, with the checksum repaired. The
     * two table addresses in the FADT stay inside the mapping, as every
     * address below the limit is readable where the reader runs. */
    srand(1);
    for (int round = 0; round < 100000; ++round) {
        build(round & 2);
        const unsigned long a = round & 1 ? FADT : DSDT;
        for (int k = rand() % 6; k >= 0; --k)
            m(a)[4 + rand() % (a == FADT ? 240 : 62)] = (uint8_t)rand();
        w32(FADT + 40, (uint32_t)(BASE + (unsigned)rand() % BYTES));
        w64(FADT + 140, BASE + (unsigned)rand() % BYTES);
        uint32_t length;
        memcpy(&length, m(a + 4), 4);
        if (round & 4) w32(a + 4, length = a == FADT ? 244 : 66);
        fix(FADT, 244, 9);
        if (length <= END - a) fix(a, length, 9);
        (void)acpi_power_read(RSDP, END, &p);
    }
    printf("acpi-power-test: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
