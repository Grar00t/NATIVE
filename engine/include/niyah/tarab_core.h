/* tarab_core.h - Khaleeji dum/tak onset splitter. Pure DSP: no malloc, no I/O, no libc calls
 * except none (only <stdint.h>/<stddef.h>). Feed 16 kHz mono float32 blocks. */
#ifndef TARAB_CORE_H
#define TARAB_CORE_H
#include <stdint.h>
#include <stddef.h>

#define TARAB_SR 16000.0f

typedef enum { TARAB_NONE = 0, TARAB_DUM = 1, TARAB_TAK = 2 } tarab_hit_t;

typedef struct { float b0, b1, b2, a1, a2, z1, z2; } tarab_biquad_t;

typedef struct {
    tarab_biquad_t lo1, lo2;   /* 4th-order LP ~150 Hz  -> "dum" (bass drum) */
    tarab_biquad_t hi1, hi2;   /* 4th-order HP ~2.5 kHz -> "tak" (rim/doumbek edge) */
    float env_lo, env_hi;      /* smoothed energy envelopes */
    float prev_lo, prev_hi;    /* previous envelope for flux */
    float floor_lo, floor_hi;  /* slow noise-floor trackers */
    uint32_t hold_lo, hold_hi; /* refractory counters (samples) */
    uint8_t armed_lo, armed_hi; /* re-arm after envelope dip */
    float peak_lo, peak_hi; /* env peak since last trigger */
    uint64_t t;                /* absolute sample counter */
} tarab_t;

typedef struct { tarab_hit_t kind; uint64_t sample; float strength; } tarab_event_t;

void tarab_init(tarab_t *s);
/* Process n samples; write up to max_ev events; returns events written. */
size_t tarab_process(tarab_t *s, const float *x, size_t n, tarab_event_t *ev, size_t max_ev);

#endif
