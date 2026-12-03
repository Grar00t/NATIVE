/* SPDX-License-Identifier: MIT */
#include "niyah/encoder.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); goto fail; } } while (0)
enum { MEL_COUNT = NIYAH_AUDIO_NUM_MEL_BINS * NIYAH_AUDIO_MAX_FRAMES };
typedef struct {
    niyah_encoder_t *encoder;
    niyah_encoder_input_t input;
    float *mel, *output;
    size_t capacity;
} Fixture;

static void destroy(Fixture *f)
{
    if (!f) return;
    niyah_encoder_free(f->encoder);
    free(f->mel);
    free(f->output);
}

static int fixture(Fixture *f, size_t samples, niyah_encoder_device_t device)
{
    niyah_encoder_config_t config = {NIYAH_ENCODER_ABI_VERSION, device, NULL, NULL};
    size_t steps;
    if (!f || niyah_encoder_steps(samples, &steps) != NIYAH_OK) return 0;
    f->capacity = steps * NIYAH_ENCODER_OUTPUT_WIDTH;
    f->mel = malloc(MEL_COUNT * sizeof(float));
    f->output = malloc((f->capacity + 2) * sizeof(float));
    if (!f->mel || !f->output || niyah_encoder_init(&config, &f->encoder) != NIYAH_OK) return 0;
    for (size_t i = 0; i < MEL_COUNT; ++i) f->mel[i] = -1.5f;
    for (size_t i = 0; i < f->capacity + 2; ++i) f->output[i] = 91.0f;
    f->input = (niyah_encoder_input_t){f->mel, 128, 3000, MEL_COUNT, samples};
    return 1;
}

static int shapes(void)
{
    const size_t samples[] = {0, 1, 1600, 2880, 2881, 16000, 480000};
    const size_t expected[] = {1, 1, 1, 1, 2, 10, 300};
    size_t steps = 0;
    Fixture f = {0};
    int rc = EXIT_FAILURE;
    for (size_t i = 0; i < sizeof(samples)/sizeof(samples[0]); ++i) {
        CHECK(niyah_encoder_steps(samples[i], &steps) == NIYAH_OK && steps == expected[i]);
        CHECK(fixture(&f, samples[i], i % 2 ? NIYAH_ENCODER_CPU : NIYAH_ENCODER_CUDA));
        f.mel[0] = (float)i;
        CHECK(f.encoder->process(f.encoder, &f.input, f.output+1, f.capacity+1, &steps) == NIYAH_OK);
        CHECK(steps == expected[i] && f.output[0] == 91 && f.output[f.capacity+1] == 91);
        for (size_t k = 1; k <= f.capacity; ++k) CHECK(f.output[k] == 0 && !signbit(f.output[k]));
        destroy(&f);
        f = (Fixture){0};
    }
    CHECK(niyah_encoder_steps(480001, &steps) == NIYAH_ERR_INVALID_ARGUMENT && steps == 0);
    CHECK(niyah_encoder_steps(SIZE_MAX, &steps) == NIYAH_ERR_INVALID_ARGUMENT);
    rc = EXIT_SUCCESS;
fail:
    destroy(&f);
    return rc;
}

static int bounds(void)
{
    Fixture f = {0};
    size_t steps = 99;
    int rc = EXIT_FAILURE;
    CHECK(fixture(&f, 16000, NIYAH_ENCODER_CPU));
    CHECK(niyah_encoder_process(f.encoder,&f.input,f.output+1,f.capacity-1,&steps) == NIYAH_ERR_BUFFER_TOO_SMALL);
    CHECK(steps == 0);
    --f.input.elements;
    CHECK(niyah_encoder_process(f.encoder,&f.input,f.output+1,f.capacity,&steps) == NIYAH_ERR_BUFFER_TOO_SMALL);
    ++f.input.elements;
    f.input.mel_bins = SIZE_MAX;
    CHECK(niyah_encoder_process(f.encoder,&f.input,f.output+1,f.capacity,&steps) == NIYAH_ERR_INVALID_CONFIG);
    f.input.mel_bins = 128;
    --f.input.frames;
    CHECK(niyah_encoder_process(f.encoder,&f.input,f.output+1,f.capacity,&steps) == NIYAH_ERR_INVALID_CONFIG);
    ++f.input.frames;
    f.mel[MEL_COUNT-1] = NAN;
    CHECK(niyah_encoder_process(f.encoder,&f.input,f.output+1,f.capacity,&steps) == NIYAH_ERR_INVALID_ARGUMENT);
    CHECK(!steps && niyah_encoder_process(NULL,&f.input,f.output+1,f.capacity,&steps) == NIYAH_ERR_INVALID_ARGUMENT);
    CHECK(niyah_encoder_process(f.encoder,NULL,f.output+1,f.capacity,&steps) == NIYAH_ERR_INVALID_ARGUMENT);
    CHECK(niyah_encoder_process(f.encoder,&f.input,NULL,f.capacity,&steps) == NIYAH_ERR_INVALID_ARGUMENT);
    CHECK(niyah_encoder_process(f.encoder,&f.input,f.output,f.capacity,NULL) == NIYAH_ERR_INVALID_ARGUMENT);
    for (size_t i = 0; i < f.capacity+2; ++i) CHECK(f.output[i] == 91);
    rc = EXIT_SUCCESS;
fail:
    destroy(&f);
    return rc;
}

static int lifecycle(void)
{
    niyah_encoder_t *e = NULL;
    niyah_encoder_config_t c = {0, NIYAH_ENCODER_CPU, NULL, NULL};
    int rc = EXIT_FAILURE;
    niyah_encoder_free(NULL);
    CHECK(niyah_encoder_init(NULL,&e) == NIYAH_ERR_INVALID_ARGUMENT && !e);
    CHECK(niyah_encoder_init(&c,&e) == NIYAH_ERR_UNSUPPORTED_VERSION && !e);
    c.abi_version = NIYAH_ENCODER_ABI_VERSION;
    c.device = (niyah_encoder_device_t)77;
    CHECK(niyah_encoder_init(&c,&e) == NIYAH_ERR_INVALID_CONFIG && !e);
    c.device = NIYAH_ENCODER_CUDA;
    c.whisper_model_path = "";
    CHECK(niyah_encoder_init(&c,&e) == NIYAH_ERR_INVALID_ARGUMENT && !e);
    c.whisper_model_path = "unused-local-whisper";
    c.adapter_weights_path = "unused-local-adapter";
    CHECK(niyah_encoder_init(&c,&e) == NIYAH_OK && e && e->process && e->cleanup);
    CHECK(e->config.device == c.device && e->config.adapter_weights_path == c.adapter_weights_path);
    rc = EXIT_SUCCESS;
fail:
    niyah_encoder_free(e);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !argv || !argv[1]) return EXIT_FAILURE;
    if (!strcmp(argv[1],"shapes")) return shapes();
    if (!strcmp(argv[1],"bounds")) return bounds();
    if (!strcmp(argv[1],"lifecycle")) return lifecycle();
    return EXIT_FAILURE;
}
