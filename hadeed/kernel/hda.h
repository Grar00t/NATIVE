/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_HDA_H
#define HADEED_KERNEL_HDA_H

#include <stdint.h>

#include "audio_ring.h"
#include "pci.h"

/*
 * Intel High Definition Audio controller: resets the link, talks to the
 * first codec through CORB/RIRB, routes one DAC to an output pin and runs
 * output stream 0 over a cyclic DMA buffer at 44.1 kHz, 16-bit stereo.
 */
int hda_init(const struct pci_device *d);

/* Refills the part of the DMA buffer the controller has already played. */
void hda_pump(audio_ring_t *ring, unsigned gain_percent);

/* Bytes the controller has consumed since the stream started. */
uint64_t hda_played_bytes(void);

/* Real microphone/line-in capture on input stream 0 when present. */
bool hda_has_capture(void);
int hda_set_capture(bool enabled);
void hda_capture_pump(audio_ring_t *ring, uint32_t *overruns);
uint64_t hda_captured_bytes(void);

#endif /* HADEED_KERNEL_HDA_H */
