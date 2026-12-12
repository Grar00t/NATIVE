#ifndef NIYAH_SAMPLER_H
#define NIYAH_SAMPLER_H

#include "niyah/niyah.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Upper bound for top_k. The selection heap lives on the stack. */
#define NIYAH_SAMPLER_TOP_K_MAX 256U

typedef struct NiyahSamplerConfig {
    /* 0.0f selects greedy argmax. Values > 0 enable seeded categorical sampling. */
    float temperature;
    uint64_t seed;
    /* 0 disables top-k. Otherwise only logits >= the top_k-th largest logit
     * receive probability mass (ties at the boundary are all kept).
     * Must not exceed NIYAH_SAMPLER_TOP_K_MAX. No effect when greedy. */
    uint32_t top_k;
} NiyahSamplerConfig;

typedef struct NiyahSampler {
    NiyahSamplerConfig config;
    uint64_t state;
} NiyahSampler;

NiyahStatus niyah_sampler_init(NiyahSampler *sampler,
                               const NiyahSamplerConfig *config);

/* Caller-owned scratch must not overlap logits. No allocation occurs. */
NiyahStatus niyah_sampler_sample_with_history(
    NiyahSampler *sampler, const float *logits, size_t vocab_size,
    const uint32_t *history, size_t history_count, float penalty,
    float *scratch, size_t scratch_count, uint32_t *out_token);

NiyahStatus niyah_sampler_sample(NiyahSampler *sampler,
                                 const float *logits,
                                 size_t vocab_size,
                                 uint32_t *out_token);

#ifdef __cplusplus
}
#endif

#endif
