#ifndef HADEED_APIC_H
#define HADEED_APIC_H

#include <stdint.h>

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

void lapic_eoi(void);
void ioapic_eoi(uint8_t vector);
void apic_eoi(void);

int ioapic_set_irq(uint8_t irq, uint8_t vector, uint32_t flags);

uint32_t lapic_read(uint32_t reg);
void lapic_write(uint32_t reg, uint32_t value);
uint32_t ioapic_read(uint32_t reg);
void ioapic_write(uint32_t reg, uint32_t value);

#endif /* HADEED_APIC_H */