/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_SMP_H
#define HADEED_SMP_H

#include "acpi_madt.h"
#include <stdint.h>

/* Bring up all application processors listed in MADT via INIT-SIPI-SIPI.
 * APs switch to 64-bit long mode, enable their LAPIC, register as online,
 * and halt cleanly (no scheduling on APs yet). Returns total online CPUs.
 * test_late_ap holds the first AP past its deadline, for the QEMU test. */
uint32_t smp_boot_aps(const struct acpi_madt *madt, int test_late_ap);

uint32_t smp_online_cpus(void);
uint32_t smp_total_cpus(void);

#endif /* HADEED_SMP_H */
