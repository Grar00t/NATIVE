/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 0; } } while (0)

static int framing(void)
{
    const float pcm[] = {1, 2, 3};
    const float weights[] = {1, .5f, 2, 1, 1, 1, 1};
    const float reflected[] = {3, 1, 2, 2, 3, 2, 1};
    niyah_frame_config_t cfg = {7, 2, NIYAH_FRAME_DROP};
    float out[7];
    size_t count = 99;

    REQUIRE(niyah_audio_frame_count(3, &cfg, &count) == NIYAH_OK && count == 0);
    cfg.window_samples = 2;
    REQUIRE(niyah_audio_frame_count(4, &cfg, &count) == NIYAH_OK && count == 2);
    REQUIRE(niyah_audio_frame_extract(pcm, 3, &cfg, 0, NULL, out, 7) == NIYAH_OK);
    REQUIRE(out[0] == 1 && out[1] == 2);
    REQUIRE(niyah_audio_frame_extract(pcm, 3, &cfg, 1, NULL, out, 7) == NIYAH_ERR_INVALID_ARGUMENT);
    cfg.window_samples = 7;
    cfg.padding = NIYAH_FRAME_ZERO;
    REQUIRE(niyah_audio_frame_count(3, &cfg, &count) == NIYAH_OK && count == 2);
    REQUIRE(niyah_audio_frame_extract(pcm, 3, &cfg, 1, NULL, out, 7) == NIYAH_OK);
    REQUIRE(out[0] == 3);
    for (size_t i = 1; i < 7; ++i) REQUIRE(out[i] == 0);
    cfg.padding = NIYAH_FRAME_REFLECT;
    REQUIRE(niyah_audio_frame_extract(pcm, 3, &cfg, 1, weights, out, 7) == NIYAH_OK);
    for (size_t i = 0; i < 7; ++i) REQUIRE(out[i] == reflected[i]);
    REQUIRE(niyah_audio_frame_extract(pcm + 1, 1, &cfg, 0, NULL, out, 7) == NIYAH_OK);
    for (size_t i = 0; i < 7; ++i) REQUIRE(out[i] == 2);
    REQUIRE(niyah_audio_frame_count(0, &cfg, &count) == NIYAH_OK && count == 0);
    REQUIRE(niyah_audio_frame_extract(pcm, 3, &cfg, 0, NULL, out, 6) == NIYAH_ERR_BUFFER_TOO_SMALL);
    cfg.hop_samples = 0;
    REQUIRE(niyah_audio_frame_count(3, &cfg, &count) == NIYAH_ERR_INVALID_ARGUMENT && count == 0);
    cfg.hop_samples = 1;
    cfg.window_samples = 1;
    const float bad = NAN, huge = FLT_MAX;
    REQUIRE(niyah_audio_frame_extract(&bad, 1, &cfg, 0, NULL, out, 7) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_audio_frame_extract(&huge, 1, &cfg, 0, &huge, out, 7) == NIYAH_ERR_OVERFLOW);
    return 1;
}

static int cmvn(void)
{
    /* The last position of each band is padding and must never be read. */
    const float data[] = {1, 3, NAN, 4, 4, NAN};
    const float mean[] = {20, 2}, variance[] = {9, 4};
    const float bad_variance[] = {9, -1};
    float *out = NULL;
    REQUIRE(niyah_audio_cmvn(data, 2, 3, 2, mean, variance, 1e-8, &out) == NIYAH_OK);
    REQUIRE(out[0] == -1 && out[1] == 1 && out[2] == 0);
    REQUIRE(out[3] == 1 && out[4] == 1 && out[5] == 0);
    free(out);
    REQUIRE(niyah_audio_cmvn(data, 2, 3, 2, NULL, NULL, 1e-8, &out) == NIYAH_OK);
    REQUIRE(out[3] == 0 && out[4] == 0);
    free(out);
    REQUIRE(niyah_audio_cmvn(data + 3, 1, 3, 1, mean + 1, variance + 1, 1e-8, &out) == NIYAH_OK);
    REQUIRE(out[0] == 1 && out[1] == 0 && out[2] == 0);
    free(out);
    REQUIRE(niyah_audio_cmvn(NULL, 2, 3, 0, NULL, NULL, 1e-8, &out) == NIYAH_OK);
    for (size_t i = 0; i < 6; ++i) REQUIRE(out[i] == 0);
    free(out);
    out = NULL;
    REQUIRE(niyah_audio_cmvn(data, 2, 3, 2, mean, NULL, 1e-8, &out) == NIYAH_ERR_INVALID_ARGUMENT && !out);
    REQUIRE(niyah_audio_cmvn(data, 2, 3, 2, mean, bad_variance, 1e-8, &out) == NIYAH_ERR_INVALID_ARGUMENT && !out);
    REQUIRE(niyah_audio_cmvn(data, 2, 3, 3, NULL, NULL, 1e-8, &out) == NIYAH_ERR_INVALID_ARGUMENT && !out);
    REQUIRE(niyah_audio_cmvn(data, 2, 3, 2, NULL, NULL, 0, &out) == NIYAH_ERR_INVALID_ARGUMENT && !out);
    REQUIRE(niyah_audio_cmvn(data, SIZE_MAX, 3, 2, NULL, NULL, 1e-8, &out) == NIYAH_ERR_OVERFLOW && !out);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "framing_modes") == 0) return framing() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && strcmp(argv[1], "cmvn") == 0) return cmvn() ? EXIT_SUCCESS : EXIT_FAILURE;
    return EXIT_FAILURE;
}
