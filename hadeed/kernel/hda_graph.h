/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Freestanding Intel HDA codec widget-graph solver, multi-hop path config,
 * EAPD + jack-sense (GET_PIN_SENSE) selection, and debounced switching
 * (tested against Realtek ALC897 0x10ec0897 topology and cyclic graphs). */
#ifndef HADEED_HDA_GRAPH_H
#define HADEED_HDA_GRAPH_H

#include <stdbool.h>
#include <stdint.h>

#define HDA_GRAPH_MAX_HOPS     4U /* pin -> up to 3 mixers/selectors -> dac */
#define HDA_GRAPH_MAX_OUTPUTS  8U
#define HDA_GRAPH_MAX_CONNS    16U

/* Standard HDA verbs & parameters shared between hda.c and host tests */
#define HDA_VERB_GET_PARAM        0xf00U
#define HDA_VERB_GET_CONN_LIST    0xf02U
#define HDA_VERB_SET_CONN_SELECT  0x701U
#define HDA_VERB_SET_POWER_STATE  0x705U
#define HDA_VERB_SET_STREAM       0x706U
#define HDA_VERB_SET_PIN_CTL      0x707U
#define HDA_VERB_SET_UNSOL_ENABLE 0x708U
#define HDA_VERB_GET_PIN_SENSE    0xf09U
#define HDA_VERB_SET_EAPD         0x70cU
#define HDA_VERB_GET_CONFIG_DEF   0xf1cU
#define HDA_VERB4_SET_FORMAT      0x2U
#define HDA_VERB4_SET_AMP         0x3U

#define HDA_PARAM_VENDOR_ID       0x00U
#define HDA_PARAM_NODE_COUNT      0x04U
#define HDA_PARAM_FG_TYPE         0x05U
#define HDA_PARAM_WIDGET_CAPS     0x09U
#define HDA_PARAM_PIN_CAPS        0x0cU
#define HDA_PARAM_IN_AMP_CAPS     0x0dU
#define HDA_PARAM_CONN_LEN        0x0eU
#define HDA_PARAM_OUT_AMP_CAPS    0x12U

#define HDA_WIDGET_OUTPUT         0x0U
#define HDA_WIDGET_INPUT          0x1U
#define HDA_WIDGET_MIXER          0x2U
#define HDA_WIDGET_SELECTOR       0x3U
#define HDA_WIDGET_PIN            0x4U

#define HDA_WCAP_IN_AMP           (1U << 1)
#define HDA_WCAP_OUT_AMP          (1U << 2)
#define HDA_WCAP_CONN_LIST        (1U << 8)
#define HDA_PINCAP_DETECT         (1U << 2)
#define HDA_PINCAP_HP             (1U << 3)
#define HDA_PINCAP_OUT            (1U << 4)
#define HDA_PINCAP_IN             (1U << 5)
#define HDA_PINCAP_EAPD           (1U << 16)

/* Callback executing one HDA codec verb payload (20-bit verb+payload) for nid. */
typedef uint32_t (*hda_graph_verb_fn)(void *ctx, uint8_t nid, uint32_t verb_payload);

/* Path from an output Pin backwards to an Audio Output (DAC):
 *   nodes[0] = pin, nodes[1..hop_count-1] = mixers/selectors, nodes[hop_count] = dac.
 *   conn_idx[k] = index inside nodes[k]'s connection list pointing to nodes[k+1]. */
typedef struct {
    uint8_t afg;
    uint8_t pin;
    uint8_t dac;
    uint8_t hop_count; /* 1..HDA_GRAPH_MAX_HOPS (1 = direct pin->dac) */
    uint8_t nodes[HDA_GRAPH_MAX_HOPS + 1U];
    uint8_t conn_idx[HDA_GRAPH_MAX_HOPS];
    uint8_t conn_count[HDA_GRAPH_MAX_HOPS];
    uint32_t pin_default;
    uint32_t pin_caps;
    int score;
    bool headphone;
    bool has_eapd;
    bool has_detect;
} hda_out_path_t;

typedef struct {
    uint8_t afg;
    uint8_t count;
    uint8_t active; /* index into paths[] */
    hda_out_path_t paths[HDA_GRAPH_MAX_OUTPUTS];
    /* Debounce state for jack-sense switching (requires 2 matching polls) */
    uint8_t pending_idx;
    uint8_t pending_hits;
    bool pending_valid;
} hda_out_set_t;

/* Discover all cycle-free output paths (Pin -> [Mixer/Selector]* -> DAC) in AFG,
 * ordered by output priority (connected Line Out / Speaker / HP first).
 * Returns number of discovered paths (0 if none). */
unsigned hda_graph_discover_outputs(hda_graph_verb_fn fn, void *ctx, hda_out_set_t *out);

/* Configure all discovered output paths (power D0, stream format/tag, unmute
 * every hop, set PIN_CTL, enable EAPD BEFORE querying GET_PIN_SENSE, enable
 * unsolicited jack tags), then select the active output based on jack presence.
 * Returns active path index. */
uint8_t hda_graph_configure_and_select(hda_graph_verb_fn fn, void *ctx,
                                       hda_out_set_t *out,
                                       uint16_t stream_format, uint8_t stream_tag);

/* Poll GET_PIN_SENSE across detectable output pins with 2-sample debounce.
 * Switches active pin (unmuting new, muting old) only after 2 consecutive
 * agreeing reads. Returns true if active output changed. */
bool hda_graph_poll_jacks(hda_graph_verb_fn fn, void *ctx, hda_out_set_t *out);

#endif /* HADEED_HDA_GRAPH_H */
