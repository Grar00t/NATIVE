/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIXTURE(name) NIYAH_AUDIO_FIXTURES "/" name
#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); goto fail; \
} } while (0)

_Static_assert(NIYAH_AUDIO_WINDOW_SAMPLES == 400 && NIYAH_AUDIO_HOP_SAMPLES == 160,
               "Najdi frame geometry");
_Static_assert(NIYAH_AUDIO_FFT_BINS == 201 && NIYAH_AUDIO_MAX_FRAMES == 3000,
               "Whisper input shape");

static int test_wave_open(void)
{
    niyah_wave_t *wave = NULL;
    int status = EXIT_FAILURE;
    REQUIRE(niyah_wave_open_ex(NULL, &wave) == NIYAH_ERR_INVALID_ARGUMENT && !wave);
    REQUIRE(!niyah_wave_open("") && !niyah_wave_open(FIXTURE("missing.wav")));
    REQUIRE(niyah_wave_open_ex(FIXTURE("silence.wav"), NULL) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_wave_open_ex(FIXTURE("truncated.wav"), &wave) == NIYAH_ERR_CORRUPT_DATA && !wave);
    REQUIRE(niyah_wave_open_ex(FIXTURE("stereo_44k.wav"), &wave) == NIYAH_ERR_INVALID_CONFIG && !wave);
    wave = niyah_wave_open(FIXTURE("sine_440hz.wav"));
    REQUIRE(wave && wave->sample_rate == 16000 && wave->channels == 1);
    REQUIRE(wave->bits_per_sample == 16 && wave->sample_count == 16000);
    REQUIRE(fabs(wave->duration_seconds - 1.0) < 1e-12);
    status = EXIT_SUCCESS;
fail:
    if (wave) { fclose(wave->stream); free(wave); }
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !argv || !argv[1]) return EXIT_FAILURE;
    if (!strcmp(argv[1], "wave_open")) return test_wave_open();
    return EXIT_FAILURE;
}
