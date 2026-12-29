/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. See hda_graph.h. */
#include "hda_graph.h"

static uint32_t v12(hda_graph_verb_fn fn, void *ctx, uint8_t nid, uint32_t verb, uint8_t payload)
{
    return fn(ctx, nid, (verb << 8) | payload);
}

static uint32_t v4(hda_graph_verb_fn fn, void *ctx, uint8_t nid, uint32_t verb, uint16_t payload)
{
    return fn(ctx, nid, (verb << 16) | payload);
}

static uint32_t get_param(hda_graph_verb_fn fn, void *ctx, uint8_t nid, uint8_t id)
{
    return v12(fn, ctx, nid, HDA_VERB_GET_PARAM, id);
}

static uint8_t widget_type(hda_graph_verb_fn fn, void *ctx, uint8_t nid)
{
    const uint32_t wcaps = get_param(fn, ctx, nid, HDA_PARAM_WIDGET_CAPS);
    if (wcaps == 0U || wcaps == 0xffffffffU)
        return 0xffU; /* unimplemented or unresponsive NID */
    return (uint8_t)((wcaps >> 20) & 0xfU);
}

static unsigned get_connections(hda_graph_verb_fn fn, void *ctx, uint8_t nid,
                                uint8_t *out, unsigned max)
{
    const uint32_t len_reg = get_param(fn, ctx, nid, HDA_PARAM_CONN_LEN);
    const unsigned long_form = (len_reg >> 7) & 1U;
    unsigned total = len_reg & 0x7fU;
    if (total > max) total = max;
    const unsigned step = long_form ? 2U : 4U;
    unsigned count = 0U;
    for (unsigned i = 0U; i < total; i += step) {
        const uint32_t r = v12(fn, ctx, nid, HDA_VERB_GET_CONN_LIST, (uint8_t)i);
        for (unsigned k = 0U; k < step && count < total; ++k) {
            const uint16_t entry = long_form
                ? (uint16_t)((r >> (k * 16U)) & 0xffffU)
                : (uint16_t)((r >> (k * 8U)) & 0xffU);
            out[count++] = (uint8_t)(entry & 0x7fU);
        }
    }
    return count;
}

static bool visited_get(const uint8_t visited[32], uint8_t nid)
{
    return (visited[nid >> 3] & (uint8_t)(1U << (nid & 7U))) != 0U;
}

static void visited_set(uint8_t visited[32], uint8_t nid)
{
    visited[nid >> 3] = (uint8_t)(visited[nid >> 3] | (uint8_t)(1U << (nid & 7U)));
}

/* Cycle-guarded DFS from nodes[depth] up to HDA_GRAPH_MAX_HOPS to reach a DAC. */
static bool dfs_to_dac(hda_graph_verb_fn fn, void *ctx, uint8_t depth,
                       uint8_t visited[32], hda_out_path_t *p)
{
    uint8_t list[HDA_GRAPH_MAX_CONNS];
    if (depth >= HDA_GRAPH_MAX_HOPS)
        return false;
    const uint8_t cur = p->nodes[depth];
    const unsigned n = get_connections(fn, ctx, cur, list, HDA_GRAPH_MAX_CONNS);
    p->conn_count[depth] = (uint8_t)n;

    /* Pass 1: prefer a direct DAC at this hop so we pick the shortest route. */
    for (unsigned i = 0U; i < n; ++i) {
        const uint8_t next = list[i];
        if (next == 0U || visited_get(visited, next))
            continue;
        if (widget_type(fn, ctx, next) == HDA_WIDGET_OUTPUT) {
            p->conn_idx[depth] = (uint8_t)i;
            p->nodes[depth + 1U] = next;
            p->hop_count = (uint8_t)(depth + 1U);
            p->dac = next;
            return true;
        }
    }

    /* Pass 2: traverse mixers/selectors with visited cycle guard. */
    for (unsigned i = 0U; i < n; ++i) {
        const uint8_t next = list[i];
        if (next == 0U || visited_get(visited, next))
            continue;
        const uint8_t wt = widget_type(fn, ctx, next);
        if (wt != HDA_WIDGET_MIXER && wt != HDA_WIDGET_SELECTOR)
            continue;
        visited_set(visited, next);
        p->conn_idx[depth] = (uint8_t)i;
        p->nodes[depth + 1U] = next;
        if (dfs_to_dac(fn, ctx, (uint8_t)(depth + 1U), visited, p))
            return true;
    }
    return false;
}

static bool path_from_pin(hda_graph_verb_fn fn, void *ctx, uint8_t afg,
                          uint8_t pin, hda_out_path_t *p)
{
    uint8_t visited[32];
    for (unsigned i = 0U; i < 32U; ++i) visited[i] = 0U;
    for (unsigned i = 0U; i <= HDA_GRAPH_MAX_HOPS; ++i) p->nodes[i] = 0U;
    for (unsigned i = 0U; i < HDA_GRAPH_MAX_HOPS; ++i) {
        p->conn_idx[i] = 0U;
        p->conn_count[i] = 0U;
    }
    p->afg = afg;
    p->pin = pin;
    p->dac = 0U;
    p->hop_count = 0U;
    p->nodes[0] = pin;
    visited_set(visited, pin);
    return dfs_to_dac(fn, ctx, 0U, visited, p);
}

static int score_output_pin(uint32_t cfg_def, uint32_t pin_caps)
{
    const unsigned port = (cfg_def >> 30) & 3U;
    const unsigned device = (cfg_def >> 20) & 0xfU;
    const unsigned loc = (cfg_def >> 24) & 0x3fU;
    int score = 0;
    if (port == 1U)
        return -1; /* explicitly "no physical connection" */
    /* Line Out (0), Speaker (1), HP Out (2) are primary analog outputs */
    if (device == 0U || device == 1U || device == 2U)
        score += 10;
    else if (device == 4U || device == 5U) /* SPDIF/Digital */
        score += 2;
    else
        return -1; /* skip mic/line-in/other non-output defaults */
    if (port == 0U) /* external jack */
        score += 4;
    else if (port == 2U) /* fixed internal speaker */
        score += 3;
    if (pin_caps & HDA_PINCAP_EAPD)
        score += 1;
    /* Rear line-out gets slight deterministic tie-break over front HP when
     * neither jack sense reports a plugged device yet. */
    if (device == 0U && (loc & 0xfU) == 1U)
        score += 1;
    return score;
}

unsigned hda_graph_discover_outputs(hda_graph_verb_fn fn, void *ctx, hda_out_set_t *out)
{
    if (!fn || !out)
        return 0U;
    out->afg = 0U;
    out->count = 0U;
    out->active = 0U;
    out->pending_idx = 0U;
    out->pending_hits = 0U;
    out->pending_valid = false;

    const uint32_t root = get_param(fn, ctx, 0U, HDA_PARAM_NODE_COUNT);
    const uint8_t fg_start = (uint8_t)(root >> 16);
    const uint8_t fg_count = (uint8_t)root;
    for (uint8_t fg = fg_start; fg < (uint8_t)(fg_start + fg_count); ++fg) {
        if ((get_param(fn, ctx, fg, HDA_PARAM_FG_TYPE) & 0xffU) == 1U) {
            out->afg = fg;
            break;
        }
    }
    if (!out->afg)
        return 0U;

    const uint32_t nodes = get_param(fn, ctx, out->afg, HDA_PARAM_NODE_COUNT);
    const uint8_t start = (uint8_t)(nodes >> 16);
    const uint8_t count = (uint8_t)nodes;

    for (uint8_t nid = start; nid < (uint8_t)(start + count); ++nid) {
        if (widget_type(fn, ctx, nid) != HDA_WIDGET_PIN)
            continue;
        const uint32_t pcaps = get_param(fn, ctx, nid, HDA_PARAM_PIN_CAPS);
        if (!(pcaps & HDA_PINCAP_OUT))
            continue;
        const uint32_t cdef = v12(fn, ctx, nid, HDA_VERB_GET_CONFIG_DEF, 0U);
        const int sc = score_output_pin(cdef, pcaps);
        if (sc < 0)
            continue;
        hda_out_path_t cand;
        if (!path_from_pin(fn, ctx, out->afg, nid, &cand))
            continue;
        const unsigned device = (cdef >> 20) & 0xfU;
        cand.pin_default = cdef;
        cand.pin_caps = pcaps;
        cand.score = sc;
        cand.headphone = (device == 2U) && ((pcaps & HDA_PINCAP_HP) != 0U);
        cand.has_eapd = (pcaps & HDA_PINCAP_EAPD) != 0U;
        cand.has_detect = (pcaps & HDA_PINCAP_DETECT) != 0U;

        if (out->count < HDA_GRAPH_MAX_OUTPUTS) {
            out->paths[out->count++] = cand;
        }
    }

    /* Fallback: if all output pins had port==1 or unknown device (e.g. minimal
     * emulated codecs), accept any OUT-capable pin with a valid path to a DAC. */
    if (out->count == 0U) {
        for (uint8_t nid = start; nid < (uint8_t)(start + count); ++nid) {
            if (widget_type(fn, ctx, nid) != HDA_WIDGET_PIN)
                continue;
            const uint32_t pcaps = get_param(fn, ctx, nid, HDA_PARAM_PIN_CAPS);
            if (!(pcaps & HDA_PINCAP_OUT))
                continue;
            hda_out_path_t cand;
            if (!path_from_pin(fn, ctx, out->afg, nid, &cand))
                continue;
            const uint32_t cdef = v12(fn, ctx, nid, HDA_VERB_GET_CONFIG_DEF, 0U);
            const unsigned device = (cdef >> 20) & 0xfU;
            cand.pin_default = cdef;
            cand.pin_caps = pcaps;
            cand.score = 1;
            cand.headphone = (device == 2U) && ((pcaps & HDA_PINCAP_HP) != 0U);
            cand.has_eapd = (pcaps & HDA_PINCAP_EAPD) != 0U;
            cand.has_detect = (pcaps & HDA_PINCAP_DETECT) != 0U;
            out->paths[out->count++] = cand;
            if (out->count >= HDA_GRAPH_MAX_OUTPUTS)
                break;
        }
    }

    /* Insertion sort descending by score (stable by NID order). */
    for (unsigned i = 1U; i < out->count; ++i) {
        hda_out_path_t key = out->paths[i];
        unsigned j = i;
        while (j > 0U && out->paths[j - 1U].score < key.score) {
            out->paths[j] = out->paths[j - 1U];
            --j;
        }
        out->paths[j] = key;
    }
    return out->count;
}

static void amp_set(hda_graph_verb_fn fn, void *ctx, uint8_t nid,
                    bool input, uint8_t index, uint8_t afg, bool mute)
{
    const uint32_t caps = get_param(fn, ctx, nid, HDA_PARAM_WIDGET_CAPS);
    if (!(caps & (input ? HDA_WCAP_IN_AMP : HDA_WCAP_OUT_AMP)))
        return;
    const uint8_t cap_param = input ? HDA_PARAM_IN_AMP_CAPS : HDA_PARAM_OUT_AMP_CAPS;
    uint32_t amp = get_param(fn, ctx, nid, cap_param);
    if (amp == 0U)
        amp = get_param(fn, ctx, afg, cap_param);
    const uint16_t gain = mute ? 0x0080U : (uint16_t)(amp & 0x7fU); /* 0 dB or mute */
    const uint16_t which = input ? (uint16_t)(0x7000U | ((uint16_t)index << 8)) : 0xb000U;
    (void)v4(fn, ctx, nid, HDA_VERB4_SET_AMP, (uint16_t)(which | gain));
}

static void configure_path_nodes(hda_graph_verb_fn fn, void *ctx,
                                 const hda_out_path_t *p,
                                 uint16_t stream_format, uint8_t stream_tag,
                                 uint8_t unsol_tag, bool unmute_pin)
{
    /* Power up DAC and all hops from DAC toward Pin. */
    (void)v12(fn, ctx, p->dac, HDA_VERB_SET_POWER_STATE, 0U);
    (void)v4(fn, ctx, p->dac, HDA_VERB4_SET_FORMAT, stream_format);
    (void)v12(fn, ctx, p->dac, HDA_VERB_SET_STREAM, (uint8_t)(stream_tag << 4));
    amp_set(fn, ctx, p->dac, false, 0U, p->afg, false);

    for (int k = (int)p->hop_count - 1; k >= 1; --k) {
        const uint8_t nid = p->nodes[k];
        (void)v12(fn, ctx, nid, HDA_VERB_SET_POWER_STATE, 0U);
        if (p->conn_count[k] > 1U && widget_type(fn, ctx, nid) == HDA_WIDGET_SELECTOR)
            (void)v12(fn, ctx, nid, HDA_VERB_SET_CONN_SELECT, p->conn_idx[k]);
        amp_set(fn, ctx, nid, true, p->conn_idx[k], p->afg, false);
        amp_set(fn, ctx, nid, false, 0U, p->afg, false);
    }

    (void)v12(fn, ctx, p->pin, HDA_VERB_SET_POWER_STATE, 0U);
    if (p->conn_count[0] > 1U)
        (void)v12(fn, ctx, p->pin, HDA_VERB_SET_CONN_SELECT, p->conn_idx[0]);
    (void)v12(fn, ctx, p->pin, HDA_VERB_SET_PIN_CTL,
              (uint8_t)(p->headphone ? 0xc0U : 0x40U));
    /* Enable EAPD BEFORE querying GET_PIN_SENSE (required on Realtek ALC897). */
    if (p->has_eapd)
        (void)v12(fn, ctx, p->pin, HDA_VERB_SET_EAPD, 0x02U);
    if (p->has_detect && unsol_tag != 0U)
        (void)v12(fn, ctx, p->pin, HDA_VERB_SET_UNSOL_ENABLE, (uint8_t)(0x80U | (unsol_tag & 0x3fU)));
    amp_set(fn, ctx, p->pin, false, 0U, p->afg, !unmute_pin);
}

static bool pin_is_present(hda_graph_verb_fn fn, void *ctx, const hda_out_path_t *p)
{
    if (!p->has_detect)
        return false;
    const uint32_t sense = v12(fn, ctx, p->pin, HDA_VERB_GET_PIN_SENSE, 0U);
    return (sense & (1U << 31)) != 0U;
}

static uint8_t choose_active_index(hda_graph_verb_fn fn, void *ctx, const hda_out_set_t *out)
{
    /* Priority 1: plugged-in headphone jack (e.g. ALC897 Front HP 0x1b). */
    for (uint8_t i = 0U; i < out->count; ++i) {
        if (out->paths[i].headphone && pin_is_present(fn, ctx, &out->paths[i]))
            return i;
    }
    /* Priority 2: any plugged-in output jack (e.g. ALC897 Rear Line Out 0x14). */
    for (uint8_t i = 0U; i < out->count; ++i) {
        if (pin_is_present(fn, ctx, &out->paths[i]))
            return i;
    }
    /* Fallback: highest-scored default output (index 0) so un-sensed outputs work. */
    return 0U;
}

static void apply_active_mute(hda_graph_verb_fn fn, void *ctx, const hda_out_set_t *out)
{
    for (uint8_t i = 0U; i < out->count; ++i) {
        const bool active = (i == out->active);
        amp_set(fn, ctx, out->paths[i].pin, false, 0U, out->afg, !active);
    }
}

uint8_t hda_graph_configure_and_select(hda_graph_verb_fn fn, void *ctx,
                                       hda_out_set_t *out,
                                       uint16_t stream_format, uint8_t stream_tag)
{
    if (!fn || !out || out->count == 0U)
        return 0U;
    (void)v12(fn, ctx, out->afg, HDA_VERB_SET_POWER_STATE, 0U);
    /* Step 1: power up, unmute all hops, and enable EAPD on every discovered output. */
    for (uint8_t i = 0U; i < out->count; ++i) {
        configure_path_nodes(fn, ctx, &out->paths[i], stream_format, stream_tag,
                             (uint8_t)(i + 1U), false);
    }
    /* Step 2: now read GET_PIN_SENSE (after EAPD) and unmute the active pin. */
    out->active = choose_active_index(fn, ctx, out);
    out->pending_idx = out->active;
    out->pending_hits = 0U;
    out->pending_valid = false;
    apply_active_mute(fn, ctx, out);
    return out->active;
}

bool hda_graph_poll_jacks(hda_graph_verb_fn fn, void *ctx, hda_out_set_t *out)
{
    if (!fn || !out || out->count < 2U)
        return false;
    const uint8_t want = choose_active_index(fn, ctx, out);
    if (want == out->active) {
        out->pending_valid = false;
        out->pending_hits = 0U;
        return false;
    }
    if (!out->pending_valid || out->pending_idx != want) {
        out->pending_valid = true;
        out->pending_idx = want;
        out->pending_hits = 1U;
        return false; /* require 2 consecutive matching polls to debounce */
    }
    out->pending_hits++;
    if (out->pending_hits < 2U)
        return false;
    out->active = want;
    out->pending_valid = false;
    out->pending_hits = 0U;
    apply_active_mute(fn, ctx, out);
    return true;
}
