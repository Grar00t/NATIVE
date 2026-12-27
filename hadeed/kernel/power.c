/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "power.h"
#include "acpi_power.h"
#include "boot_info.h"
#include "delay.h"
#include "hw_io.h"
#include "memory.h"
#include <stddef.h>

/* Identity-map limit: 1 GiB initially, expanded up to 4 GiB on demand if
 * BIOS ACPI tables reside above 1 GiB. */
#define LOW_MAPPED_LIMIT 0x40000000ULL
#define ACPI_MAPPED_LIMIT 0x100000000ULL
#define KERNEL_PDPT_ADDR 0x0000a000UL
#define EBDA_SEGMENT 0x40eU
#define EBDA_SEARCH 1024U
#define BIOS_AREA 0xe0000ULL
#define BIOS_AREA_END 0x100000ULL

#define PM1_ACPI_MODE 0x0001U
#define PM1_SLEEP_TYPE_SHIFT 10U
#define PM1_SLEEP_TYPE (7U << PM1_SLEEP_TYPE_SHIFT)
#define PM1_SLEEP (1U << 13)
#define PM1_STATUS_CLEAR 0xffffU
#define WAIT_ACPI_MODE 3000U
#define WAIT_OFF 3000U
#define WAIT_RESET 100U
#define CHIPSET_RESET 0xcf9U
#define CHIPSET_RESET_HARD 0x02U
#define CHIPSET_RESET_GO 0x06U
#define KEYBOARD_COMMAND 0x64U
#define KEYBOARD_PULSE_RESET 0xfeU

static struct acpi_power acpi;

static uint64_t ensure_acpi_identity_4g(uint64_t rsdp)
{
    if (!rsdp || rsdp >= LOW_MAPPED_LIMIT) return LOW_MAPPED_LIMIT;
    const uint8_t *r = (const uint8_t *)(uintptr_t)rsdp;
    const uint32_t rsdt = (uint32_t)r[16] | ((uint32_t)r[17] << 8) |
                          ((uint32_t)r[18] << 16) | ((uint32_t)r[19] << 24);
    uint64_t xsdt = 0ULL;
    if (r[15] >= 2U) {
        const uint32_t lo = (uint32_t)r[24] | ((uint32_t)r[25] << 8) |
                            ((uint32_t)r[26] << 16) | ((uint32_t)r[27] << 24);
        const uint32_t hi = (uint32_t)r[28] | ((uint32_t)r[29] << 8) |
                            ((uint32_t)r[30] << 16) | ((uint32_t)r[31] << 24);
        xsdt = (uint64_t)lo | ((uint64_t)hi << 32);
    }
    if ((uint64_t)rsdt < LOW_MAPPED_LIMIT && xsdt < LOW_MAPPED_LIMIT) {
        return LOW_MAPPED_LIMIT;
    }
    volatile uint64_t *pdpt = (volatile uint64_t *)(uintptr_t)KERNEL_PDPT_ADDR;
    for (unsigned g = 1U; g < 4U; ++g) {
        if ((pdpt[g] & 1ULL) != 0ULL) continue;
        const u64 pd_phys = page_alloc(0U);
        if (!pd_phys) return (uint64_t)g << 30;
        volatile uint64_t *pd = (volatile uint64_t *)(usize)pd_phys;
        for (unsigned i = 0U; i < 512U; ++i) {
            pd[i] = (((uint64_t)g << 30) | ((uint64_t)i << 21)) | 0x083ULL;
        }
        pdpt[g] = pd_phys | 0x003ULL;
    }
    return ACPI_MAPPED_LIMIT;
}

void power_init(void)
{
    const volatile struct boot_info *info = (const volatile struct boot_info *)BOOT_INFO_ADDR;
    if (info->magic == BOOT_INFO_UEFI) {
        const volatile uint8_t *from = (const volatile uint8_t *)&info->power;
        uint8_t *to = (uint8_t *)&acpi;
        for (size_t i = 0; i < sizeof acpi; ++i) to[i] = from[i];
    } else {
        uint16_t segment;
        __asm__ volatile("movw (%1), %0" : "=r"(segment) : "r"((uintptr_t)EBDA_SEGMENT) : "memory");
        const uint64_t ebda = (uint64_t)segment << 4;
        uint64_t rsdp = ebda >= 0x80000U && ebda < 0xa0000U
                            ? acpi_find_rsdp(ebda, ebda + EBDA_SEARCH) : 0U;
        if (!rsdp) rsdp = acpi_find_rsdp(BIOS_AREA, BIOS_AREA_END);
        const uint64_t scan_limit = ensure_acpi_identity_4g(rsdp);
        (void)acpi_power_read(rsdp, scan_limit, &acpi);
    }
    hw_debug_str("POWER_ACPI off=");
    hw_debug_dec(acpi.can_power_off);
    hw_debug_str(" pm1a=");
    hw_debug_hex(acpi.pm1a_control, 4);
    hw_debug_str(" s5=");
    hw_debug_dec(acpi.s5_type_a);
    hw_debug_str(" reset=");
    hw_debug_hex(acpi.reset_port, 4);
    hw_debug_str("\n");
}

int power_can_off(void) { return acpi.can_power_off; }

/* Status bits are cleared and enables turned off, so that a wake event left
 * over from the firmware does not start the machine again. */
static void quiet_pm1(uint16_t port)
{
    if (!port || acpi.pm1_event_bytes < 4U) return;
    hw_outw((uint16_t)(port + acpi.pm1_event_bytes / 2U), 0U);
    hw_outw(port, PM1_STATUS_CLEAR);
}

static void quiet_gpe(uint16_t port, unsigned bytes)
{
    if (!port) return;
    for (unsigned i = 0; i < bytes / 2U; ++i) {
        hw_outb((uint16_t)(port + bytes / 2U + i), 0U);
        hw_outb((uint16_t)(port + i), 0xffU);
    }
}

static void sleep_control(uint16_t port, unsigned type, unsigned go)
{
    if (!port) return;
    const unsigned kept = hw_inw(port) & ~(PM1_SLEEP_TYPE | PM1_SLEEP);
    hw_outw(port, (uint16_t)(kept | type << PM1_SLEEP_TYPE_SHIFT | go));
}

void power_off(void)
{
    if (!acpi.can_power_off) return;
    hw_debug_str("POWER_OFF\n");
    if (!(hw_inw(acpi.pm1a_control) & PM1_ACPI_MODE) && acpi.smi_command && acpi.acpi_enable) {
        const uint64_t end = delay_deadline(WAIT_ACPI_MODE);
        hw_outb(acpi.smi_command, acpi.acpi_enable);
        while (!(hw_inw(acpi.pm1a_control) & PM1_ACPI_MODE) && !delay_passed(end))
            __asm__ volatile("pause");
    }
    __asm__ volatile("cli" : : : "memory");
    quiet_gpe(acpi.gpe0, acpi.gpe0_bytes);
    quiet_gpe(acpi.gpe1, acpi.gpe1_bytes);
    quiet_pm1(acpi.pm1a_event);
    quiet_pm1(acpi.pm1b_event);
    /* The sleep type first, then the same value with the go bit. */
    sleep_control(acpi.pm1a_control, acpi.s5_type_a, 0U);
    sleep_control(acpi.pm1b_control, acpi.s5_type_b, 0U);
    sleep_control(acpi.pm1a_control, acpi.s5_type_a, PM1_SLEEP);
    sleep_control(acpi.pm1b_control, acpi.s5_type_b, PM1_SLEEP);
    delay_ms(WAIT_OFF);
    __asm__ volatile("sti" : : : "memory");
    hw_debug_str("POWER_OFF_FAILED\n");
}

void power_restart(void)
{
    static const struct __attribute__((packed)) { uint16_t limit; uint64_t base; } no_idt;
    hw_debug_str("POWER_RESTART\n");
    __asm__ volatile("cli" : : : "memory");
    if (acpi.reset_port) {
        hw_outb(acpi.reset_port, acpi.reset_value);
        delay_ms(WAIT_RESET);
    }
    hw_outb(CHIPSET_RESET, CHIPSET_RESET_HARD);
    delay_ms(1U);
    hw_outb(CHIPSET_RESET, CHIPSET_RESET_GO);
    delay_ms(WAIT_RESET);
    hw_outb(KEYBOARD_COMMAND, KEYBOARD_PULSE_RESET);
    delay_ms(WAIT_RESET);
    __asm__ volatile("lidt %0; int3" : : "m"(no_idt));
    for (;;) __asm__ volatile("hlt");
}
