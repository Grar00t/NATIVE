/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_NET_DEV_H
#define HADEED_KERNEL_NET_DEV_H

/*
 * Network card layer. Probes PCI for an Intel 82540EM (e1000) or a legacy
 * VirtIO network device, brings it up with polled, statically sized
 * descriptor rings, and binds it to one net_iface_t with a fixed IPv4
 * configuration (the QEMU user network: 10.0.2.15/24, gateway 10.0.2.2).
 * The interface only answers traffic addressed to it; it sends nothing on
 * its own unless net_dev_self_test() is called.
 */

#include <stdbool.h>
#include <stdint.h>

#include "dma.h"
#include "net_stack.h"
#include "pci.h"

#define PCI_VENDOR_INTEL 0x8086U
#define PCI_DEVICE_E1000 0x100eU
#define PCI_VENDOR_VIRTIO 0x1af4U
#define PCI_DEVICE_VIRTIO_NET_LEGACY 0x1000U
#define VIRTIO_SUBSYSTEM_NET 1U

#define NET_RING_BUFFER_BYTES 2048U

/* One DMA ring: descriptors plus one fixed-size buffer per descriptor. */
typedef struct {
    volatile void *desc;
    uint8_t *buffers;
    uint64_t desc_phys;
    uint64_t buffers_phys;
    uint16_t count;
    uint16_t next;
    uint16_t in_flight;
} net_ring_buf_t;

typedef struct {
    const char *name;
    int (*poll)(net_iface_t *iface);
    int (*transmit)(void *ctx, const uint8_t *frame, size_t len);
    bool (*link_up)(void);
} net_driver_t;

int net_dev_probe(void);
void net_dev_poll(void);
net_iface_t *net_dev_iface(void);
/* Resolves the gateway with ARP and pings it. 0 when both answer. */
int net_dev_self_test(void);

#endif /* HADEED_KERNEL_NET_DEV_H */
