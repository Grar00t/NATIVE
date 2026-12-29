/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host ASan/UBSan unit test for Hadeed's Intel HDA widget-graph solver:
 *  1. Realtek ALC897 (0x10ec0897) topology (Gigabyte H510M-H /proc/asound/card0/codec#0):
 *     AFG 0x01, DACs 0x02..0x05, Mixers 0x0c..0x0f (Amp-In mute=1),
 *     Rear Line Out Pin 0x14 (EAPD+Detect), Front HP Pin 0x1b (EAPD+Detect).
 *     Verifies EAPD is enabled BEFORE GET_PIN_SENSE, every hop is unmuted,
 *     initial jack selection, and 2-sample debounced jack switching (anti-chatter).
 *  2. 3-hop mixer/selector route (Pin -> Selector -> Mixer -> Mixer -> DAC).
 *  3. Cyclic widget graph (Pin -> MixA <-> MixB -> dead end) terminates safely.
 *  4. Minimal QEMU-like codec fallback (Pin 0x03 -> DAC 0x02, port=1 default). */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hda_graph.h"

#define MAX_NODES 64U
#define MAX_LOG   512U

typedef struct {
    bool present;
    uint32_t wcaps;
    uint32_t pin_caps;
    uint32_t in_amp_caps;
    uint32_t out_amp_caps;
    uint32_t cfg_default;
    uint8_t conns[16];
    uint8_t conn_len;
    bool conn_long_form;
    uint32_t pin_sense;
    /* Mutable verb state tracked during configuration */
    uint8_t power_state;
    uint8_t conn_select;
    uint8_t pin_ctl;
    uint8_t eapd;
    uint8_t unsol_ctl;
    uint16_t stream_fmt;
    uint8_t stream_tag;
    bool out_muted;
    uint8_t out_gain;
    bool in_muted[16];
    uint8_t in_gain[16];
    bool eapd_seen_before_sense;
    bool sense_seen_without_eapd;
} mock_node_t;

typedef struct {
    uint32_t vendor_id;
    uint8_t fg_start;
    uint8_t fg_count;
    uint8_t afg_nid;
    uint8_t afg_start;
    uint8_t afg_count;
    uint32_t afg_in_amp_caps;
    uint32_t afg_out_amp_caps;
    mock_node_t nodes[MAX_NODES];
    uint32_t verb_count;
} mock_codec_t;

static void codec_init(mock_codec_t *c, uint32_t vid, uint8_t afg, uint8_t start, uint8_t count)
{
    memset(c, 0, sizeof(*c));
    c->vendor_id = vid;
    c->fg_start = afg;
    c->fg_count = 1U;
    c->afg_nid = afg;
    c->afg_start = start;
    c->afg_count = count;
    for (unsigned i = 0; i < MAX_NODES; ++i) {
        c->nodes[i].power_state = 3U; /* D3 */
        c->nodes[i].out_muted = true;
        for (unsigned j = 0; j < 16U; ++j)
            c->nodes[i].in_muted[j] = true;
    }
}

static uint32_t mock_verb(void *ctx, uint8_t nid, uint32_t vp)
{
    mock_codec_t *c = (mock_codec_t *)ctx;
    c->verb_count++;
    assert(nid < MAX_NODES);
    mock_node_t *n = &c->nodes[nid];

    const uint32_t v4 = (vp >> 16) & 0xfU;
    if (v4 == HDA_VERB4_SET_FORMAT) {
        n->stream_fmt = (uint16_t)(vp & 0xffffU);
        return 0U;
    }
    if (v4 == HDA_VERB4_SET_AMP) {
        const uint16_t p = (uint16_t)(vp & 0xffffU);
        const bool set_out = (p & 0x8000U) != 0U;
        const bool set_in = (p & 0x4000U) != 0U;
        const uint8_t idx = (uint8_t)((p >> 8) & 0xfU);
        const bool mute = (p & 0x80U) != 0U;
        const uint8_t gain = (uint8_t)(p & 0x7fU);
        if (set_out) {
            n->out_muted = mute;
            n->out_gain = gain;
        }
        if (set_in && idx < 16U) {
            n->in_muted[idx] = mute;
            n->in_gain[idx] = gain;
        }
        return 0U;
    }

    const uint32_t v12 = (vp >> 8) & 0xfffU;
    const uint8_t payload = (uint8_t)(vp & 0xffU);
    if (v12 == HDA_VERB_GET_PARAM) {
        if (nid == 0U) {
            if (payload == HDA_PARAM_VENDOR_ID) return c->vendor_id;
            if (payload == HDA_PARAM_NODE_COUNT)
                return ((uint32_t)c->fg_start << 16) | c->fg_count;
            return 0U;
        }
        if (nid == c->afg_nid) {
            if (payload == HDA_PARAM_FG_TYPE) return 0x01U;
            if (payload == HDA_PARAM_NODE_COUNT)
                return ((uint32_t)c->afg_start << 16) | c->afg_count;
            if (payload == HDA_PARAM_IN_AMP_CAPS) return c->afg_in_amp_caps;
            if (payload == HDA_PARAM_OUT_AMP_CAPS) return c->afg_out_amp_caps;
            return 0U;
        }
        if (!n->present) return 0U;
        switch (payload) {
        case HDA_PARAM_WIDGET_CAPS: return n->wcaps;
        case HDA_PARAM_PIN_CAPS: return n->pin_caps;
        case HDA_PARAM_IN_AMP_CAPS: return n->in_amp_caps;
        case HDA_PARAM_OUT_AMP_CAPS: return n->out_amp_caps;
        case HDA_PARAM_CONN_LEN:
            return (uint32_t)n->conn_len | (n->conn_long_form ? 0x80U : 0U);
        default: return 0U;
        }
    }
    if (v12 == HDA_VERB_GET_CONN_LIST) {
        uint32_t r = 0U;
        if (n->conn_long_form) {
            for (unsigned k = 0; k < 2U; ++k) {
                const unsigned idx = (unsigned)payload + k;
                if (idx < n->conn_len)
                    r |= (uint32_t)n->conns[idx] << (k * 16U);
            }
        } else {
            for (unsigned k = 0; k < 4U; ++k) {
                const unsigned idx = (unsigned)payload + k;
                if (idx < n->conn_len)
                    r |= (uint32_t)n->conns[idx] << (k * 8U);
            }
        }
        return r;
    }
    if (v12 == HDA_VERB_GET_CONFIG_DEF)
        return n->cfg_default;
    if (v12 == HDA_VERB_SET_POWER_STATE) {
        n->power_state = payload;
        return 0U;
    }
    if (v12 == HDA_VERB_SET_CONN_SELECT) {
        n->conn_select = payload;
        return 0U;
    }
    if (v12 == HDA_VERB_SET_STREAM) {
        n->stream_tag = (uint8_t)(payload >> 4);
        return 0U;
    }
    if (v12 == HDA_VERB_SET_PIN_CTL) {
        n->pin_ctl = payload;
        return 0U;
    }
    if (v12 == HDA_VERB_SET_EAPD) {
        n->eapd = payload;
        return 0U;
    }
    if (v12 == HDA_VERB_SET_UNSOL_ENABLE) {
        n->unsol_ctl = payload;
        return 0U;
    }
    if (v12 == HDA_VERB_GET_PIN_SENSE) {
        if ((n->pin_caps & HDA_PINCAP_EAPD) != 0U) {
            if ((n->eapd & 0x02U) != 0U)
                n->eapd_seen_before_sense = true;
            else
                n->sense_seen_without_eapd = true;
        }
        return n->pin_sense;
    }
    return 0U;
}

/* Build the exact Realtek ALC897 (0x10ec0897) topology observed on Gigabyte H510M-H. */
static void build_alc897(mock_codec_t *c)
{
    codec_init(c, 0x10ec0897U, 0x01U, 0x02U, 0x25U);

    /* DACs 0x02..0x05: Audio Output, Amp-Out ofs=0x57 nsteps=0x57 */
    for (uint8_t nid = 0x02U; nid <= 0x05U; ++nid) {
        c->nodes[nid].present = true;
        c->nodes[nid].wcaps = (HDA_WIDGET_OUTPUT << 20) | 0x41dU;
        c->nodes[nid].out_amp_caps = 0x00025757U;
    }

    /* Loopback mixer 0x0b (no DAC path) */
    c->nodes[0x0bU].present = true;
    c->nodes[0x0bU].wcaps = (HDA_WIDGET_MIXER << 20) | 0x10bU;
    c->nodes[0x0bU].in_amp_caps = 0x80051f17U;

    /* Mixers 0x0c..0x0f: [DAC, 0x0b], Amp-In mute=1 */
    for (uint8_t i = 0U; i < 4U; ++i) {
        const uint8_t nid = (uint8_t)(0x0cU + i);
        c->nodes[nid].present = true;
        c->nodes[nid].wcaps = (HDA_WIDGET_MIXER << 20) | 0x0010bU;
        c->nodes[nid].in_amp_caps = 0x80000000U;
        c->nodes[nid].conns[0] = (uint8_t)(0x02U + i);
        c->nodes[nid].conns[1] = 0x0bU;
        c->nodes[nid].conn_len = 2U;
    }

    /* Mixer 0x26: [0x25 (absent), 0x0b], Amp-In mute=1 (from ALC897 codec#0) */
    c->nodes[0x26U].present = true;
    c->nodes[0x26U].wcaps = (HDA_WIDGET_MIXER << 20) | 0x0010bU;
    c->nodes[0x26U].in_amp_caps = 0x80000000U;
    c->nodes[0x26U].conns[0] = 0x25U;
    c->nodes[0x26U].conns[1] = 0x0bU;
    c->nodes[0x26U].conn_len = 2U;

    /* Pin 0x14: Rear Line Out, EAPD+Detect, Conn [0x0c], Amp-Out mute=1 */
    c->nodes[0x14U].present = true;
    c->nodes[0x14U].wcaps = (HDA_WIDGET_PIN << 20) | 0x0058dU;
    c->nodes[0x14U].pin_caps = 0x0001003eU; /* IN|OUT|HP|EAPD|Detect */
    c->nodes[0x14U].out_amp_caps = 0x80000000U;
    c->nodes[0x14U].cfg_default = 0x01014010U;
    c->nodes[0x14U].conns[0] = 0x0cU;
    c->nodes[0x14U].conn_len = 1U;

    /* Pin 0x1b: Front HP Out, EAPD+Detect, Conn [0x0c,0x0d,0x0e,0x0f,0x26], Amp-Out mute=1 */
    c->nodes[0x1bU].present = true;
    c->nodes[0x1bU].wcaps = (HDA_WIDGET_PIN << 20) | 0x0058fU;
    c->nodes[0x1bU].pin_caps = 0x0001373eU; /* IN|OUT|HP|EAPD|Detect */
    c->nodes[0x1bU].out_amp_caps = 0x80000000U;
    c->nodes[0x1bU].cfg_default = 0x02214020U;
    c->nodes[0x1bU].conns[0] = 0x0cU;
    c->nodes[0x1bU].conns[1] = 0x0dU;
    c->nodes[0x1bU].conns[2] = 0x0eU;
    c->nodes[0x1bU].conns[3] = 0x0fU;
    c->nodes[0x1bU].conns[4] = 0x26U;
    c->nodes[0x1bU].conn_len = 5U;

    /* Unconnected internal pin 0x15 (port=1 -> skipped) */
    c->nodes[0x15U].present = true;
    c->nodes[0x15U].wcaps = (HDA_WIDGET_PIN << 20) | 0x0058dU;
    c->nodes[0x15U].pin_caps = 0x0001003eU;
    c->nodes[0x15U].cfg_default = 0x411111f0U;
    c->nodes[0x15U].conns[0] = 0x0dU;
    c->nodes[0x15U].conn_len = 1U;

    /* Mic input pin 0x18 (device=0x0a -> skipped as output) */
    c->nodes[0x18U].present = true;
    c->nodes[0x18U].wcaps = (HDA_WIDGET_PIN << 20) | 0x0058fU;
    c->nodes[0x18U].pin_caps = 0x00003737U;
    c->nodes[0x18U].cfg_default = 0x01a19030U;
    c->nodes[0x18U].conns[0] = 0x0cU;
    c->nodes[0x18U].conn_len = 1U;
}

static void test_alc897_topology_and_debounce(void)
{
    mock_codec_t c;
    build_alc897(&c);
    /* Start with Rear Line Out plugged (0x14), Front HP unplugged (0x1b). */
    c.nodes[0x14U].pin_sense = 0x80000000U;
    c.nodes[0x1bU].pin_sense = 0x00000000U;

    hda_out_set_t set;
    const unsigned n = hda_graph_discover_outputs(mock_verb, &c, &set);
    assert(n == 2U);
    assert(set.afg == 0x01U);
    /* Path 0 is Rear Line Out 0x14 -> Mixer 0x0c -> DAC 0x02 */
    assert(set.paths[0].pin == 0x14U);
    assert(set.paths[0].hop_count == 2U);
    assert(set.paths[0].nodes[1] == 0x0cU);
    assert(set.paths[0].dac == 0x02U);
    assert(!set.paths[0].headphone);
    /* Path 1 is Front HP Out 0x1b -> Mixer 0x0c -> DAC 0x02 */
    assert(set.paths[1].pin == 0x1bU);
    assert(set.paths[1].hop_count == 2U);
    assert(set.paths[1].nodes[1] == 0x0cU);
    assert(set.paths[1].dac == 0x02U);
    assert(set.paths[1].headphone);

    const uint8_t active = hda_graph_configure_and_select(mock_verb, &c, &set, 0x4011U, 1U);
    assert(active == 0U);
    assert(set.paths[active].pin == 0x14U);

    /* Verify EAPD enabled BEFORE GET_PIN_SENSE on both pins */
    assert(c.nodes[0x14U].eapd == 0x02U);
    assert(c.nodes[0x1bU].eapd == 0x02U);
    assert(c.nodes[0x14U].eapd_seen_before_sense);
    assert(!c.nodes[0x14U].sense_seen_without_eapd);
    assert(c.nodes[0x1bU].eapd_seen_before_sense);
    assert(!c.nodes[0x1bU].sense_seen_without_eapd);

    /* Verify unsolicited tags enabled on both detectable pins */
    assert((c.nodes[0x14U].unsol_ctl & 0x80U) != 0U);
    assert((c.nodes[0x1bU].unsol_ctl & 0x80U) != 0U);

    /* Verify DAC 0x02, Mixer 0x0c input 0, and active Pin 0x14 are unmuted; 0x1b muted */
    assert(c.nodes[0x02U].power_state == 0U);
    assert(c.nodes[0x02U].stream_fmt == 0x4011U);
    assert(c.nodes[0x02U].stream_tag == 1U);
    assert(!c.nodes[0x02U].out_muted);
    assert(c.nodes[0x02U].out_gain == 0x57U);
    assert(!c.nodes[0x0cU].in_muted[0]);
    assert(!c.nodes[0x14U].out_muted);
    assert(c.nodes[0x14U].pin_ctl == 0x40U);
    assert(c.nodes[0x1bU].out_muted);
    assert(c.nodes[0x1bU].pin_ctl == 0xc0U);
    assert(c.nodes[0x1bU].conn_select == 0U);

    /* Jack chatter test: single transient HP plug must NOT switch */
    c.nodes[0x1bU].pin_sense = 0x80000000U;
    assert(!hda_graph_poll_jacks(mock_verb, &c, &set));
    assert(set.active == 0U);
    assert(!c.nodes[0x14U].out_muted);
    assert(c.nodes[0x1bU].out_muted);

    /* Bounce back to unplugged -> resets debounce counter */
    c.nodes[0x1bU].pin_sense = 0x00000000U;
    assert(!hda_graph_poll_jacks(mock_verb, &c, &set));
    assert(set.active == 0U);

    /* Sustained HP plug: 2 consecutive agreeing polls switch 0x14 -> 0x1b */
    c.nodes[0x1bU].pin_sense = 0x80000000U;
    assert(!hda_graph_poll_jacks(mock_verb, &c, &set)); /* hit 1 */
    assert(hda_graph_poll_jacks(mock_verb, &c, &set));  /* hit 2 -> switch */
    assert(set.active == 1U);
    assert(set.paths[set.active].pin == 0x1bU);
    assert(c.nodes[0x14U].out_muted);
    assert(!c.nodes[0x1bU].out_muted);

    /* Sustained HP unplug: 1 glitch ignored, 2 consecutive switch back 0x1b -> 0x14 */
    c.nodes[0x1bU].pin_sense = 0x00000000U;
    assert(!hda_graph_poll_jacks(mock_verb, &c, &set)); /* hit 1 */
    assert(hda_graph_poll_jacks(mock_verb, &c, &set));  /* hit 2 -> switch */
    assert(set.active == 0U);
    assert(!c.nodes[0x14U].out_muted);
    assert(c.nodes[0x1bU].out_muted);
}

static void test_multihop_and_long_conn(void)
{
    mock_codec_t c;
    codec_init( &c, 0x10ec0999U, 0x01U, 0x02U, 0x10U);
    /* Pin 0x06 -> Selector 0x05 (idx 1) -> Mixer 0x04 (idx 0) -> Mixer 0x03 (idx 1) -> DAC 0x02 */
    c.nodes[0x02U].present = true;
    c.nodes[0x02U].wcaps = (HDA_WIDGET_OUTPUT << 20) | HDA_WCAP_OUT_AMP;
    c.nodes[0x02U].out_amp_caps = 0x00000040U;

    c.nodes[0x03U].present = true;
    c.nodes[0x03U].wcaps = (HDA_WIDGET_MIXER << 20) | HDA_WCAP_IN_AMP | HDA_WCAP_OUT_AMP;
    c.nodes[0x03U].conns[0] = 0x09U; /* dead */
    c.nodes[0x03U].conns[1] = 0x02U;
    c.nodes[0x03U].conn_len = 2U;

    c.nodes[0x04U].present = true;
    c.nodes[0x04U].wcaps = (HDA_WIDGET_MIXER << 20) | HDA_WCAP_IN_AMP;
    c.nodes[0x04U].conns[0] = 0x03U;
    c.nodes[0x04U].conn_len = 1U;
    c.nodes[0x04U].conn_long_form = true; /* exercise long-form connection list */

    c.nodes[0x05U].present = true;
    c.nodes[0x05U].wcaps = (HDA_WIDGET_SELECTOR << 20) | HDA_WCAP_IN_AMP | HDA_WCAP_OUT_AMP;
    c.nodes[0x05U].conns[0] = 0x09U;
    c.nodes[0x05U].conns[1] = 0x04U;
    c.nodes[0x05U].conn_len = 2U;

    c.nodes[0x06U].present = true;
    c.nodes[0x06U].wcaps = (HDA_WIDGET_PIN << 20) | HDA_WCAP_OUT_AMP;
    c.nodes[0x06U].pin_caps = HDA_PINCAP_OUT;
    c.nodes[0x06U].cfg_default = 0x01014010U;
    c.nodes[0x06U].conns[0] = 0x05U;
    c.nodes[0x06U].conn_len = 1U;

    hda_out_set_t set;
    assert(hda_graph_discover_outputs(mock_verb, &c, &set) == 1U);
    assert(set.paths[0].hop_count == 4U);
    assert(set.paths[0].nodes[0] == 0x06U);
    assert(set.paths[0].nodes[1] == 0x05U);
    assert(set.paths[0].nodes[2] == 0x04U);
    assert(set.paths[0].nodes[3] == 0x03U);
    assert(set.paths[0].nodes[4] == 0x02U);

    (void)hda_graph_configure_and_select(mock_verb, &c, &set, 0x4011U, 1U);
    assert(c.nodes[0x05U].conn_select == 1U);
    assert(!c.nodes[0x05U].in_muted[1]);
    assert(!c.nodes[0x05U].out_muted);
    assert(!c.nodes[0x04U].in_muted[0]);
    assert(!c.nodes[0x03U].in_muted[1]);
    assert(!c.nodes[0x03U].out_muted);
    assert(!c.nodes[0x02U].out_muted);
    assert(!c.nodes[0x06U].out_muted);
}

static void test_cyclic_graph_guard(void)
{
    mock_codec_t c;
    codec_init(&c, 0xdeadbeefU, 0x01U, 0x02U, 0x08U);
    /* Pin 0x04 -> Mix 0x02 <-> Mix 0x03 (cycle, no DAC) */
    c.nodes[0x02U].present = true;
    c.nodes[0x02U].wcaps = (HDA_WIDGET_MIXER << 20);
    c.nodes[0x02U].conns[0] = 0x03U;
    c.nodes[0x02U].conn_len = 1U;

    c.nodes[0x03U].present = true;
    c.nodes[0x03U].wcaps = (HDA_WIDGET_MIXER << 20);
    c.nodes[0x03U].conns[0] = 0x02U;
    c.nodes[0x03U].conn_len = 1U;

    c.nodes[0x04U].present = true;
    c.nodes[0x04U].wcaps = (HDA_WIDGET_PIN << 20);
    c.nodes[0x04U].pin_caps = HDA_PINCAP_OUT;
    c.nodes[0x04U].cfg_default = 0x01014010U;
    c.nodes[0x04U].conns[0] = 0x02U;
    c.nodes[0x04U].conn_len = 1U;

    hda_out_set_t set;
    assert(hda_graph_discover_outputs(mock_verb, &c, &set) == 0U);
    assert(c.verb_count < 200U);
}

static void test_qemu_minimal_fallback(void)
{
    mock_codec_t c;
    codec_init(&c, 0x1af40012U, 0x01U, 0x02U, 0x04U);
    /* Minimal QEMU-like codec: DAC 0x02, Pin 0x03 with port=1 fallback */
    c.nodes[0x02U].present = true;
    c.nodes[0x02U].wcaps = (HDA_WIDGET_OUTPUT << 20) | HDA_WCAP_OUT_AMP;
    c.nodes[0x02U].out_amp_caps = 0x0000004aU;

    c.nodes[0x03U].present = true;
    c.nodes[0x03U].wcaps = (HDA_WIDGET_PIN << 20);
    c.nodes[0x03U].pin_caps = HDA_PINCAP_OUT;
    c.nodes[0x03U].cfg_default = 0x40000000U; /* port=1 (unconnected default) */
    c.nodes[0x03U].conns[0] = 0x02U;
    c.nodes[0x03U].conn_len = 1U;

    hda_out_set_t set;
    assert(hda_graph_discover_outputs(mock_verb, &c, &set) == 1U);
    assert(set.paths[0].pin == 0x03U);
    assert(set.paths[0].dac == 0x02U);
    assert(set.paths[0].hop_count == 1U);
    (void)hda_graph_configure_and_select(mock_verb, &c, &set, 0x4011U, 1U);
    assert(!c.nodes[0x02U].out_muted);
    assert(c.nodes[0x03U].pin_ctl == 0x40U);
}

int main(void)
{
    test_alc897_topology_and_debounce();
    test_multihop_and_long_conn();
    test_cyclic_graph_guard();
    test_qemu_minimal_fallback();
    puts("HDA_GRAPH_TEST=PASS (alc897_0x10ec0897=PASS eapd_before_sense=PASS debounce=PASS multihop_4=PASS cycle_guard=PASS qemu_fallback=PASS)");
    return 0;
}
