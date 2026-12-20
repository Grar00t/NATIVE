#ifndef HADEED_XHCI_H
#define HADEED_XHCI_H
struct input_queue;
int xhci_probe_debug(void);
unsigned xhci_hid_count(void);
/* Moves USB boot keyboard and mouse reports into the desktop input queue
 * (desktop/input_decode.h), while it has room for a whole report. */
void xhci_poll_input(struct input_queue *queue);
#endif
