/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_VIRTIO_SND_H
#define HADEED_KERNEL_VIRTIO_SND_H

#include <stdbool.h>
#include <stdint.h>

#include "audio_ring.h"
#include "pci.h"
#include "virtio_pci.h"

bool virtio_snd_match(const struct pci_device *d);
int virtio_snd_init(const struct pci_device *d);
void virtio_snd_pump(audio_ring_t *ring, unsigned gain_percent);
uint64_t virtio_snd_played_bytes(void);

#endif /* HADEED_KERNEL_VIRTIO_SND_H */
