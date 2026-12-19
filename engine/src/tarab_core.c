#include "niyah/tarab_core.h"

/* 2nd-order Butterworth @16 kHz, coefficients from scipy.signal.butter (LP 150 Hz, HP 2500 Hz), cascaded x2. */
static void bq_set(tarab_biquad_t *q, float b0, float b1, float b2, float a1, float a2) {
    q->b0 = b0; q->b1 = b1; q->b2 = b2; q->a1 = a1; q->a2 = a2; q->z1 = q->z2 = 0.f;
}

static inline float bq_run(tarab_biquad_t *q, float x) {
    float y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return y;
}

void tarab_init(tarab_t *s) {
    uint8_t *p = (uint8_t *)s;
    for (size_t i = 0; i < sizeof *s; i++) p[i] = 0;
    /* LP 150 Hz @16k */
    bq_set(&s->lo1, 0.0008325f, 0.0016651f, 0.0008325f, -1.9167412f, 0.9200714f);
    bq_set(&s->lo2, 0.0008325f, 0.0016651f, 0.0008325f, -1.9167412f, 0.9200714f);
    /* HP 2500 Hz @16k */
    bq_set(&s->hi1, 0.4898083f, -0.9796166f, 0.4898083f, -0.6997380f, 0.2594952f);
    bq_set(&s->hi2, 0.4898083f, -0.9796166f, 0.4898083f, -0.6997380f, 0.2594952f);
    s->floor_lo = s->floor_hi = 1e-4f;
    s->armed_lo = s->armed_hi = 1;
}

static inline float fabs_f(float v) { return v < 0.f ? -v : v; }

size_t tarab_process(tarab_t *s, const float *x, size_t n, tarab_event_t *ev, size_t max_ev) {
    const float atk = 0.05f, rel = 0.002f;     /* env follower coeffs */
    const uint32_t refr = (uint32_t)(0.090f * TARAB_SR); /* 90 ms refractory */
    size_t ne = 0;
    for (size_t i = 0; i < n; i++, s->t++) {
        float v = x[i];
        float lo = bq_run(&s->lo2, bq_run(&s->lo1, v));
        float hi = bq_run(&s->hi2, bq_run(&s->hi1, v));
        float al = fabs_f(lo), ah = fabs_f(hi);
        s->env_lo += (al > s->env_lo ? atk : rel) * (al - s->env_lo);
        s->env_hi += (ah > s->env_hi ? atk : rel) * (ah - s->env_hi);
        /* slow floor: follows envelope downward fast, upward very slowly */
        s->floor_lo += (s->env_lo < s->floor_lo ? 0.01f : 0.00002f) * (s->env_lo - s->floor_lo);
        s->floor_hi += (s->env_hi < s->floor_hi ? 0.01f : 0.00002f) * (s->env_hi - s->floor_hi);
        if (s->t < (uint64_t)(0.25f * TARAB_SR)) { s->prev_lo = s->env_lo; s->prev_hi = s->env_hi; continue; } /* filter warm-up */
        if (s->hold_lo) s->hold_lo--;
        if (s->hold_hi) s->hold_hi--;
        /* re-arm after envelope dips below half its peak since the trigger
         * (or near the floor): sustained tone fires once, roll re-arms */
        if (!s->armed_lo) {
            if (s->env_lo > s->peak_lo) s->peak_lo = s->env_lo;
            if (s->env_lo < 0.5f * s->peak_lo ||
                s->env_lo < 2.f * s->floor_lo + 0.005f) s->armed_lo = 1;
        }
        if (!s->armed_hi) {
            if (s->env_hi > s->peak_hi) s->peak_hi = s->env_hi;
            if (s->env_hi < 0.5f * s->peak_hi ||
                s->env_hi < 2.f * s->floor_hi + 0.005f) s->armed_hi = 1;
        }
        /* rising-edge onset: envelope crosses 4x floor + abs min, and is rising */
        int up_lo = s->env_lo > s->prev_lo, up_hi = s->env_hi > s->prev_hi;
        if (s->armed_lo && !s->hold_lo && up_lo && s->env_lo > 4.f * s->floor_lo + 0.01f && s->env_lo > 1.5f * s->env_hi) {
            if (ne < max_ev) { ev[ne].kind = TARAB_DUM; ev[ne].sample = s->t; ev[ne].strength = s->env_lo; ne++; }
            s->hold_lo = refr;
            s->armed_lo = 0;
            s->peak_lo = s->env_lo;
        }
        if (s->armed_hi && !s->hold_hi && up_hi && s->env_hi > 4.f * s->floor_hi + 0.01f && s->env_hi > 0.6f * s->env_lo) {
            if (ne < max_ev) { ev[ne].kind = TARAB_TAK; ev[ne].sample = s->t; ev[ne].strength = s->env_hi; ne++; }
            s->hold_hi = refr;
            s->armed_hi = 0;
            s->peak_hi = s->env_hi;
        }
        s->prev_lo = s->env_lo; s->prev_hi = s->env_hi;
    }
    return ne;
}
