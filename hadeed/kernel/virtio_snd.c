/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* VirtIO sound (spec 5.14): controlq commands, txq PCM periods, polling. */
#include "virtio_snd.h"

#include <stddef.h>

#include "dma.h"
#include "hw_io.h"

#define SND_Q_CTRL 0U
#define SND_Q_EVENT 1U
#define SND_Q_TX 2U
#define SND_Q_RX 3U
#define SND_CFG_STREAMS_OFF 4U

#define SND_R_PCM_INFO 0x0100U
#define SND_R_PCM_SET_PARAMS 0x0101U
#define SND_R_PCM_PREPARE 0x0102U
#define SND_R_PCM_START 0x0104U
#define SND_R_PCM_STOP 0x0105U
#define SND_S_OK 0x8000U

#define SND_D_OUTPUT 0U
#define SND_D_INPUT 1U
#define SND_FMT_S16 5U
#define SND_RATE_44100 6U
#define SND_MAX_STREAMS 8U

#define TX_SLOTS 4U
#define TX_SLOT_STRIDE 4096U
#define PERIOD_FRAMES 512U
#define PERIOD_SAMPLES (PERIOD_FRAMES * AUDIO_CHANNELS)
#define PERIOD_BYTES (PERIOD_FRAMES * AUDIO_BYTES_PER_FRAME)
#define BUFFER_BYTES (PERIOD_BYTES * TX_SLOTS)
#define CTRL_SPINS 20000000U
#define NO_HEAD 0xffffU

typedef struct {
    uint32_t code;
} snd_hdr_t;

typedef struct {
    snd_hdr_t hdr;
    uint32_t stream_id;
} snd_pcm_hdr_t;

typedef struct {
    snd_hdr_t hdr;
    uint32_t start_id;
    uint32_t count;
    uint32_t size;
} snd_query_info_t;

typedef struct {
    uint32_t hda_fn_nid;
    uint32_t features;
    uint64_t formats;
    uint64_t rates;
    uint8_t direction;
    uint8_t channels_min;
    uint8_t channels_max;
    uint8_t padding[5];
} snd_pcm_info_t;

typedef struct {
    snd_pcm_hdr_t hdr;
    uint32_t buffer_bytes;
    uint32_t period_bytes;
    uint32_t features;
    uint8_t channels;
    uint8_t format;
    uint8_t rate;
    uint8_t padding;
} snd_pcm_set_params_t;

typedef struct {
    uint32_t stream_id;
} snd_pcm_xfer_t;

typedef struct {
    uint32_t status;
    uint32_t latency_bytes;
} snd_pcm_status_t;

typedef struct {
    snd_query_info_t qinfo;
    snd_pcm_set_params_t params;
    snd_pcm_hdr_t pcm_hdr;
    snd_hdr_t status;
    snd_pcm_info_t infos[SND_MAX_STREAMS];
} ctrl_page_t;

typedef struct {
    snd_pcm_xfer_t xfer;
    int16_t pcm[PERIOD_SAMPLES];
    snd_pcm_status_t status;
} tx_slot_t;

typedef struct {
    uint64_t phys;
    uint32_t len;
    bool writable;
} snd_buf_t;

_Static_assert(sizeof(snd_query_info_t) == 16U, "query info size");
_Static_assert(sizeof(snd_pcm_info_t) == 32U, "pcm info size");
_Static_assert(sizeof(snd_pcm_set_params_t) == 24U, "set params size");
_Static_assert(sizeof(ctrl_page_t) <= 4096U, "ctrl page size");
_Static_assert(sizeof(tx_slot_t) <= TX_SLOT_STRIDE, "tx slot size");

static virtio_pci_dev_t g_vdev;
static virtio_queue_t g_ctrlq;
static virtio_queue_t g_eventq;
static virtio_queue_t g_txq;
static virtio_queue_t g_rxq;
static uint64_t g_ctrl_phys;
static uint64_t g_tx_phys;
static uint64_t g_rx_phys;
static uint32_t g_stream_id;
static uint32_t g_rx_stream_id;
static uint64_t g_played_bytes;
static uint64_t g_captured_bytes;
static uint16_t g_tx_head[TX_SLOTS];
static uint16_t g_rx_head[TX_SLOTS];
static bool g_tx_in_flight[TX_SLOTS];
static bool g_rx_in_flight[TX_SLOTS];
static bool g_running;
static bool g_has_rx;
static bool g_rx_running;

static ctrl_page_t *ctrl_ptr(void)
{
    return (ctrl_page_t *)(uintptr_t)g_ctrl_phys;
}

static uint64_t tx_slot_phys(uint32_t slot)
{
    return g_tx_phys + (uint64_t)slot * TX_SLOT_STRIDE;
}

static tx_slot_t *tx_slot_ptr(uint32_t slot)
{
    return (tx_slot_t *)(uintptr_t)tx_slot_phys(slot);
}

static uint64_t rx_slot_phys(uint32_t slot)
{
    return g_rx_phys + (uint64_t)slot * TX_SLOT_STRIDE;
}

static tx_slot_t *rx_slot_ptr(uint32_t slot)
{
    return (tx_slot_t *)(uintptr_t)rx_slot_phys(slot);
}

/* Allocates and links count descriptors, pushes head. Caller kicks. */
static int push_chain(virtio_queue_t *q, const snd_buf_t *bufs,
                      uint16_t count, uint16_t *out_head)
{
    uint16_t idx[3];
    if (count == 0U || count > 3U)
        return -1;
    for (uint16_t i = 0U; i < count; ++i) {
        if (virtio_vq_alloc_desc(q, &idx[i]) != 0) {
            for (uint16_t j = 0U; j + 1U < i; ++j) {
                q->desc[idx[j]].flags = VIRTIO_VRING_DESC_F_NEXT;
                q->desc[idx[j]].next = idx[j + 1U];
            }
            if (i != 0U)
                virtio_vq_free_chain(q, idx[0]);
            return -1;
        }
    }
    for (uint16_t i = 0U; i < count; ++i) {
        q->desc[idx[i]].addr = bufs[i].phys;
        q->desc[idx[i]].len = bufs[i].len;
        q->desc[idx[i]].flags = bufs[i].writable
                                    ? (uint16_t)VIRTIO_VRING_DESC_F_WRITE
                                    : (uint16_t)0U;
        if (i + 1U < count) {
            q->desc[idx[i]].flags =
                (uint16_t)(q->desc[idx[i]].flags | VIRTIO_VRING_DESC_F_NEXT);
            q->desc[idx[i]].next = idx[i + 1U];
        }
    }
    hw_barrier();
    virtio_vq_push(q, idx[0]);
    *out_head = idx[0];
    return 0;
}

static int ctrl_xfer(uint64_t req_phys, uint32_t req_len,
                     uint64_t extra_phys, uint32_t extra_len)
{
    ctrl_page_t *c = ctrl_ptr();
    snd_buf_t bufs[3];
    uint16_t nbuf = 0U;
    uint16_t head = 0U;
    c->status.code = 0U;
    bufs[nbuf].phys = req_phys;
    bufs[nbuf].len = req_len;
    bufs[nbuf].writable = false;
    ++nbuf;
    bufs[nbuf].phys = g_ctrl_phys + offsetof(ctrl_page_t, status);
    bufs[nbuf].len = (uint32_t)sizeof(c->status);
    bufs[nbuf].writable = true;
    ++nbuf;
    if (extra_len != 0U) {
        bufs[nbuf].phys = extra_phys;
        bufs[nbuf].len = extra_len;
        bufs[nbuf].writable = true;
        ++nbuf;
    }
    if (push_chain(&g_ctrlq, bufs, nbuf, &head) != 0)
        return -1;
    virtio_vq_kick(&g_ctrlq);
    for (uint32_t spin = 0U; spin < CTRL_SPINS; ++spin) {
        uint32_t used_id = 0U;
        uint32_t used_len = 0U;
        const int rc = virtio_vq_pop_used(&g_ctrlq, &used_id, &used_len);
        if (rc < 0)
            return -2;
        if (rc == 1) {
            virtio_vq_free_chain(&g_ctrlq, (uint16_t)used_id);
            hw_barrier();
            if (used_id != (uint32_t)head)
                return -3;
            return c->status.code == SND_S_OK ? 0 : -4;
        }
        hw_io_delay();
    }
    return -5;
}

static int queue_pcm_slot(virtio_queue_t *q, tx_slot_t *s, uint64_t base,
                          uint32_t stream_id, bool is_rx,
                          uint16_t *heads, bool *in_flight, uint32_t slot)
{
    snd_buf_t bufs[3];
    uint16_t head = 0U;
    s->xfer.stream_id = stream_id;
    s->status.status = 0U;
    s->status.latency_bytes = 0U;
    bufs[0].phys = base + offsetof(tx_slot_t, xfer);
    bufs[0].len = (uint32_t)sizeof(s->xfer);
    bufs[0].writable = false;
    bufs[1].phys = base + offsetof(tx_slot_t, pcm);
    bufs[1].len = (uint32_t)PERIOD_BYTES;
    bufs[1].writable = is_rx;
    bufs[2].phys = base + offsetof(tx_slot_t, status);
    bufs[2].len = (uint32_t)sizeof(s->status);
    bufs[2].writable = true;
    if (push_chain(q, bufs, 3U, &head) != 0)
        return -1;
    heads[slot] = head;
    in_flight[slot] = true;
    return 0;
}

static int queue_tx_slot(uint32_t slot)
{
    return queue_pcm_slot(&g_txq, tx_slot_ptr(slot), tx_slot_phys(slot),
                          g_stream_id, false, g_tx_head, g_tx_in_flight, slot);
}

static int queue_rx_slot(uint32_t slot)
{
    return queue_pcm_slot(&g_rxq, rx_slot_ptr(slot), rx_slot_phys(slot),
                          g_rx_stream_id, true, g_rx_head, g_rx_in_flight, slot);
}

static int pcm_cmd(uint32_t code, uint32_t stream_id)
{
    ctrl_page_t *c = ctrl_ptr();
    c->pcm_hdr.hdr.code = code;
    c->pcm_hdr.stream_id = stream_id;
    return ctrl_xfer(g_ctrl_phys + offsetof(ctrl_page_t, pcm_hdr),
                     (uint32_t)sizeof(c->pcm_hdr), 0U, 0U);
}

static int pcm_set_params(uint32_t stream_id)
{
    ctrl_page_t *c = ctrl_ptr();
    c->params.hdr.hdr.code = SND_R_PCM_SET_PARAMS;
    c->params.hdr.stream_id = stream_id;
    c->params.buffer_bytes = (uint32_t)BUFFER_BYTES;
    c->params.period_bytes = (uint32_t)PERIOD_BYTES;
    c->params.features = 0U;
    c->params.channels = (uint8_t)AUDIO_CHANNELS;
    c->params.format = SND_FMT_S16;
    c->params.rate = SND_RATE_44100;
    c->params.padding = 0U;
    return ctrl_xfer(g_ctrl_phys + offsetof(ctrl_page_t, params),
                     (uint32_t)sizeof(c->params), 0U, 0U);
}

bool virtio_snd_match(const struct pci_device *d)
{
    return d != NULL && virtio_pci_device_type(d) == VIRTIO_DEV_SOUND;
}

int virtio_snd_init(const struct pci_device *d)
{
    g_running = false;
    g_has_rx = false;
    g_rx_running = false;
    g_played_bytes = 0U;
    g_captured_bytes = 0U;
    for (uint32_t s = 0U; s < TX_SLOTS; ++s) {
        g_tx_head[s] = NO_HEAD;
        g_rx_head[s] = NO_HEAD;
        g_tx_in_flight[s] = false;
        g_rx_in_flight[s] = false;
    }
    if (!virtio_snd_match(d))
        return -1;
    if (virtio_pci_init(&g_vdev, d, 0U, 0U) != 0)
        return -2;
    if (virtio_pci_queue_setup(&g_vdev, &g_ctrlq, SND_Q_CTRL, 0U) != 0 ||
        virtio_pci_queue_setup(&g_vdev, &g_eventq, SND_Q_EVENT, 0U) != 0 ||
        virtio_pci_queue_setup(&g_vdev, &g_txq, SND_Q_TX, 0U) != 0) {
        virtio_pci_fail(&g_vdev);
        return -3;
    }
    const bool rx_queue_ok =
        g_vdev.num_queues > SND_Q_RX &&
        virtio_pci_queue_setup(&g_vdev, &g_rxq, SND_Q_RX, 0U) == 0;
    g_ctrl_phys = dma_alloc_pages(0U);
    g_tx_phys = dma_alloc_pages(2U);
    uint32_t streams = 0U;
    if (!g_ctrl_phys || !g_tx_phys ||
        virtio_pci_dev_r32(&g_vdev, SND_CFG_STREAMS_OFF, &streams) != 0 ||
        streams == 0U) {
        virtio_pci_fail(&g_vdev);
        return -4;
    }
    virtio_pci_driver_ok(&g_vdev);

    const uint32_t count = streams > SND_MAX_STREAMS ? SND_MAX_STREAMS : streams;
    ctrl_page_t *c = ctrl_ptr();
    c->qinfo.hdr.code = SND_R_PCM_INFO;
    c->qinfo.start_id = 0U;
    c->qinfo.count = count;
    c->qinfo.size = (uint32_t)sizeof(snd_pcm_info_t);
    if (ctrl_xfer(g_ctrl_phys + offsetof(ctrl_page_t, qinfo),
                  (uint32_t)sizeof(c->qinfo),
                  g_ctrl_phys + offsetof(ctrl_page_t, infos),
                  count * (uint32_t)sizeof(snd_pcm_info_t)) != 0) {
        virtio_pci_fail(&g_vdev);
        return -5;
    }
    bool found = false;
    bool found_rx = false;
    for (uint32_t i = 0U; i < count; ++i) {
        const snd_pcm_info_t *info = &c->infos[i];
        const bool fmt_ok = (info->formats & (1ULL << SND_FMT_S16)) != 0ULL &&
                            (info->rates & (1ULL << SND_RATE_44100)) != 0ULL &&
                            info->channels_min <= AUDIO_CHANNELS &&
                            info->channels_max >= AUDIO_CHANNELS;
        if (!fmt_ok)
            continue;
        if (!found && info->direction == SND_D_OUTPUT) {
            g_stream_id = i;
            found = true;
        } else if (!found_rx && info->direction == SND_D_INPUT) {
            g_rx_stream_id = i;
            found_rx = true;
        }
    }
    if (!found) {
        virtio_pci_fail(&g_vdev);
        return -6;
    }
    if (pcm_set_params(g_stream_id) != 0) {
        virtio_pci_fail(&g_vdev);
        return -7;
    }
    if (pcm_cmd(SND_R_PCM_PREPARE, g_stream_id) != 0) {
        virtio_pci_fail(&g_vdev);
        return -8;
    }
    for (uint32_t s = 0U; s < TX_SLOTS; ++s) {
        tx_slot_t *slot = tx_slot_ptr(s);
        for (uint32_t i = 0U; i < PERIOD_SAMPLES; ++i)
            slot->pcm[i] = 0;
        if (queue_tx_slot(s) != 0) {
            virtio_pci_fail(&g_vdev);
            return -9;
        }
    }
    if (pcm_cmd(SND_R_PCM_START, g_stream_id) != 0) {
        virtio_pci_fail(&g_vdev);
        return -10;
    }
    virtio_vq_kick(&g_txq);
    g_running = true;
    if (rx_queue_ok && found_rx) {
        g_rx_phys = dma_alloc_pages(2U);
        if (g_rx_phys && pcm_set_params(g_rx_stream_id) == 0 &&
            pcm_cmd(SND_R_PCM_PREPARE, g_rx_stream_id) == 0) {
            g_has_rx = true;
        }
    }
    hw_debug_str("AUDIO_VIRTIO stream=");
    hw_debug_dec(g_stream_id);
    hw_debug_str(" streams=");
    hw_debug_dec(streams);
    hw_debug_str(" rx=");
    hw_debug_dec(g_has_rx ? 1U : 0U);
    hw_debug_str(" rate=44100 ch=2 fmt=s16 period_bytes=");
    hw_debug_dec((uint32_t)PERIOD_BYTES);
    hw_debug_str("\n");
    return 0;
}

void virtio_snd_pump(audio_ring_t *ring, unsigned gain_percent)
{
    if (!g_running || !ring)
        return;
    uint32_t id = 0U;
    uint32_t len = 0U;
    int rc;
    while ((rc = virtio_vq_pop_used(&g_txq, &id, &len)) == 1) {
        virtio_vq_free_chain(&g_txq, (uint16_t)id);
        int slot = -1;
        for (uint32_t s = 0U; s < TX_SLOTS; ++s)
            if (g_tx_in_flight[s] && (uint32_t)g_tx_head[s] == id)
                slot = (int)s;
        if (slot < 0) {
            hw_debug_str("AUDIO_VIRTIO_TX_BAD_ID id=");
            hw_debug_dec(id);
            hw_debug_str("\n");
            continue;
        }
        hw_barrier();
        const uint32_t status = tx_slot_ptr((uint32_t)slot)->status.status;
        if (status != SND_S_OK) {
            hw_debug_str("AUDIO_VIRTIO_TX_ERR status=");
            hw_debug_hex(status, 4U);
            hw_debug_str("\n");
        } else {
            g_played_bytes += (uint32_t)PERIOD_BYTES;
        }
        g_tx_in_flight[slot] = false;
        g_tx_head[slot] = NO_HEAD;
    }
    if (rc < 0) {
        hw_debug_str("AUDIO_VIRTIO_TX_RING_ERR\n");
        g_running = false;
        return;
    }
    if (gain_percent > 100U)
        gain_percent = 100U;
    bool kicked = false;
    for (uint32_t s = 0U; s < TX_SLOTS; ++s) {
        if (g_tx_in_flight[s])
            continue;
        tx_slot_t *slot = tx_slot_ptr(s);
        (void)audio_ring_read(ring, slot->pcm, PERIOD_FRAMES);
        if (gain_percent != 100U)
            for (uint32_t i = 0U; i < PERIOD_SAMPLES; ++i)
                slot->pcm[i] = (int16_t)(((int32_t)slot->pcm[i] *
                                          (int32_t)gain_percent) / 100);
        if (queue_tx_slot(s) != 0) {
            hw_debug_str("AUDIO_VIRTIO_TX_FULL\n");
            break;
        }
        kicked = true;
    }
    if (kicked)
        virtio_vq_kick(&g_txq);
}

uint64_t virtio_snd_played_bytes(void)
{
    return g_played_bytes;
}

bool virtio_snd_has_capture(void)
{
    return g_has_rx;
}

int virtio_snd_set_capture(bool enabled)
{
    if (!g_has_rx)
        return -1;
    if (enabled == g_rx_running)
        return 0;
    if (enabled) {
        bool kicked = false;
        for (uint32_t s = 0U; s < TX_SLOTS; ++s) {
            if (g_rx_in_flight[s])
                continue;
            if (queue_rx_slot(s) == 0)
                kicked = true;
        }
        if (pcm_cmd(SND_R_PCM_START, g_rx_stream_id) != 0) {
            hw_debug_str("AUDIO_VIRTIO_RX_START_FAIL\n");
            return -2;
        }
        if (kicked)
            virtio_vq_kick(&g_rxq);
        g_rx_running = true;
        hw_debug_str("AUDIO_VIRTIO_RX start\n");
        return 0;
    }
    (void)pcm_cmd(SND_R_PCM_STOP, g_rx_stream_id);
    /* Drain all in-flight RX buffers returned by the device on STOP so
     * subsequent capture start/stop cycles never leak virtqueue descriptors. */
    for (uint32_t spin = 0U; spin < 200000U; ++spin) {
        uint32_t id = 0U, len = 0U;
        while (virtio_vq_pop_used(&g_rxq, &id, &len) == 1) {
            virtio_vq_free_chain(&g_rxq, (uint16_t)id);
            for (uint32_t s = 0U; s < TX_SLOTS; ++s) {
                if (g_rx_in_flight[s] && (uint32_t)g_rx_head[s] == id) {
                    g_rx_in_flight[s] = false;
                    g_rx_head[s] = NO_HEAD;
                }
            }
        }
        bool any_left = false;
        for (uint32_t s = 0U; s < TX_SLOTS; ++s)
            if (g_rx_in_flight[s]) any_left = true;
        if (!any_left) break;
        hw_io_delay();
    }
    g_rx_running = false;
    hw_debug_str("AUDIO_VIRTIO_RX stop\n");
    return 0;
}

void virtio_snd_capture_pump(audio_ring_t *ring, uint32_t *overruns)
{
    if (!g_has_rx || !g_rx_running || !ring)
        return;
    uint32_t id = 0U;
    uint32_t len = 0U;
    int rc;
    while ((rc = virtio_vq_pop_used(&g_rxq, &id, &len)) == 1) {
        virtio_vq_free_chain(&g_rxq, (uint16_t)id);
        int slot = -1;
        for (uint32_t s = 0U; s < TX_SLOTS; ++s)
            if (g_rx_in_flight[s] && (uint32_t)g_rx_head[s] == id)
                slot = (int)s;
        if (slot < 0)
            continue;
        hw_barrier();
        const tx_slot_t *rx = rx_slot_ptr((uint32_t)slot);
        if (rx->status.status == SND_S_OK) {
            const uint32_t took = audio_ring_write(ring, rx->pcm, PERIOD_FRAMES);
            if (overruns && took < PERIOD_FRAMES)
                *overruns += PERIOD_FRAMES - took;
            g_captured_bytes += (uint32_t)PERIOD_BYTES;
        }
        g_rx_in_flight[slot] = false;
        g_rx_head[slot] = NO_HEAD;
    }
    if (rc < 0) {
        hw_debug_str("AUDIO_VIRTIO_RX_RING_ERR\n");
        g_rx_running = false;
        return;
    }
    bool kicked = false;
    for (uint32_t s = 0U; s < TX_SLOTS; ++s) {
        if (g_rx_in_flight[s])
            continue;
        if (queue_rx_slot(s) == 0)
            kicked = true;
    }
    if (kicked)
        virtio_vq_kick(&g_rxq);
}

uint64_t virtio_snd_captured_bytes(void)
{
    return g_captured_bytes;
}
