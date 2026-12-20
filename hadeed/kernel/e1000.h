/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_E1000_H
#define HADEED_KERNEL_E1000_H

#include "net_dev.h"

/* Resets the card, reads its MAC address and starts both rings. 0 = up. */
int e1000_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN]);

extern const net_driver_t e1000_driver;

#endif /* HADEED_KERNEL_E1000_H */
