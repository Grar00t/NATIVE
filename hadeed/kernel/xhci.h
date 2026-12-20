#ifndef HADEED_XHCI_H
#define HADEED_XHCI_H
struct desktop_input;
int xhci_probe_debug(void);
void xhci_poll_input(struct desktop_input *state);
#endif
