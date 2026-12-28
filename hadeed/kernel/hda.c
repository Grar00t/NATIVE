/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/* Intel High Definition Audio Specification revision 1.0a, sections 3-7. */
#include <stdbool.h>

#include "hda.h"

#include "hw_io.h"
#include "memory.h"
#include "virtual_map.h"
#include "dma.h"

#define HDA_MMIO_PAGES 4U

#define GCAP 0x00U
#define GCTL 0x08U
#define STATESTS 0x0eU
#define INTCTL 0x20U
#define CORBLBASE 0x40U
#define CORBUBASE 0x44U
#define CORBWP 0x48U
#define CORBRP 0x4aU
#define CORBCTL 0x4cU
#define CORBSIZE 0x4eU
#define RIRBLBASE 0x50U
#define RIRBUBASE 0x54U
#define RIRBWP 0x58U
#define RINTCNT 0x5aU
#define RIRBCTL 0x5cU
#define RIRBSTS 0x5dU
#define RIRBSIZE 0x5eU
#define SD_BASE 0x80U
#define SD_STRIDE 0x20U
#define SD_CTL 0x00U
#define SD_CTL_TAG 0x02U
#define SD_STS 0x03U
#define SD_LPIB 0x04U
#define SD_CBL 0x08U
#define SD_LVI 0x0cU
#define SD_FMT 0x12U
#define SD_BDPL 0x18U
#define SD_BDPU 0x1cU

#define GCTL_CRST 1U
#define DMA_RUN 2U
#define SD_CTL_SRST 1U
#define SD_CTL_RUN 2U
#define CORBRP_RST 0x8000U
#define RIRBWP_RST 0x8000U
#define RIRB_UNSOLICITED 0x10U

#define VERB_GET_PARAM 0xf00U
#define VERB_GET_CONN_LIST 0xf02U
#define VERB_SET_CONN_SELECT 0x701U
#define VERB_SET_POWER_STATE 0x705U
#define VERB_SET_STREAM 0x706U
#define VERB_SET_PIN_CTL 0x707U
#define VERB_SET_EAPD 0x70cU
#define VERB_GET_CONFIG_DEFAULT 0xf1cU
#define VERB4_SET_FORMAT 0x2U
#define VERB4_SET_AMP 0x3U

#define PARAM_NODE_COUNT 0x04U
#define PARAM_FG_TYPE 0x05U
#define PARAM_WIDGET_CAPS 0x09U
#define PARAM_PIN_CAPS 0x0cU
#define PARAM_CONN_LEN 0x0eU
#define PARAM_IN_AMP_CAPS 0x0dU
#define PARAM_OUT_AMP_CAPS 0x12U

#define WIDGET_OUTPUT 0x0U
#define WIDGET_INPUT 0x1U
#define WIDGET_MIXER 0x2U
#define WIDGET_SELECTOR 0x3U
#define WIDGET_PIN 0x4U
#define WCAP_OUT_AMP (1U << 2)
#define WCAP_IN_AMP (1U << 1)
#define PINCAP_OUT (1U << 4)
#define PINCAP_IN (1U << 5)
#define PINCAP_EAPD (1U << 16)

#define STREAM_TAG 1U
#define IN_STREAM_TAG 2U
#define STREAM_FORMAT 0x4011U /* 44.1 kHz base, 16 bits, 2 channels */
#define BDL_ENTRIES 8U
#define BDL_ENTRY_BYTES 4096U
#define DMA_BYTES (BDL_ENTRIES * BDL_ENTRY_BYTES)
#define DMA_PAGES_ORDER 3U /* 8 * 4 KiB = 32 KiB (~186 ms at 44.1 kHz stereo s16) */
#define DMA_GUARD_BYTES 256U
#define SD_STS_BCIS 0x04U
#define SPIN_LIMIT 2000000U

extern volatile unsigned long g_ticks;

typedef struct {
    uint64_t addr;
    uint32_t len;
    uint32_t ioc;
} hda_bdl_entry_t;

_Static_assert(sizeof(hda_bdl_entry_t) == 16U, "HDA buffer descriptor");
_Static_assert(DMA_BYTES % AUDIO_BYTES_PER_FRAME == 0U, "whole frames");

static volatile uint8_t *mmio;
static volatile uint32_t *corb;
static volatile uint64_t *rirb;
static uint16_t corb_entries, rirb_entries, rirb_rp;
static uint8_t codec;
static uint32_t sd;
static uint8_t *dma;
static uint32_t last_lpib;
static uint64_t last_pump_tick;
static uint64_t played_bytes, filled_bytes;
static bool running;
static uint32_t sd_in;
static uint8_t *dma_in;
static uint32_t in_last_lpib;
static uint64_t in_last_tick;
static uint64_t in_captured_bytes;
static bool has_rx;
static bool rx_running;
static bool hda_dma64;

static uint64_t hda_dma_alloc(uint32_t order)
{
    return dma_alloc_pages_below(order, hda_dma64 ? HADEED_DMA_LIMIT_64BIT : HADEED_DMA_LIMIT_32BIT);
}

static uint8_t r8(uint32_t o) { return mmio[o]; }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(mmio + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(mmio + o); }
static void w8(uint32_t o, uint8_t v) { mmio[o] = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(mmio + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(mmio + o) = v; }

static bool wait8(uint32_t o, uint8_t mask, uint8_t want)
{
    for (uint32_t i = 0; i < SPIN_LIMIT; ++i)
        if ((r8(o) & mask) == want)
            return true;
    return false;
}

static bool wait16(uint32_t o, uint16_t mask, uint16_t want)
{
    for (uint32_t i = 0; i < SPIN_LIMIT; ++i)
        if ((r16(o) & mask) == want)
            return true;
    return false;
}

static void delay_us(uint32_t us)
{
    while (us--)
        hw_io_delay();
}

static uint16_t ring_entries(uint8_t size_reg, uint8_t *code)
{
    const uint8_t caps = (uint8_t)(size_reg >> 4);
    if (caps & 4U) {
        *code = 2U;
        return 256U;
    }
    if (caps & 2U) {
        *code = 1U;
        return 16U;
    }
    *code = 0U;
    return 2U;
}

static bool command(uint8_t nid, uint32_t verb_payload, uint32_t *response)
{
    const uint16_t wp = (uint16_t)(((r16(CORBWP) & 0xffU) + 1U) % corb_entries);
    corb[wp] = ((uint32_t)codec << 28) | ((uint32_t)nid << 20) | (verb_payload & 0xfffffU);
    hw_barrier();
    w16(CORBWP, wp);
    for (uint32_t i = 0; i < SPIN_LIMIT; ++i) {
        if ((r16(RIRBWP) & 0xffU) == rirb_rp)
            continue;
        rirb_rp = (uint16_t)((rirb_rp + 1U) % rirb_entries);
        hw_barrier();
        const uint64_t entry = rirb[rirb_rp];
        w8(RIRBSTS, 0x05U);
        if ((uint32_t)(entry >> 32) & RIRB_UNSOLICITED)
            continue;
        if (response)
            *response = (uint32_t)entry;
        return true;
    }
    return false;
}

static uint32_t verb12(uint8_t nid, uint32_t verb, uint8_t payload)
{
    uint32_t r = 0;
    (void)command(nid, (verb << 8) | payload, &r);
    return r;
}

static uint32_t verb4(uint8_t nid, uint32_t verb, uint16_t payload)
{
    uint32_t r = 0;
    (void)command(nid, (verb << 16) | payload, &r);
    return r;
}

static uint32_t param(uint8_t nid, uint8_t id)
{
    return verb12(nid, VERB_GET_PARAM, id);
}

static uint8_t widget_type(uint8_t nid)
{
    return (uint8_t)((param(nid, PARAM_WIDGET_CAPS) >> 20) & 0xfU);
}

/* Short-form connection list of nid into out; returns the entry count. */
static unsigned connections(uint8_t nid, uint8_t *out, unsigned max)
{
    const uint32_t len = param(nid, PARAM_CONN_LEN);
    if (len & 0x80U)
        return 0U;
    unsigned n = len & 0x7fU;
    if (n > max)
        n = max;
    for (unsigned i = 0; i < n; i += 4U) {
        const uint32_t r = verb12(nid, VERB_GET_CONN_LIST, (uint8_t)i);
        for (unsigned j = 0; j < 4U && i + j < n; ++j)
            out[i + j] = (uint8_t)(r >> (j * 8U));
    }
    return n;
}

static bool link_reset(void)
{
    w32(GCTL, r32(GCTL) & ~GCTL_CRST);
    for (uint32_t i = 0; i < SPIN_LIMIT && (r32(GCTL) & GCTL_CRST); ++i) {
    }
    delay_us(200U);
    w32(GCTL, r32(GCTL) | GCTL_CRST);
    for (uint32_t i = 0; i < SPIN_LIMIT && !(r32(GCTL) & GCTL_CRST); ++i) {
    }
    if (!(r32(GCTL) & GCTL_CRST))
        return false;
    delay_us(2000U); /* codecs request a state change within 521 us */
    return true;
}

static bool rings_start(void)
{
    w8(CORBCTL, 0U);
    w8(RIRBCTL, 0U);
    if (!wait8(CORBCTL, DMA_RUN, 0U) || !wait8(RIRBCTL, DMA_RUN, 0U))
        return false;
    const uint64_t corb_phys = hda_dma_alloc(0U), rirb_phys = hda_dma_alloc(0U);
    if (!corb_phys || !rirb_phys)
        return false;
    corb = (volatile uint32_t *)(usize)corb_phys;
    rirb = (volatile uint64_t *)(usize)rirb_phys;
    uint8_t code;
    corb_entries = ring_entries(r8(CORBSIZE), &code);
    w8(CORBSIZE, (uint8_t)((r8(CORBSIZE) & ~3U) | code));
    rirb_entries = ring_entries(r8(RIRBSIZE), &code);
    w8(RIRBSIZE, (uint8_t)((r8(RIRBSIZE) & ~3U) | code));
    w32(CORBLBASE, (uint32_t)corb_phys);
    w32(CORBUBASE, (uint32_t)(corb_phys >> 32));
    w32(RIRBLBASE, (uint32_t)rirb_phys);
    w32(RIRBUBASE, (uint32_t)(rirb_phys >> 32));
    w16(CORBRP, CORBRP_RST);
    (void)wait16(CORBRP, CORBRP_RST, CORBRP_RST);
    w16(CORBRP, 0U);
    (void)wait16(CORBRP, CORBRP_RST, 0U);
    w16(CORBWP, 0U);
    w16(RIRBWP, RIRBWP_RST);
    rirb_rp = 0U;
    w16(RINTCNT, 0xffU);
    w32(INTCTL, 0U);
    w8(RIRBSTS, 0x05U);
    w8(CORBCTL, DMA_RUN);
    w8(RIRBCTL, DMA_RUN);
    return wait8(CORBCTL, DMA_RUN, DMA_RUN) && wait8(RIRBCTL, DMA_RUN, DMA_RUN);
}

typedef struct {
    uint8_t afg, pin, mixer, dac;
    uint8_t pin_index, mixer_index;
    bool headphone;
} hda_path_t;

/* Finds a DAC reachable from pin directly or through one mixer/selector. */
static bool path_from_pin(uint8_t pin, hda_path_t *p)
{
    uint8_t list[16], inner[16];
    const unsigned n = connections(pin, list, 16U);
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t t = widget_type(list[i]);
        if (t == WIDGET_OUTPUT) {
            p->pin = pin;
            p->dac = list[i];
            p->mixer = 0U;
            p->pin_index = (uint8_t)i;
            return true;
        }
        if (t != WIDGET_MIXER && t != WIDGET_SELECTOR)
            continue;
        const unsigned m = connections(list[i], inner, 16U);
        for (unsigned j = 0; j < m; ++j) {
            if (widget_type(inner[j]) == WIDGET_OUTPUT) {
                p->pin = pin;
                p->mixer = list[i];
                p->dac = inner[j];
                p->pin_index = (uint8_t)i;
                p->mixer_index = (uint8_t)j;
                return true;
            }
        }
    }
    return false;
}

static bool find_path(hda_path_t *p)
{
    const uint32_t root = param(0U, PARAM_NODE_COUNT);
    const uint8_t fg_start = (uint8_t)(root >> 16), fg_count = (uint8_t)root;
    p->afg = 0U;
    for (uint8_t fg = fg_start; fg < (uint8_t)(fg_start + fg_count); ++fg) {
        if ((param(fg, PARAM_FG_TYPE) & 0xffU) == 1U) {
            p->afg = fg;
            break;
        }
    }
    if (!p->afg)
        return false;
    const uint32_t nodes = param(p->afg, PARAM_NODE_COUNT);
    const uint8_t start = (uint8_t)(nodes >> 16), count = (uint8_t)nodes;
    int best = -1;
    hda_path_t candidate = *p;
    for (uint8_t nid = start; nid < (uint8_t)(start + count); ++nid) {
        if (widget_type(nid) != WIDGET_PIN || !(param(nid, PARAM_PIN_CAPS) & PINCAP_OUT))
            continue;
        const uint32_t config = verb12(nid, VERB_GET_CONFIG_DEFAULT, 0U);
        const unsigned port = config >> 30, device = (config >> 20) & 0xfU;
        if (!path_from_pin(nid, &candidate))
            continue;
        /* Prefer a connected line out, speaker or headphone jack. */
        int score = port == 1U ? 0 : 1;
        if (device <= 2U)
            score += 2;
        if (score > best) {
            best = score;
            candidate.headphone = device == 2U;
            *p = candidate;
        }
    }
    return best >= 0;
}

static void amp_unmute(uint8_t nid, bool input, uint8_t index, uint8_t afg)
{
    const uint32_t caps = param(nid, PARAM_WIDGET_CAPS);
    if (!(caps & (input ? WCAP_IN_AMP : WCAP_OUT_AMP)))
        return;
    const uint8_t cap_param = input ? PARAM_IN_AMP_CAPS : PARAM_OUT_AMP_CAPS;
    uint32_t amp = param(nid, cap_param);
    if (amp == 0U)
        amp = param(afg, cap_param);
    const uint16_t gain = (uint16_t)(amp & 0x7fU); /* offset step = 0 dB */
    const uint16_t which = input ? (uint16_t)(0x7000U | ((uint16_t)index << 8)) : 0xb000U;
    (void)verb4(nid, VERB4_SET_AMP, (uint16_t)(which | gain));
}

static void path_configure(const hda_path_t *p)
{
    (void)verb12(p->afg, VERB_SET_POWER_STATE, 0U);
    (void)verb12(p->dac, VERB_SET_POWER_STATE, 0U);
    (void)verb12(p->pin, VERB_SET_POWER_STATE, 0U);
    (void)verb4(p->dac, VERB4_SET_FORMAT, STREAM_FORMAT);
    (void)verb12(p->dac, VERB_SET_STREAM, (uint8_t)(STREAM_TAG << 4));
    amp_unmute(p->dac, false, 0U, p->afg);
    if (p->mixer) {
        (void)verb12(p->mixer, VERB_SET_POWER_STATE, 0U);
        if (widget_type(p->mixer) == WIDGET_SELECTOR)
            (void)verb12(p->mixer, VERB_SET_CONN_SELECT, p->mixer_index);
        amp_unmute(p->mixer, true, p->mixer_index, p->afg);
        amp_unmute(p->mixer, false, 0U, p->afg);
    }
    (void)verb12(p->pin, VERB_SET_CONN_SELECT, p->pin_index);
    amp_unmute(p->pin, false, 0U, p->afg);
    (void)verb12(p->pin, VERB_SET_PIN_CTL, (uint8_t)(p->headphone ? 0xc0U : 0x40U));
    if (param(p->pin, PARAM_PIN_CAPS) & PINCAP_EAPD)
        (void)verb12(p->pin, VERB_SET_EAPD, 0x02U);
}

static void fill(audio_ring_t *ring, unsigned gain_percent, uint64_t until)
{
    if (gain_percent > 100U)
        gain_percent = 100U;
    while (filled_bytes < until) {
        const uint32_t at = (uint32_t)(filled_bytes % DMA_BYTES);
        uint32_t bytes = (uint32_t)(until - filled_bytes);
        if (bytes > DMA_BYTES - at)
            bytes = DMA_BYTES - at;
        bytes -= bytes % AUDIO_BYTES_PER_FRAME;
        if (bytes == 0U)
            break;
        (void)audio_ring_read(ring, (int16_t *)(void *)(dma + at),
                              bytes / AUDIO_BYTES_PER_FRAME);
        if (gain_percent != 100U) {
            int16_t *pcm = (int16_t *)(void *)(dma + at);
            for (uint32_t s = 0; s < bytes / 2U; ++s)
                pcm[s] = (int16_t)((int32_t)pcm[s] * (int32_t)gain_percent / 100);
        }
        filled_bytes += bytes;
    }
    hw_barrier();
}

static bool stream_start(audio_ring_t *ring, unsigned gain_percent)
{
    const uint16_t gcap = r16(GCAP);
    const uint32_t iss = (gcap >> 8) & 0xfU, oss = (gcap >> 12) & 0xfU;
    if (oss == 0U)
        return false;
    sd = SD_BASE + SD_STRIDE * iss;
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) & ~SD_CTL_RUN));
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) | SD_CTL_SRST));
    (void)wait8(sd + SD_CTL, SD_CTL_SRST, SD_CTL_SRST);
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) & ~SD_CTL_SRST));
    if (!wait8(sd + SD_CTL, SD_CTL_SRST, 0U))
        return false;
    const uint64_t bdl_phys = hda_dma_alloc(0U), dma_phys = hda_dma_alloc(DMA_PAGES_ORDER);
    if (!bdl_phys || !dma_phys)
        return false;
    volatile hda_bdl_entry_t *bdl = (volatile hda_bdl_entry_t *)(usize)bdl_phys;
    for (uint32_t i = 0; i < BDL_ENTRIES; ++i) {
        bdl[i].addr = dma_phys + (uint64_t)i * BDL_ENTRY_BYTES;
        bdl[i].len = BDL_ENTRY_BYTES;
        bdl[i].ioc = (i + 1U == BDL_ENTRIES) ? 1U : 0U;
    }
    dma = (uint8_t *)(usize)dma_phys;
    played_bytes = 0U;
    filled_bytes = 0U;
    last_lpib = 0U;
    last_pump_tick = g_ticks;
    fill(ring, gain_percent, DMA_BYTES);
    w8(sd + SD_STS, 0x1cU);
    w32(sd + SD_CBL, DMA_BYTES);
    w16(sd + SD_LVI, BDL_ENTRIES - 1U);
    w16(sd + SD_FMT, STREAM_FORMAT);
    w32(sd + SD_BDPL, (uint32_t)bdl_phys);
    w32(sd + SD_BDPU, (uint32_t)(bdl_phys >> 32));
    w8(sd + SD_CTL_TAG, (uint8_t)((r8(sd + SD_CTL_TAG) & 0x0fU) | (STREAM_TAG << 4)));
    w8(sd + SD_CTL, (uint8_t)(r8(sd + SD_CTL) | SD_CTL_RUN));
    return wait8(sd + SD_CTL, SD_CTL_RUN, SD_CTL_RUN);
}

static bool in_stream_init(uint8_t afg);

int hda_init(const struct pci_device *d)
{
    uint64_t bar = 0;
    static audio_ring_t prefill;
    if (!d || pci_bar_mmio(d, 0U, &bar) ||
        pci_enable_device(pci_cfg_read32, pci_cfg_write32, 0, d))
        return -1;
    if (map_mmio_pages_4k(bar & ~0xfffUL, HDA_VA, HDA_MMIO_PAGES))
        return -2;
    mmio = (volatile uint8_t *)(usize)(HDA_VA + (bar & 0xfffU));
    hda_dma64 = (r16(GCAP) & 1U) != 0U;
    hw_debug_str(hda_dma64 ? "HDA DMA64=1\n" : "HDA DMA64=0\n");
    if (!link_reset())
        return -3;
    const uint16_t present = r16(STATESTS) & 0x7fffU;
    if (!present)
        return -4;
    w16(STATESTS, present);
    if (!rings_start())
        return -5;
    hda_path_t path = {0};
    bool found_codec = false;
    /* Scan all codecs reported in STATESTS (multi-codec systems may put HDMI
     * on codec 0 and analog output on codec 1/2). */
    for (uint8_t c = 0U; c < 15U; ++c) {
        if (!(present & (1U << c))) continue;
        codec = c;
        if (find_path(&path)) {
            found_codec = true;
            break;
        }
    }
    if (!found_codec)
        return -6;
    path_configure(&path);
    audio_ring_init(&prefill);
    if (!stream_start(&prefill, 100U))
        return -7;
    running = true;
    has_rx = in_stream_init(path.afg);
    rx_running = false;
    const uint32_t vid = param(0U, 0x00U);
    hw_debug_str("AUDIO_HDA codec=");
    hw_debug_dec(codec);
    hw_debug_str(" vid=");
    hw_debug_hex(vid, 8);
    hw_debug_str(" afg=");
    hw_debug_hex(path.afg, 2);
    hw_debug_str(" dac=");
    hw_debug_hex(path.dac, 2);
    hw_debug_str(" pin=");
    hw_debug_hex(path.pin, 2);
    if (path.mixer) {
        hw_debug_str(" via=");
        hw_debug_hex(path.mixer, 2);
    }
    hw_debug_str(" stream=");
    hw_debug_dec((sd - SD_BASE) / SD_STRIDE);
    hw_debug_str(" rx=");
    hw_debug_dec(has_rx ? 1U : 0U);
    hw_debug_str(" fmt=");
    hw_debug_hex(STREAM_FORMAT, 4);
    hw_debug_str("\n");
    return 0;
}

typedef struct {
    uint8_t afg, adc, mixer, pin;
    uint8_t adc_index, mixer_index;
} hda_in_path_t;

static bool in_path_from_adc(uint8_t adc, hda_in_path_t *p)
{
    uint8_t list[16], inner[16];
    const unsigned n = connections(adc, list, 16U);
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t t = widget_type(list[i]);
        if (t == WIDGET_PIN && (param(list[i], PARAM_PIN_CAPS) & PINCAP_IN)) {
            p->adc = adc;
            p->mixer = 0U;
            p->pin = list[i];
            p->adc_index = (uint8_t)i;
            return true;
        }
        if (t != WIDGET_MIXER && t != WIDGET_SELECTOR)
            continue;
        const unsigned m = connections(list[i], inner, 16U);
        for (unsigned j = 0; j < m; ++j) {
            if (widget_type(inner[j]) == WIDGET_PIN &&
                (param(inner[j], PARAM_PIN_CAPS) & PINCAP_IN)) {
                p->adc = adc;
                p->mixer = list[i];
                p->pin = inner[j];
                p->adc_index = (uint8_t)i;
                p->mixer_index = (uint8_t)j;
                return true;
            }
        }
    }
    return false;
}

static bool find_in_path(uint8_t afg, hda_in_path_t *p)
{
    const uint32_t nodes = param(afg, PARAM_NODE_COUNT);
    const uint8_t start = (uint8_t)(nodes >> 16), count = (uint8_t)nodes;
    int best = -1;
    hda_in_path_t candidate = {0};
    candidate.afg = afg;
    for (uint8_t nid = start; nid < (uint8_t)(start + count); ++nid) {
        if (widget_type(nid) != WIDGET_INPUT)
            continue;
        if (!in_path_from_adc(nid, &candidate))
            continue;
        const uint32_t config = verb12(candidate.pin, VERB_GET_CONFIG_DEFAULT, 0U);
        const unsigned port = config >> 30, device = (config >> 20) & 0xfU;
        int score = port == 1U ? 0 : 1;
        if (device == 0x0aU) /* mic in */
            score += 3;
        else if (device == 0x08U || device == 0x09U) /* line/aux in */
            score += 1;
        if (score > best) {
            best = score;
            *p = candidate;
        }
    }
    return best >= 0;
}

static void in_path_configure(const hda_in_path_t *p)
{
    (void)verb12(p->adc, VERB_SET_POWER_STATE, 0U);
    (void)verb12(p->pin, VERB_SET_POWER_STATE, 0U);
    (void)verb12(p->pin, VERB_SET_PIN_CTL, 0x20U); /* IN_EN */
    amp_unmute(p->pin, true, 0U, p->afg);
    if (p->mixer) {
        (void)verb12(p->mixer, VERB_SET_POWER_STATE, 0U);
        if (widget_type(p->mixer) == WIDGET_SELECTOR)
            (void)verb12(p->mixer, VERB_SET_CONN_SELECT, p->mixer_index);
        amp_unmute(p->mixer, true, p->mixer_index, p->afg);
        amp_unmute(p->mixer, false, 0U, p->afg);
    }
    if (widget_type(p->adc) == WIDGET_INPUT)
        (void)verb12(p->adc, VERB_SET_CONN_SELECT, p->adc_index);
    amp_unmute(p->adc, true, p->adc_index, p->afg);
    (void)verb4(p->adc, VERB4_SET_FORMAT, STREAM_FORMAT);
    (void)verb12(p->adc, VERB_SET_STREAM, (uint8_t)(IN_STREAM_TAG << 4));
}

static bool in_stream_init(uint8_t afg)
{
    const uint32_t iss = (r16(GCAP) >> 8) & 0xfU;
    hda_in_path_t path = {0};
    if (iss == 0U || !find_in_path(afg, &path))
        return false;
    sd_in = SD_BASE; /* input stream 0 */
    w8(sd_in + SD_CTL, (uint8_t)(r8(sd_in + SD_CTL) & ~SD_CTL_RUN));
    w8(sd_in + SD_CTL, (uint8_t)(r8(sd_in + SD_CTL) | SD_CTL_SRST));
    (void)wait8(sd_in + SD_CTL, SD_CTL_SRST, SD_CTL_SRST);
    w8(sd_in + SD_CTL, (uint8_t)(r8(sd_in + SD_CTL) & ~SD_CTL_SRST));
    if (!wait8(sd_in + SD_CTL, SD_CTL_SRST, 0U))
        return false;
    const uint64_t bdl_phys = hda_dma_alloc(0U), dma_phys = hda_dma_alloc(DMA_PAGES_ORDER);
    if (!bdl_phys || !dma_phys)
        return false;
    volatile hda_bdl_entry_t *bdl = (volatile hda_bdl_entry_t *)(usize)bdl_phys;
    for (uint32_t i = 0; i < BDL_ENTRIES; ++i) {
        bdl[i].addr = dma_phys + (uint64_t)i * BDL_ENTRY_BYTES;
        bdl[i].len = BDL_ENTRY_BYTES;
        bdl[i].ioc = (i + 1U == BDL_ENTRIES) ? 1U : 0U;
    }
    dma_in = (uint8_t *)(usize)dma_phys;
    in_last_lpib = 0U;
    in_last_tick = g_ticks;
    in_captured_bytes = 0U;
    in_path_configure(&path);
    w8(sd_in + SD_STS, 0x1cU);
    w32(sd_in + SD_CBL, DMA_BYTES);
    w16(sd_in + SD_LVI, BDL_ENTRIES - 1U);
    w16(sd_in + SD_FMT, STREAM_FORMAT);
    w32(sd_in + SD_BDPL, (uint32_t)bdl_phys);
    w32(sd_in + SD_BDPU, (uint32_t)(bdl_phys >> 32));
    w8(sd_in + SD_CTL_TAG, (uint8_t)((r8(sd_in + SD_CTL_TAG) & 0x0fU) | (IN_STREAM_TAG << 4)));
    return true;
}

void hda_pump(audio_ring_t *ring, unsigned gain_percent)
{
    if (!running || !ring)
        return;
    const uint32_t lpib = r32(sd + SD_LPIB) % DMA_BYTES;
    const uint8_t sts = r8(sd + SD_STS);
    if (sts & SD_STS_BCIS) w8(sd + SD_STS, SD_STS_BCIS);
    uint64_t delta = (lpib + DMA_BYTES - last_lpib) % DMA_BYTES;
    const uint64_t now_tick = g_ticks;
    const uint64_t dt_ms = (now_tick >= last_pump_tick) ? (now_tick - last_pump_tick) * 10ULL : 0ULL;
    /* Account for full DMA_BYTES wraparounds across long poll gaps (e.g. >=93 ms). */
    const uint64_t approx_bytes = (dt_ms * AUDIO_SAMPLE_RATE * AUDIO_BYTES_PER_FRAME) / 1000ULL;
    if (approx_bytes > delta + (DMA_BYTES / 2U)) {
        const uint64_t full_wraps = (approx_bytes - delta + (DMA_BYTES / 2U)) / DMA_BYTES;
        delta += full_wraps * DMA_BYTES;
    } else if ((sts & SD_STS_BCIS) != 0U && lpib >= last_lpib && dt_ms >= 80ULL) {
        delta += DMA_BYTES;
    }
    played_bytes += delta;
    last_lpib = lpib;
    last_pump_tick = now_tick;
    if (filled_bytes < played_bytes) {
        filled_bytes = played_bytes;
    }
    /* Stay one guard behind the read position: the FIFO prefetches. */
    fill(ring, gain_percent, played_bytes + DMA_BYTES - DMA_GUARD_BYTES);
}

uint64_t hda_played_bytes(void)
{
    return played_bytes;
}

bool hda_has_capture(void)
{
    return has_rx;
}

int hda_set_capture(bool enabled)
{
    if (!has_rx)
        return -1;
    if (enabled == rx_running)
        return 0;
    if (enabled) {
        in_last_lpib = r32(sd_in + SD_LPIB) % DMA_BYTES;
        in_last_tick = g_ticks;
        w8(sd_in + SD_STS, 0x1cU);
        w8(sd_in + SD_CTL, (uint8_t)(r8(sd_in + SD_CTL) | SD_CTL_RUN));
        if (!wait8(sd_in + SD_CTL, SD_CTL_RUN, SD_CTL_RUN))
            return -2;
        rx_running = true;
        hw_debug_str("AUDIO_HDA_RX start\n");
        return 0;
    }
    w8(sd_in + SD_CTL, (uint8_t)(r8(sd_in + SD_CTL) & ~SD_CTL_RUN));
    (void)wait8(sd_in + SD_CTL, SD_CTL_RUN, 0U);
    rx_running = false;
    hw_debug_str("AUDIO_HDA_RX stop\n");
    return 0;
}

void hda_capture_pump(audio_ring_t *ring, uint32_t *overruns)
{
    if (!has_rx || !rx_running || !ring || !dma_in)
        return;
    const uint32_t lpib = r32(sd_in + SD_LPIB) % DMA_BYTES;
    const uint8_t sts = r8(sd_in + SD_STS);
    if (sts & SD_STS_BCIS) w8(sd_in + SD_STS, SD_STS_BCIS);
    const uint64_t now_tick = g_ticks;
    const uint64_t dt_ms = (now_tick >= in_last_tick) ? (now_tick - in_last_tick) * 10ULL : 0ULL;
    in_last_tick = now_tick;
    uint32_t avail = (lpib + DMA_BYTES - in_last_lpib) % DMA_BYTES;
    if ((sts & SD_STS_BCIS) != 0U && lpib >= in_last_lpib && dt_ms >= 80ULL) {
        /* A full capture ring wrapped since last poll; read the full buffer and count overrun. */
        if (overruns) *overruns += DMA_BYTES / AUDIO_BYTES_PER_FRAME;
        avail = DMA_BYTES;
    }
    avail -= avail % AUDIO_BYTES_PER_FRAME;
    if (avail == 0U)
        return;
    hw_barrier();
    uint32_t read_pos = in_last_lpib;
    uint32_t left = avail;
    while (left > 0U) {
        uint32_t chunk = DMA_BYTES - read_pos;
        if (chunk > left)
            chunk = left;
        const uint32_t frames = chunk / AUDIO_BYTES_PER_FRAME;
        const uint32_t took = audio_ring_write(ring, (const int16_t *)(const void *)(dma_in + read_pos), frames);
        if (overruns && took < frames)
            *overruns += frames - took;
        read_pos = (read_pos + chunk) % DMA_BYTES;
        left -= chunk;
        in_captured_bytes += chunk;
    }
    in_last_lpib = read_pos;
}

uint64_t hda_captured_bytes(void)
{
    return in_captured_bytes;
}
