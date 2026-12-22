/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_RTL8168_H
#define HADEED_KERNEL_RTL8168_H

#include "net_dev.h"

#define PCI_VENDOR_REALTEK 0x10ecU
#define PCI_DEVICE_RTL8168 0x8168U

/* Realtek shares one PCI id between many chips that start differently. Only
 * the RTL8168H (8111H) is taken; others return -3 untouched. */
int rtl8168_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN]);

extern const net_driver_t rtl8168_driver;

#endif
