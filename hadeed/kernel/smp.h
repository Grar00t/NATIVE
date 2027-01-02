/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_SMP_H
#define HADEED_SMP_H

#include "acpi_madt.h"
#include <stdint.h>

#define SMP_MAX_WORKERS 16U

struct smp_cpu {
    uint32_t apic_id;
    uint32_t worker_id;
    volatile uint32_t online;
    uint64_t jobs_run;
};

typedef void (*smp_range_fn)(void *ctx, uint64_t begin, uint64_t end, uint32_t worker_id);

/* Bring up all application processors listed in MADT via INIT-SIPI-SIPI.
 * APs switch to 64-bit long mode with caches, WC PAT, and SSE enabled,
 * enable their LAPIC, and enter the kernel worker pool.
 * Returns total online CPUs.
 * test_late_ap holds the first AP past its deadline, for the QEMU test. */
uint32_t smp_boot_aps(const struct acpi_madt *madt, int test_late_ap);

uint32_t smp_online_cpus(void);
uint32_t smp_total_cpus(void);
uint32_t smp_worker_count(void);
uint64_t smp_worker_jobs_total(void);
const struct smp_cpu *smp_cpu_info(uint32_t worker_id);
/* Non-zero when BSP and every online AP enabled OSXSAVE + XCR0[2:0] + AVX2/FMA/F16C. */
int smp_avx2_ready(void);

/* Run fn(ctx, begin, end, worker_id) across up to max_workers online CPUs
 * (including the calling BSP as worker 0) covering [0, count). */
void smp_parallel_for_capped(uint64_t count, uint32_t max_workers,
                             smp_range_fn fn, void *ctx);
void smp_parallel_for(uint64_t count, smp_range_fn fn, void *ctx);

/* Verify parallel dispatch across all online workers; returns 0 on pass. */
int smp_self_test(void);

#endif /* HADEED_SMP_H */
