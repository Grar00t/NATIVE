/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * How the desktop kernel was started. boot/uefi/BOOTX64.EFI writes
 * BOOT_INFO_UEFI at BOOT_INFO_ADDR before it jumps to the kernel;
 * desktop/stage1.asm (BIOS) never writes that address. */
#ifndef HADEED_BOOT_INFO_H
#define HADEED_BOOT_INFO_H

#define BOOT_INFO_ADDR 0x6700UL
/* "HADUEFI1" read as a little-endian 64-bit value. */
#define BOOT_INFO_UEFI 0x3149464555444148ULL

#endif
