/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "audio_dev.h"

#include "hda.h"
#include "virtio_snd.h"
#include "hw_io.h"
#include "pci.h"

#define TONE_HZ 441U
#define TONE_FRAMES (AUDIO_SAMPLE_RATE / 2U)
#define TONE_AMPLITUDE 8000
#define TONE_CHUNK 512U
#define CUE_CHUNK 256U
#define CUE_MAX_NOTES 4U
#define SELF_TEST_SPINS 400000000U

typedef struct {
    uint32_t start;
    uint32_t len;
    uint32_t attack;
    uint32_t hz;
    int32_t amp;
} cue_note_t;

static const int16_t sine_q[64] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
     6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
};

static const cue_note_t cue_boot[] = {
    {    0U, 24255U, 1100U, 523U, 5200 }, /* C5 */
    { 5733U, 24255U, 1100U, 659U, 4800 }, /* E5 */
    {11466U, 24255U, 1100U, 784U, 4600 }, /* G5 */
    {17199U, 23373U, 1100U, 988U, 4200 }, /* B5 */
};
static const cue_note_t cue_menu[] = {
    {    0U,  1235U,  160U, 660U, 3000 },
};
static const cue_note_t cue_open[] = {
    {    0U,  1544U,  160U, 523U, 3400 },
    { 1544U,  1764U,  160U, 784U, 3200 },
};
static const cue_note_t cue_error[] = {
    {    0U,  1676U,  180U, 220U, 4200 },
    { 3175U,  1676U,  180U, 196U, 4200 },
};

static audio_ring_t g_ring;
static audio_ring_t g_rx_ring;
static audio_backend_t g_backend = AUDIO_BACKEND_SILENT;
static unsigned g_volume = 100U;
static bool g_muted;
static bool g_mic_enabled;
static bool g_mic_monitor;
static unsigned g_mic_level;
static uint64_t g_captured_frames;
static uint32_t g_rx_overruns;
static const cue_note_t *g_cue_notes;
static uint32_t g_cue_count;
static uint32_t g_cue_total;
static uint32_t g_cue_pos;
static uint32_t g_cue_phase[CUE_MAX_NOTES];

static int32_t sine_q8(uint32_t idx)
{
    const uint32_t q = (idx >> 6) & 3U;
    const uint32_t o = idx & 63U;
    if (q == 0U) return sine_q[o];
    if (q == 1U) return o == 0U ? 32767 : sine_q[64U - o];
    if (q == 2U) return -sine_q[o];
    return o == 0U ? -32767 : -sine_q[64U - o];
}

static uint32_t cue_env_q15(uint32_t age, uint32_t attack, uint32_t len)
{
    if (age >= len || len == 0U) return 0U;
    if (attack > 0U && age < attack) return age * 32767U / attack;
    const uint32_t span = len - attack;
    if (span == 0U) return 0U;
    const uint32_t rem = len - age;
    const uint32_t lin = rem * 32767U / span;
    return (lin * lin) / 32767U;
}

static void cue_pump(void)
{
    static int16_t buf[CUE_CHUNK * AUDIO_CHANNELS];
    if (!g_cue_notes || g_backend == AUDIO_BACKEND_SILENT) {
        g_cue_notes = 0;
        return;
    }
    const uint32_t space = audio_ring_space(&g_ring);
    if (space == 0U || (g_mic_enabled && g_mic_monitor && space < 512U))
        return;
    uint32_t todo = g_cue_total - g_cue_pos;
    if (todo > CUE_CHUNK) todo = CUE_CHUNK;
    if (todo > space) todo = space;
    for (uint32_t i = 0U; i < todo; ++i) {
        const uint32_t t = g_cue_pos + i;
        int32_t mix = 0;
        for (uint32_t n = 0U; n < g_cue_count; ++n) {
            const cue_note_t *note = &g_cue_notes[n];
            if (t < note->start || t >= note->start + note->len) continue;
            const uint32_t age = t - note->start;
            const uint32_t env = cue_env_q15(age, note->attack, note->len);
            const uint32_t inc = (uint32_t)(((uint64_t)note->hz << 32) / AUDIO_SAMPLE_RATE);
            const uint32_t p = g_cue_phase[n];
            g_cue_phase[n] = p + inc;
            /* Fundamental + subtle 2nd harmonic for a warm non-harsh chime. */
            const int32_t wave = sine_q8(p >> 24) + (sine_q8((p >> 23) & 255U) >> 3);
            const int32_t shaped = (int32_t)(((int64_t)wave * (int64_t)env) >> 15);
            mix += (int32_t)(((int64_t)shaped * (int64_t)note->amp) >> 15);
        }
        if (mix > 28000) mix = 28000;
        if (mix < -28000) mix = -28000;
        buf[i * AUDIO_CHANNELS] = (int16_t)mix;
        buf[i * AUDIO_CHANNELS + 1U] = (int16_t)mix;
    }
    (void)audio_ring_write(&g_ring, buf, todo);
    g_cue_pos += todo;
    if (g_cue_pos >= g_cue_total) g_cue_notes = 0;
}

void audio_dev_play_cue(audio_cue_t cue)
{
    const cue_note_t *notes = 0;
    uint32_t count = 0U;
    if (g_backend == AUDIO_BACKEND_SILENT || g_muted || g_volume == 0U)
        return;
    switch (cue) {
    case AUDIO_CUE_BOOT:  notes = cue_boot;  count = (uint32_t)(sizeof cue_boot / sizeof cue_boot[0]); break;
    case AUDIO_CUE_MENU:  notes = cue_menu;  count = (uint32_t)(sizeof cue_menu / sizeof cue_menu[0]); break;
    case AUDIO_CUE_OPEN:  notes = cue_open;  count = (uint32_t)(sizeof cue_open / sizeof cue_open[0]); break;
    case AUDIO_CUE_ERROR: notes = cue_error; count = (uint32_t)(sizeof cue_error / sizeof cue_error[0]); break;
    default: return;
    }
    uint32_t total = 0U;
    for (uint32_t i = 0U; i < count; ++i) {
        g_cue_phase[i] = 0U;
        const uint32_t end = notes[i].start + notes[i].len;
        if (end > total) total = end;
    }
    g_cue_notes = notes;
    g_cue_count = count;
    g_cue_total = total;
    g_cue_pos = 0U;
}

static unsigned effective_gain(void)
{
    return g_muted ? 0U : g_volume;
}

static uint64_t backend_played_bytes(void)
{
    if (g_backend == AUDIO_BACKEND_HDA)
        return hda_played_bytes();
    if (g_backend == AUDIO_BACKEND_VIRTIO)
        return virtio_snd_played_bytes();
    return 0U;
}

audio_backend_t audio_dev_probe(void)
{
    struct pci_device devs[32];
    const int n = pci_scan(pci_cfg_read32, 0, devs, 32);
    const int stored = n < 0 ? 0 : (n < 32 ? n : 32);
    audio_ring_init(&g_ring);
    audio_ring_init(&g_rx_ring);
    g_mic_enabled = false;
    g_mic_monitor = false;
    g_mic_level = 0U;
    g_captured_frames = 0U;
    g_rx_overruns = 0U;
    /* VirtIO first: virtio-sound reports subclass 0x01, the AC97 value. */
    for (int i = 0; i < stored; ++i) {
        const struct pci_device *d = &devs[i];
        if (!virtio_snd_match(d))
            continue;
        const int rc = virtio_snd_init(d);
        if (rc == 0) {
            g_backend = AUDIO_BACKEND_VIRTIO;
            return g_backend;
        }
        hw_debug_str("AUDIO_VIRTIO_INIT_FAIL rc=");
        hw_debug_dec((uint64_t)(-rc));
        hw_debug_str("\n");
    }
    for (int i = 0; i < stored; ++i) {
        const struct pci_device *d = &devs[i];
        if (d->vendor == VIRTIO_PCI_VENDOR_ID ||
            d->class_code != PCI_CLASS_MULTIMEDIA)
            continue;
        if (d->subclass == PCI_SUBCLASS_AC97) {
            hw_debug_str("AUDIO_AC97 id=");
            hw_debug_hex(d->vendor, 4);
            hw_debug_str(":");
            hw_debug_hex(d->device, 4);
            hw_debug_str(" playback=unsupported\n");
            continue;
        }
        if (d->subclass != PCI_SUBCLASS_HDA)
            continue;
        const int rc = hda_init(d);
        if (rc == 0) {
            g_backend = AUDIO_BACKEND_HDA;
            return g_backend;
        }
        hw_debug_str("AUDIO_HDA_INIT_FAIL rc=");
        hw_debug_dec((uint64_t)(-rc));
        hw_debug_str("\n");
    }
    hw_debug_str("AUDIO_SILENT_SINK\n");
    return g_backend;
}

audio_backend_t audio_dev_backend(void)
{
    return g_backend;
}

unsigned audio_dev_volume(void)
{
    return g_volume;
}

unsigned audio_dev_set_volume(unsigned percent)
{
    g_volume = percent > 100U ? 100U : percent;
    return g_volume;
}

bool audio_dev_muted(void)
{
    return g_muted;
}

void audio_dev_set_muted(bool muted)
{
    g_muted = muted;
}

audio_ring_t *audio_dev_ring(void)
{
    return &g_ring;
}

void audio_dev_pump(void)
{
    static int16_t scratch[TONE_CHUNK * AUDIO_CHANNELS];
    if (g_mic_enabled) {
        if (g_backend == AUDIO_BACKEND_HDA)
            hda_capture_pump(&g_rx_ring, &g_rx_overruns);
        else if (g_backend == AUDIO_BACKEND_VIRTIO)
            virtio_snd_capture_pump(&g_rx_ring, &g_rx_overruns);
        int32_t peak = 0;
        uint32_t queued;
        uint32_t saw = 0U;
        while ((queued = audio_ring_queued(&g_rx_ring)) != 0U) {
            const uint32_t take = queued < TONE_CHUNK ? queued : TONE_CHUNK;
            const uint32_t got = audio_ring_read(&g_rx_ring, scratch, take);
            g_captured_frames += got;
            saw += got;
            for (uint32_t i = 0; i < got * AUDIO_CHANNELS; ++i) {
                const int32_t mag = scratch[i] < 0 ? -(int32_t)scratch[i] : (int32_t)scratch[i];
                if (mag > peak)
                    peak = mag;
            }
            if (g_mic_monitor && got > 0U)
                (void)audio_ring_write(&g_ring, scratch, got);
        }
        if (saw > 0U) {
            unsigned lvl = (unsigned)(peak / 328);
            if (lvl > 100U)
                lvl = 100U;
            g_mic_level = lvl;
        } else if (g_mic_level > 0U) {
            --g_mic_level;
        }
    } else {
        g_mic_level = 0U;
    }
    if (g_cue_notes)
        cue_pump();
    if (g_backend == AUDIO_BACKEND_HDA) {
        hda_pump(&g_ring, effective_gain());
        return;
    }
    if (g_backend == AUDIO_BACKEND_VIRTIO) {
        virtio_snd_pump(&g_ring, effective_gain());
        return;
    }
    uint32_t queued;
    while ((queued = audio_ring_queued(&g_ring)) != 0U)
        (void)audio_ring_read(&g_ring, scratch, queued < TONE_CHUNK ? queued : TONE_CHUNK);
}

bool audio_dev_has_capture(void)
{
    if (g_backend == AUDIO_BACKEND_HDA)
        return hda_has_capture();
    if (g_backend == AUDIO_BACKEND_VIRTIO)
        return virtio_snd_has_capture();
    return false;
}

bool audio_dev_mic_enabled(void)
{
    return g_mic_enabled;
}

int audio_dev_set_mic(bool enabled)
{
    if (!enabled) {
        if (g_backend == AUDIO_BACKEND_HDA)
            (void)hda_set_capture(false);
        else if (g_backend == AUDIO_BACKEND_VIRTIO)
            (void)virtio_snd_set_capture(false);
        g_mic_enabled = false;
        g_mic_level = 0U;
        return 0;
    }
    int rc = -1;
    if (g_backend == AUDIO_BACKEND_HDA)
        rc = hda_set_capture(true);
    else if (g_backend == AUDIO_BACKEND_VIRTIO)
        rc = virtio_snd_set_capture(true);
    if (rc != 0)
        return rc;
    audio_ring_init(&g_rx_ring);
    g_mic_enabled = true;
    return 0;
}

bool audio_dev_mic_monitor(void)
{
    return g_mic_monitor;
}

void audio_dev_set_mic_monitor(bool enabled)
{
    g_mic_monitor = enabled;
}

unsigned audio_dev_mic_level(void)
{
    return g_mic_enabled ? g_mic_level : 0U;
}

uint64_t audio_dev_captured_frames(void)
{
    return g_captured_frames;
}

uint32_t audio_dev_rx_overruns(void)
{
    return g_rx_overruns;
}

audio_ring_t *audio_dev_rx_ring(void)
{
    return &g_rx_ring;
}

int audio_dev_self_test(void)
{
    if (g_backend == AUDIO_BACKEND_SILENT) {
        hw_debug_str("AUDIO_SELF_TEST=FAIL no-device\n");
        return -1;
    }
    static int16_t chunk[TONE_CHUNK * AUDIO_CHANNELS];
    static const int16_t silence[TONE_CHUNK * AUDIO_CHANNELS];
    uint32_t phase = 0, generated = 0, pending = 0, offset = 0;
    uint32_t drain_silence_frames = 0;
    const uint64_t target =
        (uint64_t)(TONE_FRAMES + AUDIO_RING_FRAMES) * AUDIO_BYTES_PER_FRAME + 16384U;

    /* Prefill the ring before starting the self-test drain measurement so the
     * first pump observes a primed queue rather than an initially empty ring. */
    while (generated < TONE_FRAMES && audio_ring_space(&g_ring) > 0U) {
        const uint32_t space = audio_ring_space(&g_ring);
        uint32_t want = TONE_FRAMES - generated;
        if (want > TONE_CHUNK) want = TONE_CHUNK;
        if (want > space) want = space;
        audio_square_wave(chunk, want, TONE_HZ, TONE_AMPLITUDE, &phase);
        const uint32_t took = audio_ring_write(&g_ring, chunk, want);
        generated += took;
        if (took == 0U) break;
    }

    const uint64_t start = backend_played_bytes();
    const uint32_t underruns = g_ring.underrun_frames;

    for (uint32_t spin = 0; spin < SELF_TEST_SPINS; ++spin) {
        if (generated < TONE_FRAMES && pending == 0U) {
            pending = TONE_FRAMES - generated < TONE_CHUNK ? TONE_FRAMES - generated : TONE_CHUNK;
            audio_square_wave(chunk, pending, TONE_HZ, TONE_AMPLITUDE, &phase);
            offset = 0U;
        }
        if (pending) {
            const uint32_t took =
                audio_ring_write(&g_ring, chunk + offset * AUDIO_CHANNELS, pending);
            offset += took;
            pending -= took;
            generated += took;
        } else if (generated == TONE_FRAMES) {
            /* Feed explicit zero-padding frames during the DMA flush tail so
             * drain_silence_frames stays distinct from real playback underruns. */
            const uint32_t space = audio_ring_space(&g_ring);
            if (space > 0U) {
                const uint32_t pad = space < TONE_CHUNK ? space : TONE_CHUNK;
                drain_silence_frames += audio_ring_write(&g_ring, silence, pad);
            }
        }
        audio_dev_pump();
        if (generated == TONE_FRAMES && backend_played_bytes() - start >= target)
            break;
    }
    const uint64_t played = backend_played_bytes() - start;
    const uint32_t real_underruns = g_ring.underrun_frames - underruns;
    hw_debug_str("AUDIO_TONE frames=");
    hw_debug_dec(generated);
    hw_debug_str(" hz=");
    hw_debug_dec(TONE_HZ);
    hw_debug_str(" played_bytes=");
    hw_debug_dec(played);
    hw_debug_str(" drain_silence_frames=");
    hw_debug_dec(drain_silence_frames);
    hw_debug_str(" underrun_frames=");
    hw_debug_dec(real_underruns);
    hw_debug_str("\n");
    if (generated != TONE_FRAMES || played < target) {
        hw_debug_str("AUDIO_SELF_TEST=FAIL dma-stalled\n");
        return -2;
    }
    if ((uint64_t)real_underruns * 100ULL >= (uint64_t)TONE_FRAMES) {
        hw_debug_str("AUDIO_SELF_TEST=FAIL underrun-limit\n");
        return -3;
    }
    hw_debug_str("AUDIO_SELF_TEST=PASS\n");
    return 0;
}
