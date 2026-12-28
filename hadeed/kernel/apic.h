#ifndef HADEED_APIC_H
#define HADEED_APIC_H

#include <stdint.h>

struct acpi_madt;

#define APIC_LAPIC_DEFAULT_BASE  0xFEE00000ULL
#define APIC_IOAPIC_DEFAULT_BASE 0xFEC00000ULL

/* Low-dword redirection-entry flags accepted by ioapic_set_irq(). */
#define IOAPIC_FLAG_MASKED             0x00010000U
#define IOAPIC_FLAG_LEVEL_TRIGGERED    0x00008000U
#define IOAPIC_FLAG_ACTIVE_LOW         0x00002000U
#define IOAPIC_FLAG_LOGICAL_DESTINATION 0x00000800U

int lapic_init(uint64_t mmio_base);
int ioapic_init(uint64_t mmio_base);
int apic_init(void);
int apic_enable_x2apic(void);
/* Faults apic_init_madt() can be told to simulate, for the QEMU tests. */
#define APIC_TEST_SKIP_PIT   1U /* PIT channel 2 does not count */
#define APIC_TEST_DEAD_TIMER 2U /* timer never interrupts; LINT0 left masked */
#define APIC_TEST_STUCK_HPET 4U /* the HPET main counter stands still */
/* Returns 0 with the APIC in charge, or -1 with the PIC still connected. */
int apic_init_madt(const struct acpi_madt *madt, uint64_t hpet_mmio, unsigned test_faults);
int apic_is_active(void);
int apic_is_x2apic(void);
uint32_t apic_lapic_id(void);
void lapic_enable_ap(void);

int apic_send_init(uint32_t apic_id);
int apic_send_sipi(uint32_t apic_id, uint8_t vector);
/* Leaves an interrupt pending on this CPU, as firmware may. For tests. */
void apic_send_self(uint8_t vector);
int apic_route_isa_irq(uint8_t isa_irq, uint8_t vector);
int apic_route_gsi(uint32_t gsi, uint8_t vector, uint32_t flags);

void lapic_eoi(void);
void ioapic_eoi(uint8_t vector);
void apic_eoi(void);

int ioapic_set_irq(uint8_t irq, uint8_t vector, uint32_t flags);

uint32_t lapic_read(uint32_t reg);
void lapic_write(uint32_t reg, uint32_t value);
uint32_t ioapic_read(uint32_t reg);
void ioapic_write(uint32_t reg, uint32_t value);

#define HPET_CAP_64BIT 0x2000ULL /* capability bit 13: 64-bit main counter */

/* Ticks from start to now; a 32-bit main counter wraps at 32 bits. */
static inline uint64_t hpet_elapsed(uint64_t capabilities, uint64_t start, uint64_t now)
{
    const uint64_t ticks = now - start;
    return (capabilities & HPET_CAP_64BIT) != 0ULL ? ticks : (ticks & 0xFFFFFFFFULL);
}

struct ioapic_range {
    uint32_t gsi_base;
    uint16_t entries;
};

/* Returns owning IOAPIC index (and pin via out_pin) for gsi, or -1 if none. */
static inline int ioapic_find_gsi(const struct ioapic_range *ranges, uint32_t count,
                                  uint32_t gsi, uint8_t *out_pin)
{
    for (uint32_t i = 0U; i < count; ++i) {
        if (ranges[i].entries == 0U) continue;
        if (gsi >= ranges[i].gsi_base) {
            const uint32_t pin = gsi - ranges[i].gsi_base;
            if (pin < (uint32_t)ranges[i].entries) {
                if (out_pin) *out_pin = (uint8_t)pin;
                return (int)i;
            }
        }
    }
    return -1;
}

#endif /* HADEED_APIC_H */