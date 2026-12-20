/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_VIRTIO_NET_H
#define HADEED_KERNEL_VIRTIO_NET_H

#include "net_dev.h"

/* Legacy (transitional) VirtIO network device over its I/O port BAR. */
int virtio_net_init(const struct pci_device *d, uint8_t mac[NET_MAC_LEN]);

extern const net_driver_t virtio_net_driver;

#endif /* HADEED_KERNEL_VIRTIO_NET_H */
