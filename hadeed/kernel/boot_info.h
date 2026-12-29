/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * How the desktop kernel was started. boot/uefi/BOOTX64.EFI writes
 * this structure at BOOT_INFO_ADDR before it jumps to the kernel;
 * desktop/stage1.asm (BIOS) never writes that address. */
#ifndef HADEED_BOOT_INFO_H
#define HADEED_BOOT_INFO_H

#include "acpi_power.h"

#define BOOT_INFO_ADDR 0x6700UL
/* "HADUEFI1" read as a little-endian 64-bit value. */
#define BOOT_INFO_UEFI 0x3149464555444148ULL
/* The loader's GDT starts here. */
#define BOOT_INFO_END 0x6800UL

struct boot_info {
    uint64_t magic;            /* BOOT_INFO_UEFI */
    struct acpi_power power;   /* all zero without ACPI tables */
    uint64_t rsdp;             /* ACPI RSDP physical address, or 0 */
};
_Static_assert(BOOT_INFO_ADDR + sizeof(struct boot_info) <= BOOT_INFO_END, "boot info fits");

#endif
