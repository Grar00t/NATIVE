#include "nvme_ahci.h"

static void debug_putc(char ch)
{
    __asm__ volatile ("outb %0, $0xe9" : : "a" ((unsigned char)ch));
}

static void debug_write(const char *s)
{
    while (*s) debug_putc(*s++);
}

int nvme_controller_init(uint64_t pci_bar0)
{
    const volatile nvme_bar_regs_t *regs =
        (const volatile nvme_bar_regs_t *)(unsigned long)pci_bar0;

    (void)regs;
    debug_write("NVME: controller init is not implemented\n");
    return ERR_UNSUPPORTED;
}

int ahci_controller_init(uint64_t pci_bar5)
{
    (void)pci_bar5;
    debug_write("AHCI: controller init is not implemented\n");
    return ERR_UNSUPPORTED;
}