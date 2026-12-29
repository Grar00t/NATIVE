/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "apic.h"
#include "acpi_madt.h"
#include "delay.h"
#include "hw_io.h"
#include "memory.h"
#include "virtual_map.h"

/* LAPIC (xAPIC MMIO or x2APIC MSR) + IOAPIC + LAPIC periodic timer
 * initialized from ACPI MADT. Legacy 8259 PIC stays unmasked until APIC
 * mode, IOAPIC routing, and LAPIC timer calibration are all verified. */

typedef unsigned long apic_usize;

#define IA32_APIC_BASE_MSR   0x0000001BU
#define APIC_BASE_EXTD       0x00000400U /* bit 10: x2APIC mode */
#define APIC_BASE_EN         0x00000800U /* bit 11: APIC global enable */
#define X2APIC_MSR_BASE      0x00000800U
#define X2APIC_MSR_ICR       0x00000830U

#define LAPIC_REG_ID         0x020U
#define LAPIC_REG_TPR        0x080U
#define LAPIC_REG_EOI        0x0B0U
#define LAPIC_REG_SVR        0x0F0U
#define LAPIC_REG_ISR        0x100U
#define LAPIC_REG_IRR        0x200U
#define LAPIC_REG_ICR_LOW    0x300U
#define LAPIC_REG_ICR_HIGH   0x310U
#define LAPIC_REG_LVT_TIMER  0x320U
#define LAPIC_REG_LVT_LINT0  0x350U
#define LAPIC_REG_TIMER_ICR  0x380U
#define LAPIC_REG_TIMER_CCR  0x390U
#define LAPIC_REG_TIMER_DCR  0x3E0U

#define LAPIC_SVR_ENABLE     0x00000100U
#define LAPIC_SVR_VECTOR     0x000000FFU
#define LAPIC_ICR_PENDING    0x00001000U
#define LAPIC_ICR_INIT       0x00004500U
#define LAPIC_ICR_SIPI       0x00004600U
#define LAPIC_ICR_SELF       0x00044000U /* fixed, assert, to this CPU */
#define LAPIC_LVT_EXTINT     0x00000700U
#define LAPIC_LVT_MASKED     0x00010000U
#define LAPIC_LVT_PERIODIC   0x00020000U
#define LAPIC_TIMER_DIV16    0x00000003U
#define LAPIC_TIMER_VECTOR   32U
#define LAPIC_PROBE_VECTOR   48U /* when firmware left vector 32 pending */
#define LAPIC_CONFIRM_MS     30U /* three timer periods */
#define IDT_DEFAULT_VECTOR   255U

#define PIT_CH2_DATA         0x42U
#define PIT_CMD              0x43U
#define PIT_PORT_B           0x61U
#define PIT_GATE2            0x01U
#define PIT_SPEAKER          0x02U
#define PIT_OUT2             0x20U
#define PIT_CH2_ONESHOT      0xB0U
#define PIT_10MS_COUNT       11932U
#define PIT_CALIB_ITER_LIMIT 2000000U
#define CALIB_TSC_LIMIT      400000000ULL /* 80 ms at 5 GHz */

#define HPET_REG_GCAP_ID     0x00U
#define HPET_REG_GEN_CONF    0x10U
#define HPET_REG_MAIN_CNT    0xF0U
#define HPET_CONF_ENABLE     1ULL
#define HPET_MAX_PERIOD_FS   0x05F5E100U
#define HPET_10MS_FS         10000000000000ULL
#define HPET_CALIB_LIMIT     50000000U

#define IOAPIC_REG_VER       0x01U
#define IOAPIC_REDTBL_BASE   0x10U
#define IOAPIC_REG_EOI       0x40U
#define IOREGSEL             0x00U
#define IOWIN                0x10U
#define IOAPIC_REDIR_WRITABLE 0x0001AF00U

extern void pic_mask_all(void);
extern void idt_set_eoi(void (*fn)(unsigned char));

struct ioapic_unit {
    volatile uint32_t *mmio;
    uint32_t gsi_base;
    uint16_t entries;
    uint8_t version;
    uint8_t id;
};

static volatile uint32_t *lapic_mmio;
static volatile uint8_t *hpet_mmio_va;
static struct ioapic_unit g_ioapics[ACPI_MADT_MAX_IOAPICS];
static uint32_t g_ioapic_count;
static uint32_t lapic_destination_id;
static int g_x2apic;
static int g_apic_active;
static struct acpi_madt g_madt;

static inline uint64_t rdmsr64(uint32_t msr)
{
    uint32_t lo = 0U, hi = 0U;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32U) | (uint64_t)lo;
}

static inline void wrmsr64(uint32_t msr, uint64_t val)
{
    __asm__ volatile ("wrmsr" : : "a"((uint32_t)val), "d"((uint32_t)(val >> 32U)), "c"(msr) : "memory");
}

static inline uint64_t rdtsc64(void)
{
    uint32_t lo = 0U, hi = 0U;
    __asm__ volatile ("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((uint64_t)hi << 32U) | (uint64_t)lo;
}

static inline uint32_t lapic_read32(uint32_t reg)
{
    if (g_x2apic) {
        return (uint32_t)rdmsr64(X2APIC_MSR_BASE + (reg >> 4U));
    }
    return *(volatile uint32_t *)((volatile unsigned char *)lapic_mmio + reg);
}

static inline void lapic_write32(uint32_t reg, uint32_t value)
{
    if (g_x2apic) {
        wrmsr64(X2APIC_MSR_BASE + (reg >> 4U), (uint64_t)value);
        return;
    }
    *(volatile uint32_t *)((volatile unsigned char *)lapic_mmio + reg) = value;
    __asm__ volatile ("" : : : "memory");
}

static uint32_t lapic_hw_id(void)
{
    const uint32_t raw = lapic_read32(LAPIC_REG_ID);
    return g_x2apic ? raw : (raw >> 24U);
}

static int lapic_ready(void)
{
    return g_x2apic || lapic_mmio != 0;
}

uint32_t lapic_read(uint32_t reg)
{
    if (!lapic_ready()) return 0U;
    return lapic_read32(reg);
}

void lapic_write(uint32_t reg, uint32_t value)
{
    if (!lapic_ready()) return;
    lapic_write32(reg, value);
}

static uint32_t ioapic_unit_read(const struct ioapic_unit *u, uint32_t reg)
{
    if (!u || !u->mmio) return 0U;
    *(volatile uint32_t *)((volatile unsigned char *)u->mmio + IOREGSEL) = reg;
    return *(volatile uint32_t *)((volatile unsigned char *)u->mmio + IOWIN);
}

static void ioapic_unit_write(const struct ioapic_unit *u, uint32_t reg, uint32_t value)
{
    if (!u || !u->mmio) return;
    *(volatile uint32_t *)((volatile unsigned char *)u->mmio + IOREGSEL) = reg;
    *(volatile uint32_t *)((volatile unsigned char *)u->mmio + IOWIN) = value;
    __asm__ volatile ("" : : : "memory");
}

static void ioapic_unit_write_redirection(const struct ioapic_unit *u, uint8_t pin, uint32_t low, uint32_t high)
{
    const uint32_t reg = IOAPIC_REDTBL_BASE + ((uint32_t)pin * 2U);
    ioapic_unit_write(u, reg + 1U, high);
    ioapic_unit_write(u, reg, low);
}

uint32_t ioapic_read(uint32_t reg)
{
    if (g_ioapic_count == 0U) return 0U;
    return ioapic_unit_read(&g_ioapics[0], reg);
}

void ioapic_write(uint32_t reg, uint32_t value)
{
    if (g_ioapic_count == 0U) return;
    ioapic_unit_write(&g_ioapics[0], reg, value);
}

static int lapic_wait_icr_idle(void)
{
    if (g_x2apic) return 0;
    for (uint32_t i = 0U; i < 1000000U; ++i) {
        if ((lapic_read32(LAPIC_REG_ICR_LOW) & LAPIC_ICR_PENDING) == 0U) return 0;
        __asm__ volatile ("pause");
    }
    return -1;
}

int apic_enable_x2apic(void)
{
    uint32_t eax = 1U, ebx = 0U, ecx = 0U, edx = 0U;
    __asm__ volatile ("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((ecx & (1U << 21U)) == 0U) return -1;

    uint64_t base = rdmsr64(IA32_APIC_BASE_MSR);
    if ((base & APIC_BASE_EN) == 0ULL) {
        base |= APIC_BASE_EN;
        wrmsr64(IA32_APIC_BASE_MSR, base);
    }
    if ((base & APIC_BASE_EXTD) == 0ULL) {
        base |= APIC_BASE_EXTD;
        wrmsr64(IA32_APIC_BASE_MSR, base);
    }
    return (rdmsr64(IA32_APIC_BASE_MSR) & APIC_BASE_EXTD) != 0ULL ? 0 : -1;
}

int lapic_init(uint64_t mmio_base)
{
    const uint64_t msr = rdmsr64(IA32_APIC_BASE_MSR);
    if ((msr & APIC_BASE_EXTD) != 0ULL) {
        g_x2apic = 1;
    } else {
        if (mmio_base == 0ULL) return -1;
        if (!lapic_mmio && map_mmio_pages_4k(mmio_base & ~0xFFFULL, APIC_LAPIC_VA, 1U) != 0)
            return -1;
        /* Last, so that no failure leaves a LAPIC enabled that is out of reach. */
        if ((msr & APIC_BASE_EN) == 0ULL) {
            wrmsr64(IA32_APIC_BASE_MSR, msr | APIC_BASE_EN);
        }
        lapic_mmio = (volatile uint32_t *)(apic_usize)(APIC_LAPIC_VA + (mmio_base & 0xFFFULL));
        g_x2apic = 0;
    }

    lapic_destination_id = lapic_hw_id();
    lapic_write32(LAPIC_REG_TPR, 0U);
    lapic_write32(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write32(LAPIC_REG_SVR, LAPIC_SVR_ENABLE | LAPIC_SVR_VECTOR);
    if (lapic_wait_icr_idle() != 0) return -1;
    lapic_write32(LAPIC_REG_EOI, 0U);

    hw_debug_str("APIC: LAPIC mode=");
    hw_debug_str(g_x2apic ? "x2apic" : "xapic");
    hw_debug_str(" base=");
    hw_debug_hex(mmio_base, 8);
    hw_debug_str(" id=");
    hw_debug_dec(lapic_destination_id);
    hw_debug_str("\n");
    return 0;
}

static int ioapic_init_unit(uint32_t idx, uint64_t mmio_base, uint32_t gsi_base, uint8_t id)
{
    if (idx >= ACPI_MADT_MAX_IOAPICS || mmio_base == 0ULL) return -1;
    struct ioapic_unit *u = &g_ioapics[idx];
    const uint64_t va = APIC_IOAPIC_VA + (uint64_t)idx * HADEED_PAGE_SIZE;
    if (!u->mmio && map_mmio_pages_4k(mmio_base & ~0xFFFULL, va, 1U) != 0)
        return -1;

    u->mmio = (volatile uint32_t *)(apic_usize)(va + (mmio_base & 0xFFFULL));
    u->gsi_base = gsi_base;
    u->entries = 0U;
    u->id = id;

    const uint32_t version = ioapic_unit_read(u, IOAPIC_REG_VER);
    const uint32_t count = ((version >> 16U) & 0xFFU) + 1U;
    if (count == 0U || count > 240U) return -1;
    u->entries = (uint16_t)count;
    u->version = (uint8_t)(version & 0xFFU);

    for (uint32_t i = 0U; i < count; ++i) {
        ioapic_unit_write_redirection(u, (uint8_t)i, IOAPIC_FLAG_MASKED, 0U);
    }

    hw_debug_str("APIC: IOAPIC id=");
    hw_debug_dec(id);
    hw_debug_str(" base=");
    hw_debug_hex(mmio_base, 8);
    hw_debug_str(" gsi_base=");
    hw_debug_dec(gsi_base);
    hw_debug_str(" entries=");
    hw_debug_dec(u->entries);
    hw_debug_str("\n");
    return 0;
}

int ioapic_init(uint64_t mmio_base)
{
    if (ioapic_init_unit(0U, mmio_base, 0U, 0U) != 0) return -1;
    g_ioapic_count = 1U;
    return 0;
}

int apic_init(void)
{
    const uint64_t msr = rdmsr64(IA32_APIC_BASE_MSR);
    uint64_t base = msr & 0x000FFFFFFFFFF000ULL;
    if (base == 0ULL) base = APIC_LAPIC_DEFAULT_BASE;
    if (lapic_init(base) != 0) return -1;
    if (ioapic_init(APIC_IOAPIC_DEFAULT_BASE) != 0) return -1;
    return 0;
}

static int ioapic_set_unit_pin(uint32_t idx, uint8_t pin, uint8_t vector, uint32_t flags)
{
    if (idx >= g_ioapic_count || !g_ioapics[idx].mmio || (uint16_t)pin >= g_ioapics[idx].entries) {
        hw_debug_str("APIC: IOAPIC route rejected\n");
        return -1;
    }

    const uint32_t low = (uint32_t)vector | (flags & IOAPIC_REDIR_WRITABLE);
    const uint32_t high = (lapic_destination_id & 0xFFU) << 24U;
    ioapic_unit_write_redirection(&g_ioapics[idx], pin, low, high);

    hw_debug_str("APIC: ioapic_set_irq ioapic=");
    hw_debug_dec(idx);
    hw_debug_str(" irq=");
    hw_debug_dec(pin);
    hw_debug_str(" vector=");
    hw_debug_hex(vector, 2);
    hw_debug_str(" flags=");
    hw_debug_hex(flags, 8);
    hw_debug_str("\n");
    return 0;
}

int ioapic_set_irq(uint8_t irq, uint8_t vector, uint32_t flags)
{
    return ioapic_set_unit_pin(0U, irq, vector, flags);
}

static int lapic_in_service(void)
{
    for (uint32_t i = 0U; i < 8U; ++i)
        if (lapic_read32(LAPIC_REG_ISR + i * 0x10U) != 0U) return 1;
    return 0;
}

static int lapic_pending(uint32_t vector)
{
    return (int)((lapic_read32(LAPIC_REG_IRR + (vector / 32U) * 0x10U) >> (vector % 32U)) & 1U);
}

static void apic_irq_eoi(unsigned char irq)
{
    /* The default handler also takes spurious interrupts, which get no EOI. */
    if (irq == IDT_DEFAULT_VECTOR && !lapic_in_service()) return;
    lapic_eoi();
}

/* Starts the periodic timer and waits, with interrupts off, until it raises
 * one. Returns 1 with the timer running on LAPIC_TIMER_VECTOR. */
static int lapic_start_timer(uint32_t ticks, int dead)
{
    const uint32_t vector = lapic_pending(LAPIC_TIMER_VECTOR) ? LAPIC_PROBE_VECTOR
                                                              : LAPIC_TIMER_VECTOR;
    lapic_write32(LAPIC_REG_TIMER_DCR, LAPIC_TIMER_DIV16);
    lapic_write32(LAPIC_REG_LVT_TIMER,
                  LAPIC_LVT_PERIODIC | vector | (dead ? LAPIC_LVT_MASKED : 0U));
    lapic_write32(LAPIC_REG_TIMER_ICR, ticks);

    const uint64_t end = delay_deadline(LAPIC_CONFIRM_MS);
    int fired = 0;
    while (!(fired = lapic_pending(vector)) && !delay_passed(end)) __asm__ volatile ("pause");
    if (!fired) return 0;
    lapic_write32(LAPIC_REG_LVT_TIMER, LAPIC_LVT_PERIODIC | LAPIC_TIMER_VECTOR);
    return 1;
}

/* Gives interrupts back to the 8259: it reaches the CPU through LINT0, which
 * is masked in a LAPIC that was off until lapic_init. */
static void apic_reconnect_pic(void)
{
    if (!lapic_ready()) return;
    lapic_write32(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write32(LAPIC_REG_TIMER_ICR, 0U);
    lapic_write32(LAPIC_REG_LVT_LINT0, LAPIC_LVT_EXTINT);
}

static int lapic_calibrate_pit(uint32_t *out_ticks)
{
    const uint8_t saved_b = hw_inb(PIT_PORT_B);
    hw_outb(PIT_PORT_B, (uint8_t)((saved_b & ~PIT_SPEAKER) | PIT_GATE2));
    hw_outb(PIT_CMD, PIT_CH2_ONESHOT);
    hw_outb(PIT_CH2_DATA, (uint8_t)(PIT_10MS_COUNT & 0xFFU));
    hw_outb(PIT_CH2_DATA, (uint8_t)(PIT_10MS_COUNT >> 8));

    lapic_write32(LAPIC_REG_TIMER_DCR, LAPIC_TIMER_DIV16);
    lapic_write32(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write32(LAPIC_REG_TIMER_ICR, 0xFFFFFFFFU);

    const uint64_t tsc_start = rdtsc64();
    int counted = 0;
    uint32_t iters = 0U;
    for (; iters < PIT_CALIB_ITER_LIMIT; ++iters) {
        if ((hw_inb(PIT_PORT_B) & PIT_OUT2) != 0U) {
            counted = 1;
            break;
        }
        if ((rdtsc64() - tsc_start) >= CALIB_TSC_LIMIT) break;
        __asm__ volatile ("pause");
    }
    const uint32_t remaining = lapic_read32(LAPIC_REG_TIMER_CCR);
    lapic_write32(LAPIC_REG_TIMER_ICR, 0U);
    hw_outb(PIT_PORT_B, saved_b);

    const uint32_t elapsed = 0xFFFFFFFFU - remaining;
    if (!counted || iters == 0U || elapsed < 1000U) return 0;
    *out_ticks = elapsed;
    return 1;
}

static int lapic_calibrate_cpuid(uint32_t *out_ticks)
{
    uint32_t eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    __asm__ volatile ("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    const uint32_t max_leaf = eax;
    if (max_leaf < 0x15U) return 0;

    eax = 0x15U; ecx = 0U;
    __asm__ volatile ("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    uint64_t crystal_hz = (uint64_t)ecx;
    if (crystal_hz == 0ULL && eax != 0U && ebx != 0U && max_leaf >= 0x16U) {
        uint32_t a16 = 0x16U, b16 = 0U, c16 = 0U, d16 = 0U;
        __asm__ volatile ("cpuid" : "+a"(a16), "=b"(b16), "=c"(c16), "=d"(d16));
        const uint64_t base_mhz = (uint64_t)(a16 & 0xFFFFU);
        if (base_mhz != 0ULL) {
            crystal_hz = (base_mhz * 1000000ULL * (uint64_t)eax) / (uint64_t)ebx;
        }
    }
    if (crystal_hz == 0ULL) return 0;

    /* Divider 16, 100 Hz (10 ms) -> ticks = crystal_hz / 1600. */
    const uint64_t ticks = crystal_hz / 1600ULL;
    if (ticks < 1000ULL || ticks > 0xFFFFFFFFULL) return 0;
    *out_ticks = (uint32_t)ticks;
    return 1;
}

static inline uint64_t hpet_rd64(uint32_t off)
{
    return *(volatile uint64_t *)(hpet_mmio_va + off);
}

static inline void hpet_wr64(uint32_t off, uint64_t v)
{
    *(volatile uint64_t *)(hpet_mmio_va + off) = v;
    __asm__ volatile ("" : : : "memory");
}

static int lapic_calibrate_hpet(uint64_t hpet_mmio, uint32_t *out_ticks, int stuck)
{
    if (!hpet_mmio) return 0;
    if (!hpet_mmio_va) {
        if (map_mmio_pages_4k(hpet_mmio & ~0xFFFULL, APIC_HPET_VA, 1U) != 0)
            return 0;
        hpet_mmio_va = (volatile uint8_t *)(apic_usize)(APIC_HPET_VA + (hpet_mmio & 0xFFFULL));
    }

    const uint64_t gcap = hpet_rd64(HPET_REG_GCAP_ID);
    const uint32_t period_fs = (uint32_t)(gcap >> 32U);
    if (period_fs == 0U || period_fs > HPET_MAX_PERIOD_FS) return 0;

    const uint64_t hpet_10ms = HPET_10MS_FS / (uint64_t)period_fs;
    if (hpet_10ms == 0ULL) return 0;

    const uint64_t saved_conf = hpet_rd64(HPET_REG_GEN_CONF);
    if ((saved_conf & HPET_CONF_ENABLE) == 0ULL) {
        hpet_wr64(HPET_REG_GEN_CONF, saved_conf | HPET_CONF_ENABLE);
    }
    if (stuck) hpet_wr64(HPET_REG_GEN_CONF, saved_conf & ~HPET_CONF_ENABLE);

    const uint64_t start = hpet_rd64(HPET_REG_MAIN_CNT);
    lapic_write32(LAPIC_REG_TIMER_DCR, LAPIC_TIMER_DIV16);
    lapic_write32(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write32(LAPIC_REG_TIMER_ICR, 0xFFFFFFFFU);

    const uint64_t tsc_start = rdtsc64();
    int counted = 0;
    for (uint32_t i = 0U; i < HPET_CALIB_LIMIT; ++i) {
        if (hpet_elapsed(gcap, start, hpet_rd64(HPET_REG_MAIN_CNT)) >= hpet_10ms) {
            counted = 1;
            break;
        }
        if ((rdtsc64() - tsc_start) >= CALIB_TSC_LIMIT) {
            hw_debug_str("LAPIC_CAL hpet timeout\n");
            break;
        }
        __asm__ volatile ("pause");
    }
    const uint32_t remaining = lapic_read32(LAPIC_REG_TIMER_CCR);
    lapic_write32(LAPIC_REG_TIMER_ICR, 0U);
    if ((saved_conf & HPET_CONF_ENABLE) == 0ULL) {
        hpet_wr64(HPET_REG_GEN_CONF, saved_conf);
    }

    const uint32_t elapsed = 0xFFFFFFFFU - remaining;
    if (!counted || elapsed < 1000U) return 0;
    *out_ticks = elapsed;
    return 1;
}

static int ioapic_find_owner(uint32_t gsi, uint32_t *out_idx, uint8_t *out_pin)
{
    struct ioapic_range ranges[ACPI_MADT_MAX_IOAPICS];
    for (uint32_t i = 0U; i < g_ioapic_count; ++i) {
        ranges[i].gsi_base = g_ioapics[i].gsi_base;
        ranges[i].entries = g_ioapics[i].entries;
    }
    const int idx = ioapic_find_gsi(ranges, g_ioapic_count, gsi, out_pin);
    if (idx < 0) return -1;
    if (out_idx) *out_idx = (uint32_t)idx;
    return 0;
}

static int ioapic_pin_for_isa(const struct acpi_madt *madt, uint8_t isa_irq,
                              uint32_t *out_idx, uint8_t *out_pin, uint32_t *out_flags)
{
    uint32_t gsi = isa_irq, flags = 0U;
    if (!madt || g_ioapic_count == 0U) return -1;
    acpi_madt_resolve_isa_irq(madt, isa_irq, &gsi, &flags);
    if (ioapic_find_owner(gsi, out_idx, out_pin) != 0) return -1;
    if (out_flags) *out_flags = flags;
    return 0;
}

static int apic_try_madt(const struct acpi_madt *madt, uint64_t hpet_mmio, unsigned test_faults)
{
    if (!madt || !madt->lapic_addr || madt->ioapic_count == 0U)
        return -1;

    if (lapic_init(madt->lapic_addr) != 0) return -1;
    if (test_faults & APIC_TEST_DEAD_TIMER)
        lapic_write32(LAPIC_REG_LVT_LINT0, LAPIC_LVT_EXTINT | LAPIC_LVT_MASKED);

    g_ioapic_count = 0U;
    for (uint32_t i = 0U; i < madt->ioapic_count && g_ioapic_count < ACPI_MADT_MAX_IOAPICS; ++i) {
        if (!madt->ioapics[i].mmio_addr) continue;
        if (ioapic_init_unit(g_ioapic_count, (uint64_t)madt->ioapics[i].mmio_addr,
                             madt->ioapics[i].gsi_base, madt->ioapics[i].id) == 0) {
            ++g_ioapic_count;
        }
    }
    if (g_ioapic_count == 0U) return -1;

    /* Confirm PS/2 ISA IRQ pins fit an owning IOAPIC before committing to APIC mode. */
    if (ioapic_pin_for_isa(madt, 1U, 0, 0, 0) != 0 ||
        ioapic_pin_for_isa(madt, 12U, 0, 0, 0) != 0)
        return -1;

    uint32_t ticks_10ms = 0U;
    const char *cal_src = 0;
    if (!(test_faults & APIC_TEST_SKIP_PIT) && lapic_calibrate_pit(&ticks_10ms)) {
        cal_src = "pit";
    } else if (lapic_calibrate_cpuid(&ticks_10ms)) {
        cal_src = "cpuid";
    } else if (lapic_calibrate_hpet(hpet_mmio, &ticks_10ms,
                                    (test_faults & APIC_TEST_STUCK_HPET) != 0U)) {
        cal_src = "hpet";
    } else {
        return -1;
    }

    hw_debug_str("LAPIC_CAL src=");
    hw_debug_str(cal_src);
    hw_debug_str(" ticks=");
    hw_debug_dec(ticks_10ms);
    hw_debug_str("\n");

    if (!lapic_start_timer(ticks_10ms, (test_faults & APIC_TEST_DEAD_TIMER) != 0U)) {
        hw_debug_str("LAPIC_TIMER no interrupt\n");
        return -1;
    }
    g_madt = *madt;

    /* Mask the 8259 PIC only now that the LAPIC timer has raised an interrupt. */
    pic_mask_all();
    lapic_write32(LAPIC_REG_LVT_LINT0, LAPIC_LVT_EXTINT | LAPIC_LVT_MASKED);
    const int pic_masked = (hw_inb(0x21U) == 0xFFU && hw_inb(0xA1U) == 0xFFU) ? 1 : 0;

    idt_set_eoi(apic_irq_eoi);
    g_apic_active = 1;

    hw_debug_str("APIC_MODE ioapic+lapic_timer pic_masked=");
    hw_debug_dec((uint64_t)pic_masked);
    hw_debug_str(" x2apic=");
    hw_debug_dec((uint64_t)g_x2apic);
    hw_debug_str(" cpus=");
    hw_debug_dec(madt->cpu_count);
    hw_debug_str(" isos=");
    hw_debug_dec(madt->iso_count);
    hw_debug_str(" timer_ticks=");
    hw_debug_dec(ticks_10ms);
    hw_debug_str("\n");
    return 0;
}

int apic_init_madt(const struct acpi_madt *madt, uint64_t hpet_mmio, unsigned test_faults)
{
    if (apic_try_madt(madt, hpet_mmio, test_faults) == 0) return 0;
    apic_reconnect_pic();
    return -1;
}

int apic_is_active(void)
{
    return g_apic_active;
}

int apic_is_x2apic(void)
{
    return g_x2apic;
}

uint32_t apic_lapic_id(void)
{
    if (!lapic_ready()) return 0U;
    return lapic_hw_id();
}

void lapic_enable_ap(void)
{
    uint64_t msr = rdmsr64(IA32_APIC_BASE_MSR);
    if ((msr & APIC_BASE_EN) == 0ULL) {
        msr |= APIC_BASE_EN;
        wrmsr64(IA32_APIC_BASE_MSR, msr);
    }
    if (g_x2apic && (msr & APIC_BASE_EXTD) == 0ULL) {
        msr |= APIC_BASE_EXTD;
        wrmsr64(IA32_APIC_BASE_MSR, msr);
    }
    if (!lapic_ready()) return;
    lapic_write32(LAPIC_REG_TPR, 0U);
    lapic_write32(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED);
    lapic_write32(LAPIC_REG_SVR, LAPIC_SVR_ENABLE | LAPIC_SVR_VECTOR);
    lapic_write32(LAPIC_REG_EOI, 0U);
}

int apic_send_init(uint32_t apic_id)
{
    if (!lapic_ready()) return -1;
    if (g_x2apic) {
        __asm__ volatile ("mfence; lfence" : : : "memory");
        wrmsr64(X2APIC_MSR_ICR, ((uint64_t)apic_id << 32U) | (uint64_t)LAPIC_ICR_INIT);
        return 0;
    }
    if (lapic_wait_icr_idle() != 0) return -1;
    lapic_write32(LAPIC_REG_ICR_HIGH, (apic_id & 0xFFU) << 24U);
    lapic_write32(LAPIC_REG_ICR_LOW, LAPIC_ICR_INIT);
    return lapic_wait_icr_idle();
}

int apic_send_sipi(uint32_t apic_id, uint8_t vector)
{
    if (!lapic_ready()) return -1;
    if (g_x2apic) {
        __asm__ volatile ("mfence; lfence" : : : "memory");
        wrmsr64(X2APIC_MSR_ICR, ((uint64_t)apic_id << 32U) | (uint64_t)(LAPIC_ICR_SIPI | vector));
        return 0;
    }
    if (lapic_wait_icr_idle() != 0) return -1;
    lapic_write32(LAPIC_REG_ICR_HIGH, (apic_id & 0xFFU) << 24U);
    lapic_write32(LAPIC_REG_ICR_LOW, LAPIC_ICR_SIPI | (uint32_t)vector);
    return lapic_wait_icr_idle();
}

void apic_send_self(uint8_t vector)
{
    if (!lapic_ready()) return;
    if (g_x2apic) wrmsr64(X2APIC_MSR_ICR, (uint64_t)(LAPIC_ICR_SELF | vector));
    else lapic_write32(LAPIC_REG_ICR_LOW, LAPIC_ICR_SELF | (uint32_t)vector);
}

int apic_route_gsi(uint32_t gsi, uint8_t vector, uint32_t flags)
{
    uint32_t idx = 0U;
    uint8_t pin = 0U;
    if (!g_apic_active || ioapic_find_owner(gsi, &idx, &pin) != 0)
        return -1;
    return ioapic_set_unit_pin(idx, pin, vector, flags);
}

int apic_route_isa_irq(uint8_t isa_irq, uint8_t vector)
{
    uint32_t idx = 0U;
    uint8_t pin = 0U;
    uint32_t flags = 0U;
    if (!g_apic_active || ioapic_pin_for_isa(&g_madt, isa_irq, &idx, &pin, &flags) != 0)
        return -1;
    return ioapic_set_unit_pin(idx, pin, vector, flags);
}

void lapic_eoi(void)
{
    if (!lapic_ready()) return;
    lapic_write32(LAPIC_REG_EOI, 0U);
}

void ioapic_eoi(uint8_t vector)
{
    for (uint32_t i = 0U; i < g_ioapic_count; ++i) {
        if (!g_ioapics[i].mmio || g_ioapics[i].version < 0x20U) continue;
        /* The IOAPIC EOI register exists on version 0x20+ and takes a 32-bit vector. */
        *(volatile uint32_t *)((volatile unsigned char *)g_ioapics[i].mmio + IOAPIC_REG_EOI) = (uint32_t)vector;
    }
    __asm__ volatile ("" : : : "memory");
}

void apic_eoi(void)
{
    lapic_eoi();
}
