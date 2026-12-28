/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "acpi_madt.h"
#include "apic.h"

#define RSDP_BYTES       20U
#define TABLE_HEADER     36U
#define MADT_HEADER      44U
#define TABLE_MAX        (4U << 20)

#define MADT_TYPE_LAPIC      0U
#define MADT_TYPE_IOAPIC     1U
#define MADT_TYPE_ISO        2U
#define MADT_TYPE_LAPIC_ADDR 5U
#define MADT_TYPE_X2APIC     9U
#define HPET_TABLE_MIN       56U

#define MADT_LAPIC_ENABLED        ACPI_MADT_CPU_ENABLED
#define MADT_LAPIC_ID_NONE        0xFFU /* xAPIC broadcast: never one CPU */
#define MADT_LAPIC_ONLINE_CAPABLE 2U

static const uint8_t *at(uint64_t address) { return (const uint8_t *)(uintptr_t)address; }

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int sig_is(const uint8_t *p, const char *s)
{
    while (*s) {
        if (*p++ != (uint8_t)*s++) return 0;
    }
    return 1;
}

static int sums_to_zero(const uint8_t *p, uint32_t bytes)
{
    uint8_t sum = 0U;
    while (bytes--) sum = (uint8_t)(sum + *p++);
    return sum == 0U;
}

static const uint8_t *read_table(uint64_t address, uint64_t limit, uint32_t *bytes)
{
    if (!address || address >= limit || limit - address < TABLE_HEADER) return 0;
    const uint32_t length = rd32(at(address) + 4);
    if (length < TABLE_HEADER || length > TABLE_MAX || length > limit - address) return 0;
    if (!sums_to_zero(at(address), length)) return 0;
    *bytes = length;
    return at(address);
}

int acpi_madt_parse(const uint8_t *table, uint32_t length, struct acpi_madt *out)
{
    volatile uint8_t *clear = (volatile uint8_t *)out;
    for (unsigned i = 0; i < sizeof *out; ++i) clear[i] = 0U;

    if (!table || !out || length < MADT_HEADER || length > TABLE_MAX) return 0;
    if (!sig_is(table, "APIC")) return 0;
    const uint32_t tbl_len = rd32(table + 4);
    if (tbl_len < MADT_HEADER || tbl_len > length) return 0;
    if (!sums_to_zero(table, tbl_len)) return 0;

    out->lapic_addr = (uint64_t)rd32(table + 36);
    out->flags = rd32(table + 40);

    uint32_t off = MADT_HEADER;
    while (off + 2U <= tbl_len) {
        const uint8_t type = table[off];
        const uint8_t elen = table[off + 1U];
        if (elen < 2U || elen > tbl_len - off) return 0;

        if (type == MADT_TYPE_LAPIC && elen >= 8U) {
            const uint32_t flags = rd32(table + off + 4U);
            if (table[off + 3U] != MADT_LAPIC_ID_NONE && (flags & (MADT_LAPIC_ENABLED | MADT_LAPIC_ONLINE_CAPABLE)) != 0U &&
                out->cpu_count < ACPI_MADT_MAX_CPUS) {
                const uint32_t id = table[off + 3U];
                int dup = 0;
                for (uint32_t k = 0U; k < out->cpu_count; ++k) {
                    if (out->cpus[k].apic_id == id) { dup = 1; break; }
                }
                if (!dup) {
                    struct acpi_madt_cpu *c = &out->cpus[out->cpu_count++];
                    c->acpi_uid = table[off + 2U];
                    c->apic_id = id;
                    c->flags = flags;
                }
            }
        } else if (type == MADT_TYPE_X2APIC && elen >= 16U) {
            const uint32_t id = rd32(table + off + 4U);
            const uint32_t flags = rd32(table + off + 8U);
            if (id != 0xFFFFFFFFU &&
                (flags & (MADT_LAPIC_ENABLED | MADT_LAPIC_ONLINE_CAPABLE)) != 0U &&
                out->cpu_count < ACPI_MADT_MAX_CPUS) {
                int dup = 0;
                for (uint32_t k = 0U; k < out->cpu_count; ++k) {
                    if (out->cpus[k].apic_id == id) { dup = 1; break; }
                }
                if (!dup) {
                    struct acpi_madt_cpu *c = &out->cpus[out->cpu_count++];
                    c->acpi_uid = rd32(table + off + 12U);
                    c->apic_id = id;
                    c->flags = flags;
                }
            }
        } else if (type == MADT_TYPE_IOAPIC && elen >= 12U) {
            if (out->ioapic_count < ACPI_MADT_MAX_IOAPICS) {
                struct acpi_madt_ioapic *io = &out->ioapics[out->ioapic_count++];
                io->id = table[off + 2U];
                io->mmio_addr = rd32(table + off + 4U);
                io->gsi_base = rd32(table + off + 8U);
            }
        } else if (type == MADT_TYPE_ISO && elen >= 10U) {
            if (out->iso_count < ACPI_MADT_MAX_ISOS) {
                struct acpi_madt_iso *iso = &out->isos[out->iso_count++];
                iso->bus = table[off + 2U];
                iso->source = table[off + 3U];
                iso->gsi = rd32(table + off + 4U);
                iso->flags = rd16(table + off + 8U);
            }
        } else if (type == MADT_TYPE_LAPIC_ADDR && elen >= 12U) {
            const uint64_t override_addr = rd64(table + off + 4U);
            if (override_addr != 0ULL) out->lapic_addr = override_addr;
        }
        off += elen;
    }

    return out->lapic_addr != 0ULL && out->ioapic_count > 0U && out->cpu_count > 0U;
}

int acpi_madt_read(uint64_t rsdp, uint64_t limit, struct acpi_madt *out)
{
    volatile uint8_t *clear = (volatile uint8_t *)out;
    for (unsigned i = 0; i < sizeof *out; ++i) clear[i] = 0U;

    if (!rsdp || rsdp >= limit || limit - rsdp < TABLE_HEADER) return 0;
    if (!sig_is(at(rsdp), "RSD PTR ") || !sums_to_zero(at(rsdp), RSDP_BYTES)) return 0;

    uint32_t root_bytes = 0U, entry = 8U;
    const uint8_t *root = 0;
    if (at(rsdp)[15] >= 2U) {
        const uint32_t ext_len = rd32(at(rsdp) + 20);
        if (ext_len >= 36U && ext_len <= 1024U && ext_len <= limit - rsdp &&
            sums_to_zero(at(rsdp), ext_len)) {
            root = read_table(rd64(at(rsdp) + 24), limit, &root_bytes);
        }
    }
    if (!root) {
        root = read_table(rd32(at(rsdp) + 16), limit, &root_bytes);
        entry = 4U;
    }
    if (!root) return 0;

    for (uint32_t i = TABLE_HEADER; i + entry <= root_bytes; i += entry) {
        uint32_t bytes = 0U;
        const uint64_t a = entry == 8U ? rd64(root + i) : rd32(root + i);
        const uint8_t *t = read_table(a, limit, &bytes);
        if (t && sig_is(t, "APIC")) {
            return acpi_madt_parse(t, bytes, out);
        }
    }
    return 0;
}

int acpi_hpet_read(uint64_t rsdp, uint64_t limit, uint64_t *out_mmio_addr)
{
    if (out_mmio_addr) *out_mmio_addr = 0ULL;
    if (!rsdp || !out_mmio_addr || rsdp >= limit || limit - rsdp < TABLE_HEADER) return 0;
    if (!sig_is(at(rsdp), "RSD PTR ") || !sums_to_zero(at(rsdp), RSDP_BYTES)) return 0;

    uint32_t root_bytes = 0U, entry = 8U;
    const uint8_t *root = 0;
    if (at(rsdp)[15] >= 2U) {
        const uint32_t ext_len = rd32(at(rsdp) + 20);
        if (ext_len >= 36U && ext_len <= 1024U && ext_len <= limit - rsdp &&
            sums_to_zero(at(rsdp), ext_len)) {
            root = read_table(rd64(at(rsdp) + 24), limit, &root_bytes);
        }
    }
    if (!root) {
        root = read_table(rd32(at(rsdp) + 16), limit, &root_bytes);
        entry = 4U;
    }
    if (!root) return 0;

    for (uint32_t i = TABLE_HEADER; i + entry <= root_bytes; i += entry) {
        uint32_t bytes = 0U;
        const uint64_t a = entry == 8U ? rd64(root + i) : rd32(root + i);
        const uint8_t *t = read_table(a, limit, &bytes);
        if (t && sig_is(t, "HPET") && bytes >= HPET_TABLE_MIN) {
            /* Generic Address Structure at offset 40: space_id==0 (System Memory), addr at 44. */
            if (t[40] == 0U) {
                const uint64_t base = rd64(t + 44);
                if (base != 0ULL) {
                    *out_mmio_addr = base;
                    return 1;
                }
            }
        }
    }
    return 0;
}

void acpi_madt_resolve_isa_irq(const struct acpi_madt *madt, uint8_t isa_irq,
                               uint32_t *out_gsi, uint32_t *out_flags)
{
    uint32_t gsi = isa_irq;
    uint32_t flags = 0U; /* ISA default: active-high, edge-triggered */

    if (madt) {
        for (uint32_t i = 0U; i < madt->iso_count; ++i) {
            const struct acpi_madt_iso *iso = &madt->isos[i];
            if (iso->bus == 0U && iso->source == isa_irq) {
                const uint16_t pol = iso->flags & 3U;
                const uint16_t trig = (uint16_t)((iso->flags >> 2) & 3U);
                gsi = iso->gsi;
                flags = 0U;
                if (pol == 3U) flags |= IOAPIC_FLAG_ACTIVE_LOW;
                if (trig == 3U) flags |= IOAPIC_FLAG_LEVEL_TRIGGERED;
                break;
            }
        }
    }
    if (out_gsi) *out_gsi = gsi;
    if (out_flags) *out_flags = flags;
}
