/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_KERNEL_POWER_H
#define HADEED_KERNEL_POWER_H

#include <stdint.h>

struct acpi_madt;

/* Reads the ACPI figures the UEFI loader left, or the tables after a BIOS
 * boot. */
void power_init(void);
/* Reads the ACPI MADT ("APIC") table via temporary RO+UC mappings (BIOS or UEFI).
 * When simulate_corrupt != 0, flips a checksum bit before parsing to test fallback.
 * Returns 1 on success, 0 if no valid MADT is found. */
int power_read_madt(struct acpi_madt *out);
int power_read_madt_checked(struct acpi_madt *out, int simulate_corrupt);
/* Reads the ACPI HPET MMIO base via temporary RO+UC mappings. Returns 1 on success. */
int power_read_hpet(uint64_t *out_mmio_addr);
/* 1 when the tables say how to switch this machine off. */
int power_can_off(void);
/* Switches the machine off. Returns only when that did not work. */
void power_off(void);
/* Restarts the machine: the ACPI reset register, the chipset reset port, the
 * keyboard controller, then a triple fault. */
__attribute__((noreturn)) void power_restart(void);

#endif
