/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "audio_ring.h"

#define RING_MASK (AUDIO_RING_FRAMES - 1U)

void audio_ring_init(audio_ring_t *ring)
{
    if (!ring)
        return;
    for (uint32_t i = 0; i < AUDIO_RING_FRAMES * AUDIO_CHANNELS; ++i)
        ring->samples[i] = 0;
    ring->read_frame = 0U;
    ring->write_frame = 0U;
    ring->underrun_frames = 0U;
}

uint32_t audio_ring_queued(const audio_ring_t *ring)
{
    return ring ? ring->write_frame - ring->read_frame : 0U;
}

uint32_t audio_ring_space(const audio_ring_t *ring)
{
    return ring ? AUDIO_RING_FRAMES - audio_ring_queued(ring) : 0U;
}

uint32_t audio_ring_write(audio_ring_t *ring, const int16_t *interleaved,
                          uint32_t frames)
{
    if (!ring || !interleaved)
        return 0U;
    const uint32_t space = audio_ring_space(ring);
    if (frames > space)
        frames = space;
    for (uint32_t i = 0; i < frames; ++i) {
        const uint32_t slot = ((ring->write_frame + i) & RING_MASK) * AUDIO_CHANNELS;
        ring->samples[slot] = interleaved[i * AUDIO_CHANNELS];
        ring->samples[slot + 1U] = interleaved[i * AUDIO_CHANNELS + 1U];
    }
    ring->write_frame += frames;
    return frames;
}

uint32_t audio_ring_read(audio_ring_t *ring, int16_t *out, uint32_t frames)
{
    if (!ring || !out)
        return 0U;
    uint32_t taken = audio_ring_queued(ring);
    if (taken > frames)
        taken = frames;
    for (uint32_t i = 0; i < taken; ++i) {
        const uint32_t slot = ((ring->read_frame + i) & RING_MASK) * AUDIO_CHANNELS;
        out[i * AUDIO_CHANNELS] = ring->samples[slot];
        out[i * AUDIO_CHANNELS + 1U] = ring->samples[slot + 1U];
    }
    for (uint32_t i = taken * AUDIO_CHANNELS; i < frames * AUDIO_CHANNELS; ++i)
        out[i] = 0;
    ring->read_frame += taken;
    ring->underrun_frames += frames - taken;
    return taken;
}

void audio_square_wave(int16_t *out, uint32_t frames, uint32_t hz,
                       int16_t amplitude, uint32_t *phase)
{
    if (!out || !phase || hz == 0U || hz > AUDIO_SAMPLE_RATE / 2U)
        return;
    /* phase counts in units of hz/AUDIO_SAMPLE_RATE periods. */
    for (uint32_t i = 0; i < frames; ++i) {
        const int16_t v = *phase < AUDIO_SAMPLE_RATE / 2U ? amplitude
                                                          : (int16_t)-amplitude;
        out[i * AUDIO_CHANNELS] = v;
        out[i * AUDIO_CHANNELS + 1U] = v;
        *phase += hz;
        if (*phase >= AUDIO_SAMPLE_RATE)
            *phase -= AUDIO_SAMPLE_RATE;
    }
}
