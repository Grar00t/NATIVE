/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "smp.h"
#include "apic.h"
#include "delay.h"
#include "hw_io.h"
#include "memory.h"
#include <stddef.h>

#define SMP_TRAMPOLINE_PHYS 0x7000UL
#define SMP_TRAMPOLINE_VEC  0x07U
#define SMP_MAILBOX_PHYS    0x7F00UL
#define SMP_AP_STACK_ORDER  2U /* 4 pages = 16 KiB per AP worker stack */
#define SMP_AP_STACK_PAGES  (1U << SMP_AP_STACK_ORDER)

struct smp_mailbox {
    uint64_t cr3;
    uint64_t stack;
    uint64_t entry;
    uint32_t efer_lo;
    uint32_t target_apic_id;
    volatile uint32_t ready;
    volatile uint32_t hold;
    uint32_t cr0;
    uint32_t arrived;
    uint32_t pat4;
    uint32_t worker_id;
};
/* smp_trampoline.asm uses these offsets. */
_Static_assert(offsetof(struct smp_mailbox, stack) == 0x08U, "mailbox stack");
_Static_assert(offsetof(struct smp_mailbox, entry) == 0x10U, "mailbox entry");
_Static_assert(offsetof(struct smp_mailbox, efer_lo) == 0x18U, "mailbox efer");
_Static_assert(offsetof(struct smp_mailbox, hold) == 0x24U, "mailbox hold");

struct smp_job {
    smp_range_fn fn;
    void *ctx;
    uint64_t count;
    uint32_t active_workers;
    volatile uint32_t gen;
    volatile uint32_t done;
};

extern const uint8_t smp_trampoline_start[];
extern const uint8_t smp_trampoline_end[];
extern void idt_load_current(void);

static volatile uint32_t g_online_cpus = 1U;
static uint32_t g_total_cpus = 1U;
static uint32_t g_worker_count = 1U;
static volatile uint32_t g_avx2_ready = 0U;
static struct smp_cpu g_cpus[SMP_MAX_WORKERS];
static struct smp_job g_job;

static int enable_avx2_this_cpu(void)
{
    uint32_t eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    __asm__ volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0U));
    if (eax < 7U) return 0;

    __asm__ volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1U));
    /* Need XSAVE(26), AVX(28), FMA(12), F16C(29). */
    const uint32_t need_ecx = (1U << 26) | (1U << 28) | (1U << 12) | (1U << 29);
    if ((ecx & need_ecx) != need_ecx) return 0;

    __asm__ volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7U), "c"(0U));
    /* Need AVX2 (EBX bit 5). */
    if ((ebx & (1U << 5)) == 0U) return 0;

    u64 cr4 = 0UL;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1UL << 18); /* CR4.OSXSAVE */
    __asm__ volatile ("mov %0, %%cr4" : : "r"(cr4) : "memory");

    uint32_t xlo = 0U, xhi = 0U;
    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0U));
    xlo |= 0x7U; /* x87 | SSE | AVX */
    __asm__ volatile ("xsetbv" : : "c"(0U), "a"(xlo), "d"(xhi) : "memory");

    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0U));
    return (xlo & 0x7U) == 0x7U;
}

__attribute__((noreturn)) static void smp_ap_entry(void)
{
    volatile struct smp_mailbox *const mb =
        (volatile struct smp_mailbox *)(uintptr_t)SMP_MAILBOX_PHYS;
    const uint32_t wid = mb->worker_id;
    const uint32_t apic_id = mb->target_apic_id;

    idt_load_current();
    memory_sync_wc_pat_ap();
    lapic_enable_ap();

    /* Default x87/SSE control state (masked exceptions, round-nearest). */
    const uint32_t mxcsr = 0x1F80U;
    __asm__ volatile ("fninit" : : : "memory");
    __asm__ volatile ("ldmxcsr %0" : : "m"(mxcsr) : "memory");
    if (!enable_avx2_this_cpu()) {
        __atomic_store_n(&g_avx2_ready, 0U, __ATOMIC_RELEASE);
    }

    u64 cr0 = 0UL;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    mb->cr0 = (uint32_t)cr0;
    if (memory_wc_pat_ready()) {
        u32 pat_lo = 0U, pat_hi = 0U;
        __asm__ volatile ("rdmsr" : "=a"(pat_lo), "=d"(pat_hi) : "c"(0x277U));
        (void)pat_lo;
        mb->pat4 = pat_hi & 0xFFU;
    } else {
        mb->pat4 = 0U;
    }

    if (wid > 0U && wid < SMP_MAX_WORKERS) {
        g_cpus[wid].apic_id = apic_id;
        g_cpus[wid].worker_id = wid;
        g_cpus[wid].jobs_run = 0ULL;
        __atomic_store_n(&g_cpus[wid].online, 1U, __ATOMIC_RELEASE);
    }

    uint32_t seen_gen = __atomic_load_n(&g_job.gen, __ATOMIC_ACQUIRE);
    __atomic_add_fetch(&mb->arrived, 1U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&mb->ready, 1U, __ATOMIC_RELEASE);

    if (wid == 0U || wid >= SMP_MAX_WORKERS) {
        for (;;) {
            __asm__ volatile ("cli; hlt" : : : "memory");
        }
    }

    for (;;) {
        uint32_t cur_gen = __atomic_load_n(&g_job.gen, __ATOMIC_ACQUIRE);
        while (cur_gen == seen_gen) {
            __asm__ volatile ("pause");
            cur_gen = __atomic_load_n(&g_job.gen, __ATOMIC_ACQUIRE);
        }
        seen_gen = cur_gen;

        const uint32_t active = g_job.active_workers;
        if (wid < active) {
            const uint64_t count = g_job.count;
            const uint64_t begin = (count * (uint64_t)wid) / (uint64_t)active;
            const uint64_t end = (count * (uint64_t)(wid + 1U)) / (uint64_t)active;
            if (begin < end && g_job.fn) {
                g_job.fn(g_job.ctx, begin, end, wid);
            }
            ++g_cpus[wid].jobs_run;
            __atomic_add_fetch(&g_job.done, 1U, __ATOMIC_RELEASE);
        }
    }
}

static int wait_ap_ready(volatile struct smp_mailbox *mb, uint32_t ms)
{
    const uint64_t end = delay_deadline(ms);
    while (!delay_passed(end)) {
        if (__atomic_load_n(&mb->ready, __ATOMIC_ACQUIRE) != 0U) return 1;
        __asm__ volatile ("pause");
    }
    return __atomic_load_n(&mb->ready, __ATOMIC_ACQUIRE) != 0U;
}

/* Whether INIT and SIPI may go to this CPU. An online-capable CPU without the
 * enabled flag is not there yet, and xAPIC destinations have 8 bits, of which
 * 0xFF means every CPU, this one included. */
static int cpu_can_start(const struct acpi_madt_cpu *cpu)
{
    if ((cpu->flags & ACPI_MADT_CPU_ENABLED) == 0U) return 0;
    return apic_is_x2apic() || cpu->apic_id < 0xFFU;
}

/* INIT -> 10 ms -> SIPI -> 200 us or more -> SIPI (Intel SDM Vol. 3A, MP
 * initialization). The second is only sent when the first had no answer. */
static int start_ap(volatile struct smp_mailbox *mb, uint32_t apic_id)
{
    if (apic_send_init(apic_id) != 0) return 0;
    delay_ms(10U);
    if (apic_send_sipi(apic_id, SMP_TRAMPOLINE_VEC) != 0) return 0;
    if (wait_ap_ready(mb, 2U)) return 1;
    if (apic_send_sipi(apic_id, SMP_TRAMPOLINE_VEC) != 0) return 0;
    return wait_ap_ready(mb, 50U);
}

uint32_t smp_boot_aps(const struct acpi_madt *madt, int test_late_ap)
{
    for (uint32_t i = 0U; i < SMP_MAX_WORKERS; ++i) {
        g_cpus[i].apic_id = 0U;
        g_cpus[i].worker_id = i;
        g_cpus[i].online = 0U;
        g_cpus[i].jobs_run = 0ULL;
    }
    g_job.fn = 0;
    g_job.ctx = 0;
    g_job.count = 0ULL;
    g_job.active_workers = 0U;
    __atomic_store_n(&g_job.gen, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_job.done, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&g_avx2_ready, enable_avx2_this_cpu() ? 1U : 0U, __ATOMIC_RELEASE);

    if (!madt || madt->cpu_count == 0U || !apic_is_active()) {
        g_total_cpus = 1U;
        g_worker_count = 1U;
        g_cpus[0].online = 1U;
        g_online_cpus = 1U;
        return 1U;
    }

    const uint32_t bsp_id = apic_lapic_id();
    g_cpus[0].apic_id = bsp_id;
    g_cpus[0].worker_id = 0U;
    g_cpus[0].online = 1U;

    const usize tramp_len = (usize)(smp_trampoline_end - smp_trampoline_start);
    if (tramp_len == 0UL || tramp_len > (SMP_MAILBOX_PHYS - SMP_TRAMPOLINE_PHYS)) {
        hw_debug_str("SMP_TRAMPOLINE_OVERSIZE\n");
        g_worker_count = 1U;
        return 1U;
    }

    volatile uint8_t *dst = (volatile uint8_t *)(uintptr_t)SMP_TRAMPOLINE_PHYS;
    for (usize i = 0UL; i < tramp_len; ++i) dst[i] = smp_trampoline_start[i];

    u64 cr3 = 0UL;
    u32 efer_lo = 0U, efer_hi = 0U;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile ("rdmsr" : "=a"(efer_lo), "=d"(efer_hi) : "c"(0xC0000080U));
    (void)efer_hi;

    volatile struct smp_mailbox *const mb =
        (volatile struct smp_mailbox *)(uintptr_t)SMP_MAILBOX_PHYS;
    mb->cr3 = cr3;
    mb->entry = (uint64_t)(uintptr_t)smp_ap_entry;
    mb->efer_lo = (efer_lo & 0x0900U) | 0x0100U; /* LME | (NXE if set on BSP) */

    mb->arrived = 0U;
    int hold = test_late_ap;
    g_total_cpus = 1U;
    g_worker_count = 1U;
    __atomic_store_n(&g_online_cpus, 1U, __ATOMIC_SEQ_CST);

    int mailbox_free = 1;
    for (uint32_t i = 0U; i < madt->cpu_count; ++i) {
        const uint32_t apic_id = madt->cpus[i].apic_id;
        if (apic_id == bsp_id) continue;
        if (!cpu_can_start(&madt->cpus[i])) {
            hw_debug_str("SMP_AP_SKIP id=");
            hw_debug_dec(apic_id);
            hw_debug_str("\n");
            continue;
        }
        ++g_total_cpus;
        if (!mailbox_free) continue;

        const u64 stack_phys = page_alloc(SMP_AP_STACK_ORDER);
        if (!stack_phys) {
            hw_debug_str("SMP_AP_STACK_FAIL id=");
            hw_debug_dec(apic_id);
            hw_debug_str("\n");
            continue;
        }
        const uint32_t cand_wid = (g_worker_count < SMP_MAX_WORKERS) ? g_worker_count : 0U;
        mb->stack = stack_phys + (uint64_t)SMP_AP_STACK_PAGES * HADEED_PAGE_SIZE;
        mb->target_apic_id = apic_id;
        mb->worker_id = cand_wid;
        __atomic_store_n(&mb->ready, 0U, __ATOMIC_RELEASE);
        /* Test: let the late CPU go when the next stack is in the mailbox. */
        __atomic_store_n(&mb->hold, hold ? 1U : 0U, __ATOMIC_RELEASE);
        hold = 0;

        if (start_ap(mb, apic_id)) {
            /* Counted here, so a CPU that answers too late never is. */
            const uint32_t online = __atomic_add_fetch(&g_online_cpus, 1U, __ATOMIC_SEQ_CST);
            if (cand_wid != 0U) ++g_worker_count;
            hw_debug_str("SMP_AP_ONLINE id=");
            hw_debug_dec(apic_id);
            hw_debug_str(" online=");
            hw_debug_dec(online);
            hw_debug_str(" pat4=");
            hw_debug_hex(mb->pat4, 2);
            hw_debug_str(" cr0=");
            hw_debug_hex(mb->cr0, 8);
            hw_debug_str("\n");
            continue;
        }
        /* It may still be on its way to the mailbox, where it would take the
         * next CPU's stack. INIT stops it for good; without that the mailbox
         * is not safe to use again. Its own stack page is not reused. */
        mailbox_free = apic_send_init(apic_id) == 0;
        delay_ms(10U);
        hw_debug_str("SMP_AP_TIMEOUT id=");
        hw_debug_dec(apic_id);
        hw_debug_str(mailbox_free ? " parked\n" : " not parked, no more started\n");
    }

    const uint32_t online = __atomic_load_n(&g_online_cpus, __ATOMIC_ACQUIRE);
    hw_debug_str("SMP_ONLINE ");
    hw_debug_dec(online);
    hw_debug_str("/");
    hw_debug_dec(g_total_cpus);
    hw_debug_str(" bsp=");
    hw_debug_dec(bsp_id);
    /* CPUs that took a stack from the mailbox: one less than are online. */
    hw_debug_str(" arrived=");
    hw_debug_dec(__atomic_load_n(&mb->arrived, __ATOMIC_ACQUIRE));
    hw_debug_str("\n");
    return online;
}

uint32_t smp_online_cpus(void)
{
    return __atomic_load_n(&g_online_cpus, __ATOMIC_ACQUIRE);
}

uint32_t smp_total_cpus(void)
{
    return g_total_cpus;
}

uint32_t smp_worker_count(void)
{
    return g_worker_count;
}

uint64_t smp_worker_jobs_total(void)
{
    uint64_t total = 0ULL;
    for (uint32_t i = 0U; i < g_worker_count && i < SMP_MAX_WORKERS; ++i) {
        total += g_cpus[i].jobs_run;
    }
    return total;
}

const struct smp_cpu *smp_cpu_info(uint32_t worker_id)
{
    if (worker_id >= g_worker_count || worker_id >= SMP_MAX_WORKERS) return 0;
    return &g_cpus[worker_id];
}

int smp_avx2_ready(void)
{
    return __atomic_load_n(&g_avx2_ready, __ATOMIC_ACQUIRE) != 0U;
}

void smp_parallel_for_capped(uint64_t count, uint32_t max_workers,
                             smp_range_fn fn, void *ctx)
{
    if (!fn || count == 0ULL) return;
    uint32_t workers = g_worker_count;
    if (max_workers > 0U && workers > max_workers) workers = max_workers;
    if (workers <= 1U || count < 2ULL) {
        fn(ctx, 0ULL, count, 0U);
        ++g_cpus[0].jobs_run;
        return;
    }

    const uint32_t active = (count < (uint64_t)workers) ? (uint32_t)count : workers;
    g_job.fn = fn;
    g_job.ctx = ctx;
    g_job.count = count;
    g_job.active_workers = active;
    __atomic_store_n(&g_job.done, 0U, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_job.gen, 1U, __ATOMIC_RELEASE);

    const uint64_t end0 = count / (uint64_t)active;
    if (end0 > 0ULL) {
        fn(ctx, 0ULL, end0, 0U);
    }
    ++g_cpus[0].jobs_run;

    const uint32_t want = active - 1U;
    while (__atomic_load_n(&g_job.done, __ATOMIC_ACQUIRE) < want) {
        __asm__ volatile ("pause");
    }
}

void smp_parallel_for(uint64_t count, smp_range_fn fn, void *ctx)
{
    smp_parallel_for_capped(count, SMP_MAX_WORKERS, fn, ctx);
}

struct smp_test_ctx {
    uint64_t out[256];
    uint32_t seen[SMP_MAX_WORKERS];
};

static void smp_test_worker(void *vctx, uint64_t begin, uint64_t end, uint32_t wid)
{
    struct smp_test_ctx *c = (struct smp_test_ctx *)vctx;
    if (wid < SMP_MAX_WORKERS) c->seen[wid] = 1U;
    for (uint64_t i = begin; i < end; ++i) {
        c->out[i] = (i + 1ULL) * (i + 1ULL);
    }
}

int smp_self_test(void)
{
    static struct smp_test_ctx ctx;
    for (uint32_t i = 0U; i < 256U; ++i) ctx.out[i] = 0ULL;
    for (uint32_t i = 0U; i < SMP_MAX_WORKERS; ++i) ctx.seen[i] = 0U;

    smp_parallel_for(256ULL, smp_test_worker, &ctx);

    int ok = 1;
    uint32_t seen_workers = 0U;
    for (uint32_t i = 0U; i < 256U; ++i) {
        const uint64_t expect = ((uint64_t)i + 1ULL) * ((uint64_t)i + 1ULL);
        if (ctx.out[i] != expect) ok = 0;
    }
    for (uint32_t w = 0U; w < g_worker_count; ++w) {
        if (ctx.seen[w]) ++seen_workers;
    }
    if (seen_workers != g_worker_count) ok = 0;

    hw_debug_str("SMP_WORKERS active=");
    hw_debug_dec(seen_workers);
    hw_debug_str(" jobs=");
    hw_debug_dec(smp_worker_jobs_total());
    hw_debug_str(" ok=");
    hw_debug_dec((uint64_t)ok);
    hw_debug_str("\n");
    return ok ? 0 : -1;
}
