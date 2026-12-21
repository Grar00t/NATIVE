#ifndef HADEED_XHCI_H
#define HADEED_XHCI_H

#include <stdint.h>

struct input_queue;

/* What became of the device on a root port. */
enum xhci_port_state {
    XHCI_PORT_EMPTY, XHCI_PORT_KEYBOARD, XHCI_PORT_MOUSE,
    XHCI_PORT_OTHER,  /* works, but no driver here uses it */
    XHCI_PORT_FAILED  /* step and code say where and why */
};

/* The step an attach stopped at. */
enum xhci_step {
    XHCI_STEP_NONE, XHCI_STEP_RESET, XHCI_STEP_MEMORY, XHCI_STEP_SLOT, XHCI_STEP_ADDRESS,
    XHCI_STEP_DEVICE, XHCI_STEP_CONFIG, XHCI_STEP_ENDPOINT, XHCI_STEP_SELECT
};

struct xhci_port_info {
    uint8_t port;   /* from 1, as printed by other systems */
    uint8_t speed;  /* 1 full, 2 low, 3 high, 4 and up SuperSpeed */
    uint8_t state, step;
    int16_t code;   /* xHCI completion code, or 0 after a timeout */
    uint16_t vendor, product;
};

int xhci_probe_debug(void);
/* 1 once a controller runs. */
int xhci_present(void);
unsigned xhci_hid_count(void);
unsigned xhci_keyboard_count(void);
unsigned xhci_mouse_count(void);
/* The index-th root port that has or had trouble with a device; 0 past the end. */
int xhci_port_report(unsigned index, struct xhci_port_info *out);
/* Changes whenever a port's state does. */
unsigned xhci_generation(void);
/* Moves USB keyboard and mouse reports into the desktop input queue
 * (desktop/input_decode.h), while it has room for a whole report, and
 * attaches or detaches devices that were plugged in or out. */
void xhci_poll_input(struct input_queue *queue);
/* Stops the controller before power off or restart. */
void xhci_stop(void);
#endif
