/* SPDX-License-Identifier: MIT */
#include "niyah/encoder.h"

#include <math.h>
#include <stdlib.h>

_Static_assert(NIYAH_AUDIO_WINDOW_SAMPLES == 400 && NIYAH_AUDIO_HOP_SAMPLES == 160,
               "encoder timing depends on the training grid");

NiyahStatus niyah_encoder_steps(size_t valid_samples, size_t *n_steps)
{
    if (!n_steps) return NIYAH_ERR_INVALID_ARGUMENT;
    *n_steps = 0;
    if (valid_samples > NIYAH_AUDIO_MAX_SAMPLES) return NIYAH_ERR_INVALID_ARGUMENT;
    /* Whisper's second convolution halves the frame rate. Stage A retains
     * at least one whole group and drops a final partial group. */
    const size_t stride = 2 * NIYAH_AUDIO_HOP_SAMPLES;
    size_t states = valid_samples / stride + (valid_samples % stride != 0);
    if (states < NIYAH_ENCODER_GROUP) states = NIYAH_ENCODER_GROUP;
    *n_steps = states / NIYAH_ENCODER_GROUP;
    return NIYAH_OK;
}

static NiyahStatus stub_process(const niyah_encoder_t *encoder, const niyah_encoder_input_t *input,
                                float *output, size_t output_floats, size_t *n_steps)
{
    size_t steps;
    if (!n_steps) return NIYAH_ERR_INVALID_ARGUMENT;
    *n_steps = 0;
    if (!encoder || !input || !input->data || !output) return NIYAH_ERR_INVALID_ARGUMENT;
    if (input->mel_bins != NIYAH_AUDIO_NUM_MEL_BINS || input->frames != NIYAH_AUDIO_MAX_FRAMES)
        return NIYAH_ERR_INVALID_CONFIG;
    const size_t elements = input->mel_bins * input->frames;
    if (input->elements < elements) return NIYAH_ERR_BUFFER_TOO_SMALL;
    NiyahStatus status = niyah_encoder_steps(input->valid_samples, &steps);
    if (status != NIYAH_OK) return status;
    if (steps > output_floats / NIYAH_ENCODER_OUTPUT_WIDTH) return NIYAH_ERR_BUFFER_TOO_SMALL;
    for (size_t i = 0; i < elements; ++i)
        if (!isfinite(input->data[i])) return NIYAH_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < steps * NIYAH_ENCODER_OUTPUT_WIDTH; ++i) output[i] = 0.0f;
    *n_steps = steps;
    return NIYAH_OK;
}

static void stub_free(niyah_encoder_t *encoder)
{
    free(encoder);
}

NiyahStatus niyah_encoder_init(const niyah_encoder_config_t *config, niyah_encoder_t **out)
{
    if (!out) return NIYAH_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (!config) return NIYAH_ERR_INVALID_ARGUMENT;
    if (config->abi_version != NIYAH_ENCODER_ABI_VERSION) return NIYAH_ERR_UNSUPPORTED_VERSION;
    if (config->device != NIYAH_ENCODER_CPU && config->device != NIYAH_ENCODER_CUDA)
        return NIYAH_ERR_INVALID_CONFIG;
    if ((config->whisper_model_path && !*config->whisper_model_path) ||
        (config->adapter_weights_path && !*config->adapter_weights_path))
        return NIYAH_ERR_INVALID_ARGUMENT;
    niyah_encoder_t *encoder = malloc(sizeof(*encoder));
    if (!encoder) return NIYAH_ERR_OUT_OF_MEMORY;
    encoder->config = *config;
    encoder->process = stub_process;
    encoder->cleanup = stub_free;
    *out = encoder;
    return NIYAH_OK;
}

NiyahStatus niyah_encoder_process(const niyah_encoder_t *encoder, const niyah_encoder_input_t *input,
                                  float *output, size_t output_floats, size_t *n_steps)
{
    if (!n_steps) return NIYAH_ERR_INVALID_ARGUMENT;
    *n_steps = 0;
    if (!encoder || !encoder->process || !input || !output) return NIYAH_ERR_INVALID_ARGUMENT;
    return encoder->process(encoder, input, output, output_floats, n_steps);
}

void niyah_encoder_free(niyah_encoder_t *encoder)
{
    if (encoder && encoder->cleanup) encoder->cleanup(encoder);
}
