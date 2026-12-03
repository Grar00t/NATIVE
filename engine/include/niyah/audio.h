/* SPDX-License-Identifier: MIT */
#ifndef NIYAH_AUDIO_H
#define NIYAH_AUDIO_H

#include "niyah/audio_config.h"
#include "niyah/status.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fields are read-only to callers. Each handle owns its stream. */
typedef struct niyah_wave {
    uint32_t sample_rate;
    uint16_t channels, bits_per_sample;
    uint32_t sample_count;
    double duration_seconds;
    FILE *stream;
    uint32_t remaining;
} niyah_wave_t;

/* PCM16 little-endian mono. The extended form distinguishes corrupt input,
 * unsupported formats, allocation failure and I/O errors. */
niyah_wave_t *niyah_wave_open(const char *path);
NiyahStatus niyah_wave_open_ex(const char *path, niyah_wave_t **out);

#ifdef __cplusplus
}
#endif
#endif
