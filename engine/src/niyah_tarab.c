/* SPDX-License-Identifier: AGPL-3.0-only */
#include "niyah/niyah_tarab.h"

#include <math.h>

NiyahStatus niyah_tarab_init(niyah_tarab_ctx_t *ctx)
{
    if (!ctx) return NIYAH_ERR_INVALID_ARGUMENT;
    tarab_init(&ctx->dsp);
    ctx->initialized = 1;
    return NIYAH_OK;
}

NiyahStatus niyah_tarab_process(niyah_tarab_ctx_t *ctx,
                                const float *mono_16k,
                                size_t samples,
                                tarab_event_t *events,
                                size_t max_events,
                                size_t *out_events)
{
    if (!ctx || !ctx->initialized || !out_events) return NIYAH_ERR_INVALID_ARGUMENT;
    *out_events = 0;

    if (samples > 0 && !mono_16k) return NIYAH_ERR_INVALID_ARGUMENT;
    if (max_events > 0 && !events) return NIYAH_ERR_INVALID_ARGUMENT;
    if (samples > 0 && max_events == 0) return NIYAH_ERR_BUFFER_TOO_SMALL;

    for (size_t i = 0; i < samples; ++i) {
        if (!isfinite(mono_16k[i])) return NIYAH_ERR_INVALID_ARGUMENT;
    }

    if (samples == 0) return NIYAH_OK;

    *out_events = tarab_process(&ctx->dsp, mono_16k, samples, events, max_events);
    return NIYAH_OK;
}
