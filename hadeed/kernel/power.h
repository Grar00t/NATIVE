/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_KERNEL_POWER_H
#define HADEED_KERNEL_POWER_H

/* Reads the ACPI figures the UEFI loader left, or the tables after a BIOS
 * boot. */
void power_init(void);
/* 1 when the tables say how to switch this machine off. */
int power_can_off(void);
/* Switches the machine off. Returns only when that did not work. */
void power_off(void);
/* Restarts the machine: the ACPI reset register, the chipset reset port, the
 * keyboard controller, then a triple fault. */
__attribute__((noreturn)) void power_restart(void);

#endif
