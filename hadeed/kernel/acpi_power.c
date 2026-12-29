/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "acpi_power.h"

#define RSDP_BYTES 20U
#define TABLE_HEADER 36U
#define TABLE_MAX (4U << 20)
#define ADDRESS_SPACE_IO 1U

/* FADT offsets (ACPI 6.5, 5.2.9). */
#define FADT_DSDT 40U
#define FADT_SMI_COMMAND 48U
#define FADT_ACPI_ENABLE 52U
#define FADT_PM1A_EVENT 56U
#define FADT_PM1B_EVENT 60U
#define FADT_PM1A_CONTROL 64U
#define FADT_PM1B_CONTROL 68U
#define FADT_GPE0 80U
#define FADT_GPE1 84U
#define FADT_PM1_EVENT_BYTES 88U
#define FADT_GPE0_BYTES 92U
#define FADT_GPE1_BYTES 93U
#define FADT_BYTES_V1 116U
#define FADT_FLAGS 112U
#define FADT_RESET_REGISTER 116U
#define FADT_RESET_VALUE 128U
#define FADT_X_DSDT 140U
#define FLAG_RESET (1U << 10)
#define FLAG_HARDWARE_REDUCED (1U << 20)

/* AML bytes of Name (_S5_, Package () {...}). */
#define AML_ZERO 0x00U
#define AML_ONE 0x01U
#define AML_NAME 0x08U
#define AML_BYTE 0x0aU
#define AML_WORD 0x0bU
#define AML_DWORD 0x0cU
#define AML_PACKAGE 0x12U
#define AML_ROOT 0x5cU

static const uint8_t *at(uint64_t address) { return (const uint8_t *)(uintptr_t)address; }
static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static int is(const uint8_t *p, const char *text)
{
    while (*text) if (*p++ != (uint8_t)*text++) return 0;
    return 1;
}

static int sums_to_zero(const uint8_t *p, uint32_t bytes)
{
    uint8_t sum = 0;
    while (bytes--) sum = (uint8_t)(sum + *p++);
    return sum == 0U;
}

/* The table at an address when all of it is readable and its checksum holds. */
static const uint8_t *table(uint64_t address, uint64_t limit, uint32_t *bytes)
{
    if (!address || address >= limit || limit - address < TABLE_HEADER) return 0;
    const uint32_t length = rd32(at(address) + 4);
    if (length < TABLE_HEADER || length > TABLE_MAX || length > limit - address) return 0;
    if (!sums_to_zero(at(address), length)) return 0;
    *bytes = length;
    return at(address);
}

/* One integer of a package: its value and the bytes it takes, 0 on another
 * kind of element. */
static uint32_t aml_integer(const uint8_t *p, uint32_t left, uint8_t *value)
{
    if (!left) return 0;
    if (p[0] == AML_ZERO || p[0] == AML_ONE) { *value = p[0]; return 1; }
    const uint32_t bytes = p[0] == AML_BYTE ? 2U : p[0] == AML_WORD ? 3U
                         : p[0] == AML_DWORD ? 5U : 0U;
    if (!bytes || bytes > left) return 0;
    *value = p[1];
    return bytes;
}

static int find_s5(const uint8_t *t, uint32_t bytes, struct acpi_power *out)
{
    for (uint32_t i = TABLE_HEADER; i + 8U < bytes; ++i) {
        if (!is(t + i, "_S5_") || t[i + 4U] != AML_PACKAGE) continue;
        if (!(t[i - 1U] == AML_NAME || (t[i - 1U] == AML_ROOT && t[i - 2U] == AML_NAME))) continue;
        /* PkgLength (1 to 4 bytes), then the number of elements. */
        uint32_t p = i + 5U;
        p += 1U + (t[p] >> 6);
        if (p >= bytes || t[p] < 1U) continue;
        const uint8_t elements = t[p++];
        uint8_t a = 0, b = 0;
        if (p >= bytes) continue;
        const uint32_t used = aml_integer(t + p, bytes - p, &a);
        if (!used) continue;
        if (elements > 1U && !aml_integer(t + p + used, bytes - p - used, &b)) continue;
        out->s5_type_a = a & 7U;
        out->s5_type_b = b & 7U;
        return 1;
    }
    return 0;
}

uint64_t acpi_find_rsdp(uint64_t from, uint64_t to)
{
    for (uint64_t a = (from + 15U) & ~15ULL; a + RSDP_BYTES <= to; a += 16U)
        if (is(at(a), "RSD PTR ") && sums_to_zero(at(a), RSDP_BYTES)) return a;
    return 0;
}

int acpi_power_read(uint64_t rsdp, uint64_t limit, struct acpi_power *out)
{
    volatile uint8_t *clear = (volatile uint8_t *)out;
    for (unsigned i = 0; i < sizeof *out; ++i) clear[i] = 0;
    if (!rsdp || rsdp >= limit || limit - rsdp < TABLE_HEADER) return 0;
    if (!is(at(rsdp), "RSD PTR ") || !sums_to_zero(at(rsdp), RSDP_BYTES)) return 0;

    uint32_t root_bytes = 0, fadt_bytes = 0, bytes = 0, entry = 8;
    const uint8_t *root = 0, *fadt = 0;
    if (at(rsdp)[15] >= 2U) {
        const uint32_t ext_len = rd32(at(rsdp) + 20);
        if (ext_len >= 36U && ext_len <= 1024U && ext_len <= limit - rsdp &&
            sums_to_zero(at(rsdp), ext_len)) {
            root = table(rd64(at(rsdp) + 24), limit, &root_bytes);
        }
    }
    if (!root) {
        root = table(rd32(at(rsdp) + 16), limit, &root_bytes);
        entry = 4;
    }
    if (!root) return 0;
    for (uint32_t i = TABLE_HEADER; i + entry <= root_bytes && !fadt; i += entry) {
        const uint64_t a = entry == 8U ? rd64(root + i) : rd32(root + i);
        const uint8_t *t = table(a, limit, &bytes);
        if (t && is(t, "FACP") && bytes >= FADT_BYTES_V1) { fadt = t; fadt_bytes = bytes; }
    }
    if (!fadt) return 0;

    const uint32_t flags = rd32(fadt + FADT_FLAGS);
    if ((flags & FLAG_RESET) && fadt_bytes > FADT_RESET_VALUE &&
        fadt[FADT_RESET_REGISTER] == ADDRESS_SPACE_IO) {
        out->reset_port = (uint16_t)rd64(fadt + FADT_RESET_REGISTER + 4U);
        out->reset_value = fadt[FADT_RESET_VALUE];
    }
    if (flags & FLAG_HARDWARE_REDUCED) return 1; /* no PM1 registers */
    out->pm1a_control = (uint16_t)rd32(fadt + FADT_PM1A_CONTROL);
    out->pm1b_control = (uint16_t)rd32(fadt + FADT_PM1B_CONTROL);
    out->pm1a_event = (uint16_t)rd32(fadt + FADT_PM1A_EVENT);
    out->pm1b_event = (uint16_t)rd32(fadt + FADT_PM1B_EVENT);
    out->pm1_event_bytes = fadt[FADT_PM1_EVENT_BYTES];
    out->gpe0 = (uint16_t)rd32(fadt + FADT_GPE0);
    out->gpe1 = (uint16_t)rd32(fadt + FADT_GPE1);
    out->gpe0_bytes = fadt[FADT_GPE0_BYTES];
    out->gpe1_bytes = fadt[FADT_GPE1_BYTES];
    out->smi_command = (uint16_t)rd32(fadt + FADT_SMI_COMMAND);
    out->acpi_enable = fadt[FADT_ACPI_ENABLE];

    const uint8_t *dsdt = 0;
    if (fadt_bytes >= FADT_X_DSDT + 8U) dsdt = table(rd64(fadt + FADT_X_DSDT), limit, &bytes);
    if (!dsdt) dsdt = table(rd32(fadt + FADT_DSDT), limit, &bytes);
    int found = dsdt && find_s5(dsdt, bytes, out);
    for (uint32_t i = TABLE_HEADER; i + entry <= root_bytes && !found; i += entry) {
        const uint8_t *t = table(entry == 8U ? rd64(root + i) : rd32(root + i), limit, &bytes);
        found = t && is(t, "SSDT") && find_s5(t, bytes, out);
    }
    out->can_power_off = found && out->pm1a_control;
    return 1;
}
