#include "xhci_hid.h"

static void debug_putc(char ch)
{
    __asm__ volatile ("outb %0, $0xe9" : : "a" ((unsigned char)ch));
}

static void debug_write(const char *s)
{
    while (*s) debug_putc(*s++);
}

int xhci_hid_init(uint64_t mmio_base)
{
    (void)mmio_base;
    debug_write("XHCI: USB HID controller init is not implemented\n");
    return ERR_UNSUPPORTED;
}

int xhci_poll_input_event(void *event_buf)
{
    (void)event_buf;
    debug_write("XHCI: input event polling is not implemented\n");
    return ERR_UNSUPPORTED;
}