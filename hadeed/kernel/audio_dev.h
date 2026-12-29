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

/* Non-blocking synthesized system cues routed through the active output. */
typedef enum {
    AUDIO_CUE_BOOT = 0,
    AUDIO_CUE_MENU,
    AUDIO_CUE_OPEN,
    AUDIO_CUE_ERROR
} audio_cue_t;
void audio_dev_play_cue(audio_cue_t cue);

/* Real microphone/input capture (no mock data; unavailable without hardware). */
bool audio_dev_has_capture(void);
bool audio_dev_mic_enabled(void);
int audio_dev_set_mic(bool enabled);
bool audio_dev_mic_monitor(void);
void audio_dev_set_mic_monitor(bool enabled);
unsigned audio_dev_mic_level(void);
uint64_t audio_dev_captured_frames(void);
uint32_t audio_dev_rx_overruns(void);
audio_ring_t *audio_dev_rx_ring(void);

#endif /* HADEED_KERNEL_AUDIO_DEV_H */
