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
    niyah_wave_close(wave);
    return status;
}

static int test_wave_read(void)
{
    niyah_wave_t *wave = niyah_wave_open(FIXTURE("sine_440hz.wav"));
    float buf[317];
    size_t total = 0;
    int got, status = EXIT_FAILURE;
    REQUIRE(wave && niyah_wave_read(wave, NULL, 0) == 0);
    REQUIRE(niyah_wave_read(NULL, buf, 1) == NIYAH_AUDIO_READ_ERROR);
    REQUIRE(niyah_wave_read(wave, NULL, 1) == NIYAH_AUDIO_READ_ERROR);
    REQUIRE(niyah_wave_read(wave, buf, SIZE_MAX) == NIYAH_AUDIO_READ_ERROR);
    while ((got = niyah_wave_read(wave, buf, 317)) > 0) {
        REQUIRE((size_t)got == (16000 - total < 317 ? 16000 - total : 317));
        for (int j = 0; j < got; ++j) {
            double expected = lround(16000.0 * sin(2.0 * acos(-1.0) * 440.0 * (total+j) / 16000));
            REQUIRE(fabs(32768.0 * buf[j] - expected) <= 1.0);
        }
        total += (size_t)got;
    }
    REQUIRE(got == 0 && total == 16000 && niyah_wave_read(wave, buf, 1) == 0);
    status = EXIT_SUCCESS;
fail:
    niyah_wave_close(wave);
    return status;
}

static int test_wave_close(void)
{
    niyah_wave_t *a = NULL, *b = NULL;
    float x[2], y[2];
    int status = EXIT_FAILURE;
    niyah_wave_close(NULL);
    b = niyah_wave_open(FIXTURE("sine_440hz.wav"));
    REQUIRE(b && niyah_wave_read(b, x, 1) == 1);
    for (unsigned i = 0; i < 64; ++i) {
        a = niyah_wave_open(FIXTURE("sine_440hz.wav"));
        REQUIRE(a && niyah_wave_read(a, y, 2) == 2 && x[0] == y[0]);
        niyah_wave_close(a);
        a = NULL;
        REQUIRE(niyah_wave_open_ex(FIXTURE("truncated.wav"), &a) == NIYAH_ERR_CORRUPT_DATA && !a);
    }
    REQUIRE(niyah_wave_read(b, x, 1) == 1 && x[0] == y[1]);
    status = EXIT_SUCCESS;
fail:
    niyah_wave_close(a);
    niyah_wave_close(b);
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !argv || !argv[1]) return EXIT_FAILURE;
    if (!strcmp(argv[1], "wave_read")) return test_wave_read();
    if (!strcmp(argv[1], "wave_close")) return test_wave_close();
    if (!strcmp(argv[1], "wave_open")) return test_wave_open();
    return EXIT_FAILURE;
}
