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
#define SELF_TEST_SPINS 400000000U

static audio_ring_t g_ring;
static audio_backend_t g_backend = AUDIO_BACKEND_SILENT;
static unsigned g_volume = 100U;
static bool g_muted;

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
    if (g_backend == AUDIO_BACKEND_HDA) {
        hda_pump(&g_ring, effective_gain());
        return;
    }
    if (g_backend == AUDIO_BACKEND_VIRTIO) {
        virtio_snd_pump(&g_ring, effective_gain());
        return;
    }
    static int16_t discard[TONE_CHUNK * AUDIO_CHANNELS];
    uint32_t queued;
    while ((queued = audio_ring_queued(&g_ring)) != 0U)
        (void)audio_ring_read(&g_ring, discard, queued < TONE_CHUNK ? queued : TONE_CHUNK);
}

int audio_dev_self_test(void)
{
    if (g_backend == AUDIO_BACKEND_SILENT) {
        hw_debug_str("AUDIO_SELF_TEST=FAIL no-device\n");
        return -1;
    }
    static int16_t chunk[TONE_CHUNK * AUDIO_CHANNELS];
    uint32_t phase = 0, generated = 0, pending = 0, offset = 0;
    const uint64_t start = backend_played_bytes();
    const uint32_t underruns = g_ring.underrun_frames;
    const uint64_t target =
        (uint64_t)(TONE_FRAMES + AUDIO_RING_FRAMES) * AUDIO_BYTES_PER_FRAME + 16384U;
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
        }
        audio_dev_pump();
        if (generated == TONE_FRAMES && backend_played_bytes() - start >= target)
            break;
    }
    const uint64_t played = backend_played_bytes() - start;
    hw_debug_str("AUDIO_TONE frames=");
    hw_debug_dec(generated);
    hw_debug_str(" hz=");
    hw_debug_dec(TONE_HZ);
    hw_debug_str(" played_bytes=");
    hw_debug_dec(played);
    hw_debug_str(" underrun_frames=");
    hw_debug_dec(g_ring.underrun_frames - underruns);
    hw_debug_str("\n");
    if (generated != TONE_FRAMES || played < target) {
        hw_debug_str("AUDIO_SELF_TEST=FAIL dma-stalled\n");
        return -2;
    }
    hw_debug_str("AUDIO_SELF_TEST=PASS\n");
    return 0;
}
