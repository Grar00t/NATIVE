/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_ACPI_MADT_H
#define HADEED_ACPI_MADT_H

#include <stdint.h>

#define ACPI_MADT_MAX_CPUS    64U
#define ACPI_MADT_MAX_IOAPICS  8U
#define ACPI_MADT_MAX_ISOS    16U
#define ACPI_MADT_CPU_ENABLED  1U /* acpi_madt_cpu.flags: present and usable */

struct acpi_madt_cpu {
    uint32_t acpi_uid;
    uint32_t apic_id;
    uint32_t flags;
};

struct acpi_madt_ioapic {
    uint8_t id;
    uint32_t mmio_addr;
    uint32_t gsi_base;
};

struct acpi_madt_iso {
    uint8_t bus;
    uint8_t source;
    uint32_t gsi;
    uint16_t flags;
};

struct acpi_madt {
    uint64_t lapic_addr;
    uint32_t flags;
    uint32_t cpu_count;
    uint32_t ioapic_count;
    uint32_t iso_count;
    struct acpi_madt_cpu cpus[ACPI_MADT_MAX_CPUS];
    struct acpi_madt_ioapic ioapics[ACPI_MADT_MAX_IOAPICS];
    struct acpi_madt_iso isos[ACPI_MADT_MAX_ISOS];
};

/* Parse a raw MADT ("APIC") table buffer (checksum verified). Returns 1 on success. */
int acpi_madt_parse(const uint8_t *table, uint32_t length, struct acpi_madt *out);

/* Walk RSDP -> RSDT/XSDT -> "APIC" within [0, limit) and parse MADT. Returns 1 on success. */
int acpi_madt_read(uint64_t rsdp, uint64_t limit, struct acpi_madt *out);

/* Walk RSDP -> RSDT/XSDT -> "HPET" within [0, limit) and extract MMIO base. Returns 1 on success. */
int acpi_hpet_read(uint64_t rsdp, uint64_t limit, uint64_t *out_mmio_addr);

/* Resolve an ISA IRQ (0..15) using MADT interrupt source overrides.
 * Returns GSI and IOAPIC low-dword polarity/trigger flags (IOAPIC_FLAG_*). */
void acpi_madt_resolve_isa_irq(const struct acpi_madt *madt, uint8_t isa_irq,
                               uint32_t *out_gsi, uint32_t *out_flags);

#endif /* HADEED_ACPI_MADT_H */
