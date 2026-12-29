/* SPDX-License-Identifier: AGPL-3.0-only */
#ifndef NIYAH_TARAB_H
#define NIYAH_TARAB_H

#include "niyah/status.h"
#include "niyah/tarab_core.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct niyah_tarab_ctx {
    tarab_t dsp;
    int initialized;
} niyah_tarab_ctx_t;

NiyahStatus niyah_tarab_init(niyah_tarab_ctx_t *ctx);

NiyahStatus niyah_tarab_process(niyah_tarab_ctx_t *ctx,
                                const float *mono_16k,
                                size_t samples,
                                tarab_event_t *events,
                                size_t max_events,
                                size_t *out_events);

#ifdef __cplusplus
}
#endif

#endif
