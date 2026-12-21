/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_VIRTIO_PCI_H
#define HADEED_KERNEL_VIRTIO_PCI_H

#include <stdbool.h>
#include <stdint.h>

#include "pci.h"

#define VIRTIO_PCI_VENDOR_ID 0x1af4U

#define VIRTIO_DEV_NET     1U
#define VIRTIO_DEV_BLK     2U
#define VIRTIO_DEV_CONSOLE 3U
#define VIRTIO_DEV_GPU     16U
#define VIRTIO_DEV_INPUT   18U
#define VIRTIO_DEV_SOUND   25U

#define VIRTIO_STATUS_ACKNOWLEDGE 0x01U
#define VIRTIO_STATUS_DRIVER      0x02U
#define VIRTIO_STATUS_DRIVER_OK   0x04U
#define VIRTIO_STATUS_FEATURES_OK 0x08U
#define VIRTIO_STATUS_NEEDS_RESET 0x40U
#define VIRTIO_STATUS_FAILED      0x80U

#define VIRTIO_F_VERSION_1 (1ULL << 32)

#define VIRTIO_VRING_DESC_F_NEXT     1U
#define VIRTIO_VRING_DESC_F_WRITE    2U
#define VIRTIO_VRING_DESC_F_INDIRECT 4U

#define VIRTIO_PCI_CAP_COMMON_CFG 1U
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2U
#define VIRTIO_PCI_CAP_ISR_CFG    3U
#define VIRTIO_PCI_CAP_DEVICE_CFG 4U

#define VIRTIO_PCI_MAX_QUEUE_SIZE 256U

typedef struct {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} virtio_desc_t;

typedef struct {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} virtio_avail_t;

typedef struct {
    uint32_t id;
    uint32_t len;
} virtio_used_elem_t;

typedef struct {
    uint16_t flags;
    uint16_t idx;
    virtio_used_elem_t ring[];
} virtio_used_t;

_Static_assert(sizeof(virtio_desc_t) == 16U, "virtio descriptor size");
_Static_assert(sizeof(virtio_used_elem_t) == 8U, "virtio used elem size");

typedef struct {
    struct pci_device pci;
    uint16_t device_type;
    uint16_t num_queues;
    volatile uint8_t *common;
    volatile uint8_t *notify;
    volatile uint8_t *isr;
    volatile uint8_t *device;
    uint32_t common_len;
    uint32_t notify_len;
    uint32_t isr_len;
    uint32_t device_len;
    uint32_t notify_mult;
    uint64_t features;
} virtio_pci_dev_t;

typedef struct {
    uint64_t ring_phys;
    uint32_t ring_order;
    volatile virtio_desc_t *desc;
    volatile virtio_avail_t *avail;
    volatile virtio_used_t *used;
    volatile uint16_t *notify_addr;
    uint16_t index;
    uint16_t size;
    uint16_t last_used;
    uint16_t free_head;
    uint16_t num_free;
} virtio_queue_t;

/* Returns VirtIO device ID (1=net, 2=blk, 16=gpu, 18=input, 25=sound), or 0. */
uint16_t virtio_pci_device_type(const struct pci_device *d);

/*
 * Probes modern PCI capabilities (0x09), maps MMIO windows, enables bus master
 * with INTx disabled, resets device, and completes feature negotiation through
 * FEATURES_OK. Caller sets up queues, posts RX buffers if needed, and calls
 * virtio_pci_driver_ok(). Returns 0 on success, negative on error.
 */
int virtio_pci_init(virtio_pci_dev_t *dev, const struct pci_device *d,
                    uint64_t wanted_features, uint64_t required_features);

void virtio_pci_driver_ok(virtio_pci_dev_t *dev);
void virtio_pci_fail(virtio_pci_dev_t *dev);
uint8_t virtio_pci_status(const virtio_pci_dev_t *dev);
uint8_t virtio_pci_read_isr(const virtio_pci_dev_t *dev);
uint8_t virtio_pci_config_gen(const virtio_pci_dev_t *dev);

int virtio_pci_dev_r8(const virtio_pci_dev_t *dev, uint32_t off, uint8_t *out);
int virtio_pci_dev_r16(const virtio_pci_dev_t *dev, uint32_t off, uint16_t *out);
int virtio_pci_dev_r32(const virtio_pci_dev_t *dev, uint32_t off, uint32_t *out);
int virtio_pci_dev_r64(const virtio_pci_dev_t *dev, uint32_t off, uint64_t *out);

/* Sets up split virtqueue index. req_size==0 picks min(device_max, 256). */
int virtio_pci_queue_setup(virtio_pci_dev_t *dev, virtio_queue_t *q,
                           uint16_t index, uint16_t req_size);

int virtio_vq_alloc_desc(virtio_queue_t *q, uint16_t *out_idx);
void virtio_vq_free_chain(virtio_queue_t *q, uint16_t head);
void virtio_vq_push(virtio_queue_t *q, uint16_t head);
void virtio_vq_kick(virtio_queue_t *q);
void virtio_vq_submit(virtio_queue_t *q, uint16_t head);

/* Returns 1 if a used element was popped, 0 if empty, -1 if id out of range. */
int virtio_vq_pop_used(virtio_queue_t *q, uint32_t *out_id, uint32_t *out_len);

#endif /* HADEED_KERNEL_VIRTIO_PCI_H */
