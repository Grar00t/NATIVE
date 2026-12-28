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
#define SMP_AP_STACK_PAGES  1U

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
};
/* smp_trampoline.asm uses these offsets. */
_Static_assert(offsetof(struct smp_mailbox, stack) == 0x08U, "mailbox stack");
_Static_assert(offsetof(struct smp_mailbox, entry) == 0x10U, "mailbox entry");
_Static_assert(offsetof(struct smp_mailbox, efer_lo) == 0x18U, "mailbox efer");
_Static_assert(offsetof(struct smp_mailbox, hold) == 0x24U, "mailbox hold");

extern const uint8_t smp_trampoline_start[];
extern const uint8_t smp_trampoline_end[];
extern void idt_load_current(void);

static volatile uint32_t g_online_cpus = 1U;
static uint32_t g_total_cpus = 1U;

__attribute__((noreturn)) static void smp_ap_entry(void)
{
    volatile struct smp_mailbox *const mb =
        (volatile struct smp_mailbox *)(uintptr_t)SMP_MAILBOX_PHYS;

    idt_load_current();
    memory_sync_wc_pat_ap();
    lapic_enable_ap();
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
    __atomic_add_fetch(&mb->arrived, 1U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&mb->ready, 1U, __ATOMIC_RELEASE);

    for (;;) {
        __asm__ volatile ("cli; hlt" : : : "memory");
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
    if (!madt || madt->cpu_count == 0U || !apic_is_active()) {
        g_total_cpus = 1U;
        g_online_cpus = 1U;
        return 1U;
    }

    const uint32_t bsp_id = apic_lapic_id();
    const usize tramp_len = (usize)(smp_trampoline_end - smp_trampoline_start);
    if (tramp_len == 0UL || tramp_len > (SMP_MAILBOX_PHYS - SMP_TRAMPOLINE_PHYS)) {
        hw_debug_str("SMP_TRAMPOLINE_OVERSIZE\n");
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

        const u64 stack_phys = page_alloc(0U);
        if (!stack_phys) {
            hw_debug_str("SMP_AP_STACK_FAIL id=");
            hw_debug_dec(apic_id);
            hw_debug_str("\n");
            continue;
        }
        mb->stack = stack_phys + (uint64_t)SMP_AP_STACK_PAGES * HADEED_PAGE_SIZE;
        mb->target_apic_id = apic_id;
        __atomic_store_n(&mb->ready, 0U, __ATOMIC_RELEASE);
        /* Test: let the late CPU go when the next stack is in the mailbox. */
        __atomic_store_n(&mb->hold, hold ? 1U : 0U, __ATOMIC_RELEASE);
        hold = 0;

        if (start_ap(mb, apic_id)) {
            /* Counted here, so a CPU that answers too late never is. */
            const uint32_t online = __atomic_add_fetch(&g_online_cpus, 1U, __ATOMIC_SEQ_CST);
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
