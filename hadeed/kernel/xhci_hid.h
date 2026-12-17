#ifndef HADEED_XHCI_HID_H
#define HADEED_XHCI_HID_H

#include <stdint.h>

#ifndef ERR_UNSUPPORTED
#define ERR_UNSUPPORTED (-3)
#endif

/* xHCI capability registers at the base of the MMIO BAR. */
typedef struct __attribute__((packed)) xhci_cap_regs {
    uint8_t  caplength;
    uint8_t  reserved;
    uint16_t hciversion;
    uint32_t hcsparams1;
    uint32_t hcsparams2;
    uint32_t hcsparams3;
    uint32_t hccparams1;
    uint32_t dboff;
    uint32_t rtsoff;
    uint32_t hccparams2;
} xhci_cap_regs_t;

_Static_assert(sizeof(xhci_cap_regs_t) == 32, "xHCI capability register layout");

int xhci_hid_init(uint64_t mmio_base);
int xhci_poll_input_event(void *event_buf);

#endif /* HADEED_XHCI_HID_H */