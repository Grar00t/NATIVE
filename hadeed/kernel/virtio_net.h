/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_VIRTIO_NET_H
#define HADEED_KERNEL_VIRTIO_NET_H

#include "net_dev.h"

/* Legacy (transitional) VirtIO network device over its I/O port BAR. */
int virtio_net_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN]);

extern const net_driver_t virtio_net_driver;

/* Modern VirtIO 1.0 PCI (1af4:1041) network device over MMIO capabilities. */
int virtio_net_modern_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN]);

extern const net_driver_t virtio_net_modern_driver;

#endif /* HADEED_KERNEL_VIRTIO_NET_H */
