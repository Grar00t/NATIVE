/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_VIRTIO_BLK_H
#define HADEED_VIRTIO_BLK_H

/* Probes for a modern VirtIO 1.0+ PCI block device and registers it with
 * disk_register() when found. Returns 0 on success, negative otherwise. */
int virtio_blk_probe_debug(void);

#endif /* HADEED_VIRTIO_BLK_H */
