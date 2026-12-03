/* SPDX-License-Identifier: MIT */
#ifndef NIYAH_ENCODER_H
#define NIYAH_ENCODER_H

#include "niyah/audio_config.h"
#include "niyah/status.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NIYAH_ENCODER_ABI_VERSION = 1,
    NIYAH_ENCODER_STATE_WIDTH = 1280,
    NIYAH_ENCODER_GROUP = 5,
    NIYAH_ENCODER_ADAPTER_INPUT = NIYAH_ENCODER_GROUP * NIYAH_ENCODER_STATE_WIDTH,
    NIYAH_ENCODER_ADAPTER_HIDDEN = 2048,
    NIYAH_ENCODER_ADAPTER_OUTPUT = 4096,
    NIYAH_ENCODER_OUTPUT_WIDTH = 512,
    NIYAH_ENCODER_MAX_STATES = NIYAH_AUDIO_MAX_FRAMES / 2,
    NIYAH_ENCODER_MAX_STEPS = NIYAH_ENCODER_MAX_STATES / NIYAH_ENCODER_GROUP
};

typedef enum {
    NIYAH_ENCODER_CPU = 0,
    NIYAH_ENCODER_CUDA = 1
} niyah_encoder_device_t;

typedef struct {
    unsigned abi_version;
    niyah_encoder_device_t device;
    /* Optional local paths for a future weighted backend. The stub borrows
     * these strings until free and never opens or deserializes either file. */
    const char *whisper_model_path;
    const char *adapter_weights_path;
} niyah_encoder_config_t;

typedef struct {
    const float *data;
    size_t mel_bins, frames, elements;
    /* Actual 16 kHz samples after truncation, before right padding. */
    size_t valid_samples;
} niyah_encoder_input_t;

typedef struct niyah_encoder_t niyah_encoder_t;
typedef NiyahStatus (*niyah_encoder_process_fn)(
    const niyah_encoder_t *, const niyah_encoder_input_t *,
    float *output, size_t output_floats, size_t *n_steps);

/* Handle fields are read-only. Independent calls use disjoint caller buffers. */
struct niyah_encoder_t {
    niyah_encoder_config_t config;
    niyah_encoder_process_fn process;
    void (*cleanup)(niyah_encoder_t *);
};

/* FP32[128][3000], mel-major -> FP16[1,128,3000] -> FP16[T,1280].
 * Concatenate groups of FP16[5,1280]. Each FP32[6400] adapter input passes
 * through Linear(6400,2048), ReLU, Linear(2048,4096), then a separate
 * FP32[4096] -> FP32[512] projection. Output is contiguous [steps][512].
 * This implementation emits positive zeros on the host for both device settings.
 * T = min(1500, max(5, ceil(valid_samples/320))). Steps = floor(T/5). */
NiyahStatus niyah_encoder_steps(size_t valid_samples, size_t *n_steps);
NiyahStatus niyah_encoder_init(const niyah_encoder_config_t *config, niyah_encoder_t **out);

/* All input values must be finite. Capacities count floats. Data, output and
 * n_steps must be disjoint. On failure *n_steps is zero and output is intact.
 * Surplus output capacity is preserved. Use niyah_encoder_steps for sizing. */
NiyahStatus niyah_encoder_process(const niyah_encoder_t *encoder,
                                  const niyah_encoder_input_t *input,
                                  float *output, size_t output_floats, size_t *n_steps);
void niyah_encoder_free(niyah_encoder_t *encoder);

#ifdef __cplusplus
}
#endif
#endif
