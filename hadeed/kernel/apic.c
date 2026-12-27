#include "apic.h"
#include "memory.h"
#include "virtual_map.h"

/* Note: desktop/Makefile keeps IRQ routing on legacy PIC + PIT because
 * ACPI MADT parsing (needed for real IOAPIC interrupt-source overrides)
 * is not implemented yet. These routines map LAPIC/IOAPIC into uncacheable
 * virtual pages before any MMIO access so they never fault above 1 GiB. */

typedef unsigned long apic_usize;

#define LAPIC_REG_ID       0x020U
#define LAPIC_REG_EOI      0x0B0U
#define LAPIC_REG_SVR      0x0F0U
#define LAPIC_REG_ICR_LOW  0x300U
#define LAPIC_REG_ICR_HIGH 0x310U

#define LAPIC_SVR_ENABLE   0x00000100U
#define LAPIC_SVR_VECTOR   0x000000FFU
#define LAPIC_ICR_PENDING  0x00001000U

#define IOAPIC_REG_VER     0x01U
#define IOAPIC_REG_ARB     0x02U
#define IOAPIC_REDTBL_BASE 0x10U
#define IOAPIC_REDTBL_END  0x3FU
#define IOAPIC_REG_EOI     0x40U

/* IOAPIC MMIO register selector/window offsets (not IOAPIC register indices). */
#define IOREGSEL           0x00U
#define IOWIN              0x10U

#define IOAPIC_REDIR_WRITABLE 0x0001AF00U

static volatile uint32_t *lapic_mmio;
static volatile uint32_t *ioapic_mmio;
static uint16_t ioapic_entries;
static uint8_t ioapic_version;
static uint8_t lapic_destination_id;

static void debug_putc(char ch)
{
    __asm__ volatile ("outb %0, $0xe9" : : "a" ((unsigned char)ch));
}

static void debug_write(const char *s)
{
    while (*s) debug_putc(*s++);
}

static void debug_write_hex(uint64_t value)
{
    static const char hex[] = "0123456789abcdef";
    char out[17];

    for (unsigned i = 0U; i < 16U; ++i) {
        const unsigned shift = (15U - i) * 4U;
        out[i] = hex[(value >> shift) & 0xFU];
    }
    out[16] = '\0';
    debug_write(out);
}

static inline uint32_t lapic_read32(uint32_t reg)
{
    return *(volatile uint32_t *)((volatile unsigned char *)lapic_mmio + reg);
}

static inline void lapic_write32(uint32_t reg, uint32_t value)
{
    *(volatile uint32_t *)((volatile unsigned char *)lapic_mmio + reg) = value;
    __asm__ volatile ("" : : : "memory");
}

uint32_t lapic_read(uint32_t reg)
{
    if (!lapic_mmio) return 0U;
    return lapic_read32(reg);
}

void lapic_write(uint32_t reg, uint32_t value)
{
    if (!lapic_mmio) return;
    lapic_write32(reg, value);
}

uint32_t ioapic_read(uint32_t reg)
{
    if (!ioapic_mmio) return 0U;
    *(volatile uint32_t *)((volatile unsigned char *)ioapic_mmio + IOREGSEL) = reg;
    return *(volatile uint32_t *)((volatile unsigned char *)ioapic_mmio + IOWIN);
}

void ioapic_write(uint32_t reg, uint32_t value)
{
    if (!ioapic_mmio) return;
    *(volatile uint32_t *)((volatile unsigned char *)ioapic_mmio + IOREGSEL) = reg;
    *(volatile uint32_t *)((volatile unsigned char *)ioapic_mmio + IOWIN) = value;
    __asm__ volatile ("" : : : "memory");
}

static void ioapic_write_redirection(uint8_t irq, uint32_t low, uint32_t high)
{
    const uint32_t reg = IOAPIC_REDTBL_BASE + ((uint32_t)irq * 2U);
    ioapic_write(reg + 1U, high);
    ioapic_write(reg, low);
}

static int lapic_wait_icr_idle(void)
{
    for (uint32_t i = 0U; i < 1000000U; ++i) {
        if ((lapic_read32(LAPIC_REG_ICR_LOW) & LAPIC_ICR_PENDING) == 0U) return 0;
        __asm__ volatile ("pause");
    }
    return -1;
}

int lapic_init(uint64_t mmio_base)
{
    if (mmio_base == 0ULL) return -1;
    if (map_mmio_pages_4k(mmio_base & ~0xFFFULL, APIC_LAPIC_VA, 1U) != 0) return -1;

    lapic_mmio = (volatile uint32_t *)(apic_usize)(APIC_LAPIC_VA + (mmio_base & 0xFFFULL));
    lapic_destination_id = (uint8_t)(lapic_read32(LAPIC_REG_ID) >> 24U);
    lapic_write32(LAPIC_REG_SVR, LAPIC_SVR_ENABLE | LAPIC_SVR_VECTOR);
    if (lapic_wait_icr_idle() != 0) return -1;
    lapic_write32(LAPIC_REG_EOI, 0U);

    debug_write("APIC: LAPIC base=0x");
    debug_write_hex(mmio_base);
    debug_write(" id=0x");
    debug_write_hex(lapic_destination_id);
    debug_putc('\n');
    return 0;
}

int ioapic_init(uint64_t mmio_base)
{
    if (mmio_base == 0ULL) return -1;
    if (map_mmio_pages_4k(mmio_base & ~0xFFFULL, APIC_IOAPIC_VA, 1U) != 0) return -1;

    ioapic_mmio = (volatile uint32_t *)(apic_usize)(APIC_IOAPIC_VA + (mmio_base & 0xFFFULL));
    ioapic_entries = 0U;

    const uint32_t version = ioapic_read(IOAPIC_REG_VER);
    const uint32_t count = ((version >> 16U) & 0xFFU) + 1U;
    if (count == 0U || count > 240U) return -1;
    ioapic_entries = (uint16_t)count;
    ioapic_version = (uint8_t)(version & 0xFFU);

    for (uint32_t i = 0U; i < count; ++i) {
        ioapic_write_redirection((uint8_t)i, IOAPIC_FLAG_MASKED, 0U);
    }

    debug_write("APIC: IOAPIC base=0x");
    debug_write_hex(mmio_base);
    debug_write(" entries=");
    debug_write_hex(ioapic_entries);
    debug_putc('\n');
    return 0;
}

int apic_init(void)
{
    uint32_t lo = 0U;
    uint32_t hi = 0U;
    uint64_t base;

    __asm__ volatile ("rdmsr" : "=a" (lo), "=d" (hi) : "c" (0x1BU));
    base = ((uint64_t)lo & 0xFFFFF000ULL) | ((uint64_t)(hi & 0x000FFFFFU) << 32U);
    if (base == 0ULL) base = APIC_LAPIC_DEFAULT_BASE;
    if ((lo & 0x800U) == 0U) {
        lo |= 0x800U; /* IA32_APIC_BASE.EN: APIC Global Enable */
        __asm__ volatile ("wrmsr" : : "a" (lo), "d" (hi), "c" (0x1BU));
    }

    if (lapic_init(base) != 0) return -1;
    if (ioapic_init(APIC_IOAPIC_DEFAULT_BASE) != 0) return -1;
    return 0;
}

int ioapic_set_irq(uint8_t irq, uint8_t vector, uint32_t flags)
{
    uint32_t low;
    uint32_t high;

    if (!ioapic_mmio || (uint16_t)irq >= ioapic_entries) {
        debug_write("APIC: IOAPIC route rejected\n");
        return -1;
    }

    low = (uint32_t)vector | (flags & IOAPIC_REDIR_WRITABLE);
    high = (uint32_t)lapic_destination_id << 24U;
    ioapic_write_redirection(irq, low, high);

    debug_write("APIC: ioapic_set_irq irq=0x");
    debug_write_hex(irq);
    debug_write(" vector=0x");
    debug_write_hex(vector);
    debug_write(" flags=0x");
    debug_write_hex(flags);
    debug_putc('\n');
    return 0;
}

void lapic_eoi(void)
{
    if (!lapic_mmio) return;
    lapic_write32(LAPIC_REG_EOI, 0U);
}

void ioapic_eoi(uint8_t vector)
{
    if (!ioapic_mmio) return;
    /* The IOAPIC EOI register exists on version 0x20+ and takes a 32-bit vector. */
    if (ioapic_version < 0x20U) return;
    *(volatile uint32_t *)((volatile unsigned char *)ioapic_mmio + IOAPIC_REG_EOI) = (uint32_t)vector;
    __asm__ volatile ("" : : : "memory");
}

void apic_eoi(void)
{
    lapic_eoi();
}