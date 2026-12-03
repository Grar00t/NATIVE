/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>

NiyahStatus niyah_audio_frame_count(size_t samples, const niyah_frame_config_t *config,
                                   size_t *frames)
{
    if (!frames) return NIYAH_ERR_INVALID_ARGUMENT;
    *frames = 0;
    if (!config || !config->window_samples || !config->hop_samples ||
        (config->padding != NIYAH_FRAME_DROP && config->padding != NIYAH_FRAME_ZERO &&
         config->padding != NIYAH_FRAME_REFLECT)) return NIYAH_ERR_INVALID_ARGUMENT;
    if (samples > SIZE_MAX / sizeof(float) || config->window_samples > SIZE_MAX / sizeof(float))
        return NIYAH_ERR_OVERFLOW;

    size_t required = config->padding == NIYAH_FRAME_DROP ? config->window_samples : 1;
    if (samples >= required) *frames = 1 + (samples - required) / config->hop_samples;
    return NIYAH_OK;
}

static float padded_sample(const float *mono, size_t count, size_t position,
                           niyah_frame_padding_t padding)
{
    if (position < count) return mono[position];
    if (padding == NIYAH_FRAME_ZERO) return 0.0f;
    if (count == 1) return mono[0];

    /* Odd spans run backwards. Using the half-period avoids doubling it. */
    size_t span = count - 1;
    size_t offset = position % span;
    if ((position / span) % 2) offset = span - offset;
    return mono[offset];
}

NiyahStatus niyah_audio_frame_extract(const float *mono, size_t samples,
                                     const niyah_frame_config_t *config, size_t index,
                                     const float *weights, float *frame, size_t capacity)
{
    size_t frames = 0;
    NiyahStatus status = niyah_audio_frame_count(samples, config, &frames);
    if (status != NIYAH_OK) return status;
    if (!mono || !frame || index >= frames) return NIYAH_ERR_INVALID_ARGUMENT;
    if (capacity < config->window_samples) return NIYAH_ERR_BUFFER_TOO_SMALL;
    size_t start = index * config->hop_samples;
    if (start > SIZE_MAX - (config->window_samples - 1)) return NIYAH_ERR_OVERFLOW;
    for (size_t i = 0; i < config->window_samples; ++i) {
        float sample = padded_sample(mono, samples, start + i, config->padding);
        float weight = weights ? weights[i] : 1.0f;
        if (!isfinite(sample) || !isfinite(weight)) return NIYAH_ERR_INVALID_ARGUMENT;
        double value = (double)sample * weight;
        if (fabs(value) > FLT_MAX) return NIYAH_ERR_OVERFLOW;
        frame[i] = (float)value;
    }
    return NIYAH_OK;
}

static NiyahStatus normalize_band(const float *row, size_t count, const float *global_mean,
                                  const float *global_variance, double variance_floor,
                                  float *output)
{
    if (global_mean && (!isfinite(*global_mean) || !isfinite(*global_variance) ||
                        *global_variance < 0)) return NIYAH_ERR_INVALID_ARGUMENT;
    if (!count) return NIYAH_OK;

    /* Welford accumulation keeps variance stable for bands with a large offset. */
    double mean = 0.0, m2 = 0.0;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(row[i])) return NIYAH_ERR_INVALID_ARGUMENT;
        double delta = (double)row[i] - mean;
        mean += delta / (double)(i + 1);
        m2 += delta * ((double)row[i] - mean);
    }
    double variance = m2 / (double)count;
    if (count < 2 || variance < variance_floor) {
        variance = 1.0;
        if (global_mean) {
            mean = *global_mean;
            variance = fmax((double)*global_variance, variance_floor);
        }
    }
    double scale = sqrt(variance);
    for (size_t i = 0; i < count; ++i) {
        double value = ((double)row[i] - mean) / scale;
        if (!isfinite(value) || fabs(value) > FLT_MAX) return NIYAH_ERR_OVERFLOW;
        output[i] = (float)value;
    }
    return NIYAH_OK;
}

NiyahStatus niyah_audio_cmvn(const float *features, size_t bands, size_t frames,
                            size_t valid_frames, const float *global_mean,
                            const float *global_variance, double variance_floor, float **out)
{
    if (!out) return NIYAH_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (!bands || !frames || valid_frames > frames || (!features && valid_frames) ||
        (global_mean == NULL) != (global_variance == NULL) ||
        !isfinite(variance_floor) || variance_floor <= 0) return NIYAH_ERR_INVALID_ARGUMENT;
    if (bands > SIZE_MAX / sizeof(float) / frames) return NIYAH_ERR_OVERFLOW;
    float *normalized = calloc(bands * frames, sizeof(*normalized));
    if (!normalized) return NIYAH_ERR_OUT_OF_MEMORY;
    for (size_t b = 0; b < bands; ++b) {
        size_t offset = b * frames;
        NiyahStatus status = normalize_band(features ? features + offset : NULL, valid_frames,
                                           global_mean ? global_mean + b : NULL,
                                           global_variance ? global_variance + b : NULL,
                                           variance_floor, normalized + offset);
        if (status != NIYAH_OK) {
            free(normalized);
            return status;
        }
    }
    *out = normalized;
    return NIYAH_OK;
}
