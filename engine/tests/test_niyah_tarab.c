#include "niyah/niyah_tarab.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void)
{
    niyah_tarab_ctx_t ctx;
    tarab_event_t ev[8];
    size_t out_ev = 999;

    assert(niyah_tarab_init(NULL) == NIYAH_ERR_INVALID_ARGUMENT);
    assert(niyah_tarab_init(&ctx) == NIYAH_OK);

    float samples[1600] = {0.0f};
    assert(niyah_tarab_process(NULL, samples, 1600, ev, 8, &out_ev) == NIYAH_ERR_INVALID_ARGUMENT);
    assert(niyah_tarab_process(&ctx, samples, 1600, ev, 8, NULL) == NIYAH_ERR_INVALID_ARGUMENT);
    assert(niyah_tarab_process(&ctx, NULL, 1600, ev, 8, &out_ev) == NIYAH_ERR_INVALID_ARGUMENT);
    assert(out_ev == 0);
    assert(niyah_tarab_process(&ctx, samples, 1600, NULL, 8, &out_ev) == NIYAH_ERR_INVALID_ARGUMENT);
    assert(niyah_tarab_process(&ctx, samples, 1600, ev, 0, &out_ev) == NIYAH_ERR_BUFFER_TOO_SMALL);
    assert(niyah_tarab_process(&ctx, samples, 0, ev, 8, &out_ev) == NIYAH_OK);
    assert(out_ev == 0);

    samples[10] = NAN;
    assert(niyah_tarab_process(&ctx, samples, 1600, ev, 8, &out_ev) == NIYAH_ERR_INVALID_ARGUMENT);

    samples[10] = 0.0f;
    assert(niyah_tarab_process(&ctx, samples, 1600, ev, 8, &out_ev) == NIYAH_OK);

    printf("niyah_tarab unit checks passed\n");
    return 0;
}
