/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_AUDIO_DEV_H
#define HADEED_KERNEL_AUDIO_DEV_H

#include <stdbool.h>
#include <stdint.h>

#include "audio_ring.h"

#define PCI_CLASS_MULTIMEDIA 0x04U
#define PCI_SUBCLASS_AC97 0x01U
#define PCI_SUBCLASS_HDA 0x03U

typedef enum { AUDIO_BACKEND_SILENT = 0, AUDIO_BACKEND_HDA,
               AUDIO_BACKEND_VIRTIO } audio_backend_t;

/*
 * Finds an HDA controller and starts output through it. Without one (no
 * multimedia device, or an AC97 controller, which has no playback driver)
 * the silent sink takes over: it consumes queued frames and discards them.
 */
audio_backend_t audio_dev_probe(void);
audio_backend_t audio_dev_backend(void);
audio_ring_t *audio_dev_ring(void);

/* Playback volume in percent, 0..100. Mute silences without losing it. */
unsigned audio_dev_volume(void);
unsigned audio_dev_set_volume(unsigned percent);
bool audio_dev_muted(void);
void audio_dev_set_muted(bool muted);

/* Moves queued frames to the active sink. Call often (< 90 ms apart). */
void audio_dev_pump(void);

/* Plays a 441 Hz square wave for half a second. 0 when the device took it. */
int audio_dev_self_test(void);

#endif /* HADEED_KERNEL_AUDIO_DEV_H */
