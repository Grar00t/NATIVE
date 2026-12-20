/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_AUDIO_RING_H
#define HADEED_KERNEL_AUDIO_RING_H

/*
 * Static circular PCM buffer, 44.1 kHz, signed 16-bit, interleaved stereo.
 * One producer writes frames, the audio device (or the silent sink) reads
 * them. Positions are free-running frame counters; the capacity is a power
 * of two so they wrap without division.
 */

#include <stdint.h>

#define AUDIO_SAMPLE_RATE 44100U
#define AUDIO_CHANNELS 2U
#define AUDIO_BYTES_PER_FRAME (AUDIO_CHANNELS * 2U)
#define AUDIO_RING_FRAMES 8192U

_Static_assert((AUDIO_RING_FRAMES & (AUDIO_RING_FRAMES - 1U)) == 0U,
               "audio ring capacity must be a power of two");

typedef struct {
    int16_t samples[AUDIO_RING_FRAMES * AUDIO_CHANNELS];
    uint32_t read_frame;
    uint32_t write_frame;
    uint32_t underrun_frames;
} audio_ring_t;

void audio_ring_init(audio_ring_t *ring);
uint32_t audio_ring_queued(const audio_ring_t *ring);
uint32_t audio_ring_space(const audio_ring_t *ring);

/* Copies up to frames frames in; returns how many fit. */
uint32_t audio_ring_write(audio_ring_t *ring, const int16_t *interleaved,
                          uint32_t frames);

/*
 * Fills out with exactly frames frames: queued samples first, then silence.
 * Returns how many came from the ring; the rest count as underrun.
 */
uint32_t audio_ring_read(audio_ring_t *ring, int16_t *out, uint32_t frames);

/* Square wave at hz into out; *phase carries the position between calls. */
void audio_square_wave(int16_t *out, uint32_t frames, uint32_t hz,
                       int16_t amplitude, uint32_t *phase);

#endif /* HADEED_KERNEL_AUDIO_RING_H */
