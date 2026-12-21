/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * What the ACPI tables say about power off and restart: the fixed registers
 * from the FADT and the sleep type of the _S5_ package. Only reads memory, so
 * the UEFI loader, the kernel and tests/acpi_power_test.c share it. */
#ifndef HADEED_ACPI_POWER_H
#define HADEED_ACPI_POWER_H

#include <stdint.h>

struct acpi_power {
    uint16_t pm1a_control, pm1b_control;  /* I/O ports; 0 when absent */
    uint16_t pm1a_event, pm1b_event;
    uint16_t gpe0, gpe1, smi_command, reset_port;
    uint8_t pm1_event_bytes, gpe0_bytes, gpe1_bytes;
    uint8_t acpi_enable;                  /* written to smi_command */
    uint8_t s5_type_a, s5_type_b;
    uint8_t reset_value;
    uint8_t can_power_off;                /* pm1a_control and _S5_ are known */
};

/* Reads the tables that start at rsdp. Nothing at or above limit is read.
 * 1 when a FADT was found, with *out filled; otherwise *out is all zero. */
int acpi_power_read(uint64_t rsdp, uint64_t limit, struct acpi_power *out);
/* The RSDP in [from, to), on a 16-byte boundary, or 0. */
uint64_t acpi_find_rsdp(uint64_t from, uint64_t to);

#endif
