/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"

#include <errno.h>
#include <float.h>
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

static int test_resample(void)
{
    const float ramp[] = {0, 4}, expected[] = {0, 1, 3, 4};
    const float alternating[] = {1, -1, 1, -1};
    float *src = NULL, *dst = NULL;
    size_t n = 0;
    double input_power = 0, output_power = 0;
    int status = EXIT_FAILURE;
    REQUIRE(niyah_resample_count(5, 2, 1, &n) == NIYAH_OK && n == 2);
    REQUIRE(niyah_resample_count(7, 2, 1, &n) == NIYAH_OK && n == 4);
    REQUIRE(niyah_resample_count(SIZE_MAX, 1, 2, &n) == NIYAH_ERR_OVERFLOW);
    REQUIRE(!niyah_resample_linear(NULL, 1, 2, 2) && !niyah_resample_linear(ramp, 0, 1, 2));
    dst = niyah_resample_linear(ramp, 1, 2, 2);
    REQUIRE(dst && !memcmp(dst, expected, sizeof(expected)));
    free(dst);
    dst = niyah_resample_linear(alternating, 2, 1, 4);
    REQUIRE(dst && dst[0] == 0 && dst[1] == 0);
    free(dst);
    dst = NULL;
    src = malloc(44100 * sizeof(*src));
    REQUIRE(src);
    for (size_t i = 0; i < 44100; ++i) {
        src[i] = (float)sin(2.0 * acos(-1.0) * 440.0 * i / 44100.0);
        input_power += (double)src[i] * src[i];
    }
    REQUIRE(niyah_resample_count(44100, 44100, 16000, &n) == NIYAH_OK && n == 16000);
    dst = niyah_resample_linear(src, 44100, 16000, 44100);
    REQUIRE(dst);
    for (size_t i = 0; i < n; ++i) output_power += (double)dst[i] * dst[i];
    double relative_error = fabs((output_power / n) / (input_power / 44100) - 1.0);
    printf("440 Hz 44100->16000 mean-square relative error %.8f\n", relative_error);
    REQUIRE(relative_error < 0.001);
    free(dst);
    dst = niyah_resample_linear(src, 44100, 44100, 44100);
    REQUIRE(dst && !memcmp(src, dst, 44100 * sizeof(*src)));
    status = EXIT_SUCCESS;
fail:
    free(dst);
    free(src);
    return status;
}

static int test_hann(void)
{
    float *w = NULL, *unit = NULL;
    niyah_wave_t *wave = NULL;
    int status = EXIT_FAILURE;
    REQUIRE(!niyah_hann_window(0) && !niyah_hann_window(SIZE_MAX));
    w = niyah_hann_window(400);
    unit = niyah_hann_window(1);
    REQUIRE(w && unit && unit[0] == 0 && w[0] == 0 && w[200] == 1);
    REQUIRE(w[399] > 0 && fabs(w[399] - w[1]) < 1e-9);
    REQUIRE(fabs(w[100] - 0.5f) < 1e-7);
    wave = niyah_wave_open(FIXTURE("silence.wav"));
    REQUIRE(wave && wave->hann_window && !memcmp(w, wave->hann_window, 400 * sizeof(*w)));
    const float *cached = wave->hann_window;
    float sample;
    REQUIRE(niyah_wave_read(wave, &sample, 1) == 1 && wave->hann_window == cached);
    status = EXIT_SUCCESS;
fail:
    niyah_wave_close(wave);
    free(unit);
    free(w);
    return status;
}

static int dft_agrees(const float *input, size_t n)
{
    complex_float *out = NULL;
    int status = EXIT_FAILURE;
    REQUIRE(input && n > 0);
    out = niyah_fft_bluestein(input, n);
    REQUIRE(out);
    for (size_t k = 0; k < n; ++k) {
        double re = 0, im = 0;
        for (size_t j = 0; j < n; ++j) {
            double angle = -2.0 * acos(-1.0) * (double)k * (double)j / (double)n;
            re += input[j] * cos(angle);
            im += input[j] * sin(angle);
        }
        REQUIRE(fabs(re - out[k].real) < 2e-6 + 1e-6*fabs(re));
        REQUIRE(fabs(im - out[k].imag) < 2e-6 + 1e-6*fabs(im));
    }
    status = EXIT_SUCCESS;
fail:
    free(out);
    return status;
}

static int test_fft(void)
{
    const size_t sizes[] = {1, 2, 3, 7, 16, 31, 399, 400, 401};
    float samples[401];
    niyah_wave_t *wave = NULL;
    complex_float *bins = NULL;
    int status = EXIT_FAILURE;
    for (size_t i = 0; i < 401; ++i)
        samples[i] = (float)((int)((i*73U+17U) % 211U) - 105) / 105.0f;
    REQUIRE(!niyah_fft_bluestein(NULL, 400) && !niyah_fft_bluestein(samples, 0));
    REQUIRE(!niyah_fft_bluestein(samples, SIZE_MAX));
    for (size_t i = 0; i < sizeof(sizes)/sizeof(sizes[0]); ++i)
        REQUIRE(dft_agrees(samples, sizes[i]) == EXIT_SUCCESS);
    wave = niyah_wave_open(FIXTURE("sine_440hz.wav"));
    REQUIRE(wave && niyah_wave_read(wave, samples, 400) == 400);
    bins = niyah_fft_bluestein(samples, 400);
    REQUIRE(bins && dft_agrees(samples, 400) == EXIT_SUCCESS);
    size_t peak = 0;
    for (size_t i = 1; i < 201; ++i)
        if (hypot(bins[i].real, bins[i].imag) > hypot(bins[peak].real, bins[peak].imag)) peak = i;
    REQUIRE(peak == 11 && fabs(bins[11].imag + 200.0*16000.0/32768.0) < 0.002);
    samples[3] = NAN;
    REQUIRE(!niyah_fft_bluestein(samples, 400));
    status = EXIT_SUCCESS;
fail:
    niyah_wave_close(wave);
    free(bins);
    return status;
}

static int test_power(void)
{
    complex_float bins[5] = {{3,4}, {-1,2}, {0,-3}, {1,1}, {3,1}};
    float power[4] = {-1,-1,-1,999};
    int status = EXIT_FAILURE;
    niyah_power_spectrum(bins, 4, power);
    REQUIRE(power[0] == 25 && power[1] == 5 && power[2] == 9 && power[3] == 999);
    REQUIRE(niyah_power_spectrum_checked(bins, 5, power, 2) == NIYAH_ERR_BUFFER_TOO_SMALL);
    REQUIRE(niyah_power_spectrum_checked(bins, 5, power, 3) == NIYAH_OK && power[3] == 999);
    power[0] = -6;
    bins[2].real = FLT_MAX;
    REQUIRE(niyah_power_spectrum_checked(bins, 4, power, 3) == NIYAH_ERR_OVERFLOW && power[0] == -6);
    bins[2].real = NAN;
    errno = 0;
    niyah_power_spectrum(bins, 4, power);
    REQUIRE(errno == EDOM && power[0] == -6);
    REQUIRE(niyah_power_spectrum_checked(NULL, 1, power, 1) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_power_spectrum_checked(bins, SIZE_MAX, power, 4) != NIYAH_OK);
    status = EXIT_SUCCESS;
fail:
    return status;
}

static int test_mel(void)
{
    float power[201] = {0}, *bands = NULL;
    int status = EXIT_FAILURE;
    const size_t frequencies[] = {1,11,50,199};
    const size_t first[] = {0,17,70,127};
    /* Independent columns from the released Whisper mel_128 matrix. */
    const double left[] = {0.012373986654,0.007814195938,0.010326550342,0.001114280196};
    const double right[] = {0.030392564833,0.034952357411,0.010409214534,0.0};
    for (size_t i = 0; i < 4; ++i) {
        power[frequencies[i]] = 1.0f;
        bands = niyah_mel_filterbank(power, 400, 16000, 0, 8000, 128);
        REQUIRE(bands);
        for (size_t b = 0; b < 128; ++b) {
            double expected = b == first[i] ? left[i] : (b == first[i]+1 ? right[i] : 0.0);
            REQUIRE(fabs(bands[b]-expected) < 5e-9);
        }
        free(bands);
        bands = NULL;
        power[frequencies[i]] = 0.0f;
    }
    power[0] = power[200] = 1.0f;
    bands = niyah_mel_filterbank(power, 400, 16000, 0, 8000, 128);
    REQUIRE(bands);
    for (size_t i = 0; i < 128; ++i) REQUIRE(bands[i] == 0.0f);
    free(bands);
    bands = NULL;
    power[3] = 1.0f;
    bands = niyah_mel_filterbank(power, 16, 2000, 0, 1000, 3);
    REQUIRE(bands && fabs(bands[0]-0.002) < 1e-9 && fabs(bands[1]-0.002) < 1e-9);
    REQUIRE(fabs((bands[0]+bands[1])*250.0-1.0) < 1e-7 && bands[2] == 0);
    power[3] = -1.0f;
    REQUIRE(!niyah_mel_filterbank(power, 16, 2000, 0, 1000, 3));
    REQUIRE(!niyah_mel_filterbank(NULL, 400, 16000, 0, 8000, 128));
    REQUIRE(!niyah_mel_filterbank(power, 400, 16000, 0, 8001, 128));
    REQUIRE(!niyah_mel_filterbank(power, 400, 16000, NAN, 8000, 128));
    REQUIRE(!niyah_mel_filterbank(power, SIZE_MAX, 16000, 0, 8000, 128));
    REQUIRE(!niyah_mel_filterbank(power, 400, 16000, 0, 8000, SIZE_MAX));
    status = EXIT_SUCCESS;
fail:
    free(bands);
    return status;
}

static int test_log_normalize(void)
{
    float input[] = {100.0f,1.0f,1e-20f,0.0f,1e-2f,1e-5f};
    const float expected[] = {1.5f,1.0f,-0.5f,-0.5f,0.5f,-0.25f};
    float *features = NULL;
    int status = EXIT_FAILURE;
    features = niyah_log_normalize(input, 2, 3);
    REQUIRE(features && features != input);
    for (size_t i = 0; i < 6; ++i) REQUIRE(fabs(features[i]-expected[i]) < 1e-7);
    REQUIRE(input[0] == 100.0f && input[3] == 0.0f);
    free(features);
    memset(input, 0, sizeof(input));
    features = niyah_log_normalize(input, 3, 2);
    REQUIRE(features);
    for (size_t i = 0; i < 6; ++i) REQUIRE(features[i] == -1.5f);
    input[5] = INFINITY;
    REQUIRE(!niyah_log_normalize(input, 3, 2));
    input[5] = -1.0f;
    REQUIRE(!niyah_log_normalize(input, 3, 2));
    REQUIRE(!niyah_log_normalize(NULL, 1, 1) && !niyah_log_normalize(input, 1, 0));
    REQUIRE(!niyah_log_normalize(input, SIZE_MAX, 2));
    status = EXIT_SUCCESS;
fail:
    free(features);
    return status;
}

static int test_frame(void)
{
    float window[400], frame[400], *pcm = NULL;
    const size_t length = NIYAH_AUDIO_MAX_SAMPLES;
    int status = EXIT_FAILURE;
    pcm = malloc((length+1)*sizeof(*pcm));
    REQUIRE(pcm);
    for (size_t i = 0; i <= length; ++i) pcm[i] = (float)i;
    for (size_t i = 0; i < 400; ++i) window[i] = 1.0f;
    REQUIRE(niyah_frame(pcm, length+1, 0, window, frame, 400) == NIYAH_OK);
    REQUIRE(frame[0] == 200.0f && frame[199] == 1.0f && frame[200] == 0.0f);
    REQUIRE(frame[201] == 1.0f && frame[399] == 199.0f);
    REQUIRE(niyah_frame(pcm, length+1, 2999, window, frame, 400) == NIYAH_OK);
    REQUIRE(frame[0] == 479640.0f && frame[359] == 479999.0f);
    REQUIRE(frame[360] == 479998.0f && frame[399] == 479959.0f);
    window[200] = 0.5f;
    REQUIRE(niyah_frame(pcm, 161, 1, window, frame, 400) == NIYAH_OK);
    REQUIRE(frame[200] == 80.0f && frame[201] == 0.0f && frame[399] == 0.0f);
    REQUIRE(niyah_frame(NULL, 0, 2999, window, frame, 400) == NIYAH_OK);
    for (size_t i = 0; i < 400; ++i) REQUIRE(frame[i] == 0.0f);
    REQUIRE(niyah_frame(NULL, 1, 0, window, frame, 400) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_frame(pcm, length, 3000, window, frame, 400) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_frame(pcm, length, 0, window, frame, 399) == NIYAH_ERR_BUFFER_TOO_SMALL);
    pcm[40] = NAN;
    REQUIRE(niyah_frame(pcm, length, 0, window, frame, 400) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_frame(pcm, SIZE_MAX, 0, window, frame, 400) == NIYAH_ERR_OVERFLOW);
    status = EXIT_SUCCESS;
fail:
    free(pcm);
    return status;
}

static int check_fixture_features(const char *path, int noise)
{
    /* Reference landmarks computed from an independent real DFT and released filter bank. */
    const float tone[] = {0.90237248f,1.48020339f,-0.51979661f,0.31983957f,-0.51979661f};
    const float random[] = {1.02426898f,1.05181944f,1.11722338f,-0.35526997f,-0.72210568f};
    const size_t offsets[] = {0,18*3000+10,127*3000+60,2*3000+101,78*3000+2999};
    const float *expected = noise ? random : tone;
    float pcm[16000], *features = NULL, *again = NULL;
    niyah_wave_t *wave = NULL;
    int status = EXIT_FAILURE;
    REQUIRE(path && (noise == 0 || noise == 1));
    wave = niyah_wave_open(path);
    REQUIRE(wave && wave->sample_count == 16000 && niyah_wave_read(wave, pcm, 16000) == 16000);
    REQUIRE(niyah_audio_features(pcm, 16000, wave->hann_window, &features) == NIYAH_OK);
    for (size_t i = 0; i < 5; ++i) REQUIRE(fabs(features[offsets[i]]-expected[i]) < 2e-5);
    if (noise) {
        REQUIRE(niyah_audio_features(pcm, 16000, wave->hann_window, &again) == NIYAH_OK);
        REQUIRE(!memcmp(features, again, 128*3000*sizeof(*again)));
    }
    status = EXIT_SUCCESS;
fail:
    niyah_wave_close(wave);
    free(again);
    free(features);
    return status;
}

static int test_features(void)
{
    niyah_wave_t *wave = niyah_wave_open(FIXTURE("silence.wav"));
    float pcm[16000], *features = NULL, bad = NAN;
    int status = EXIT_FAILURE;
    REQUIRE(wave && wave->sample_count == 16000 && niyah_wave_read(wave, pcm, 16000) == 16000);
    REQUIRE(niyah_audio_features(NULL, 1, wave->hann_window, &features) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_audio_features(pcm, 16000, NULL, &features) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_audio_features(pcm, SIZE_MAX, wave->hann_window, &features) == NIYAH_ERR_OVERFLOW);
    REQUIRE(niyah_audio_features(&bad, 1, wave->hann_window, &features) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(!features && niyah_audio_features(pcm, 16000, wave->hann_window, NULL) == NIYAH_ERR_INVALID_ARGUMENT);
    REQUIRE(niyah_audio_features(pcm, 16000, wave->hann_window, &features) == NIYAH_OK && features);
    for (size_t i = 0; i < 128*3000; ++i) REQUIRE(features[i] == -1.5f);
    status = EXIT_SUCCESS;
fail:
    niyah_wave_close(wave);
    free(features);
    return status;
}

static int check_riff_bytes(const unsigned char *bytes, size_t count, NiyahStatus expected)
{
    niyah_wave_t *wave = NULL;
    FILE *file = NULL;
    char path[48];
    float sample;
    int status = EXIT_FAILURE, owns_path = 0;
    REQUIRE(bytes);
    for (unsigned i = 0; i < 64 && !file; ++i) {
        int len = snprintf(path, sizeof(path), "niyah-audio-riff-%u.tmp", i);
        REQUIRE(len > 0 && (size_t)len < sizeof(path));
        file = fopen(path, "wbx");
        if (file) owns_path = 1;
        else REQUIRE(errno == EEXIST);
    }
    REQUIRE(file && fwrite(bytes, 1, count, file) == count);
    int closed = fclose(file);
    file = NULL;
    REQUIRE(closed == 0 && niyah_wave_open_ex(path, &wave) == expected);
    if (expected == NIYAH_OK) {
        REQUIRE(wave && wave->sample_count == 1 && niyah_wave_read(wave, &sample, 1) == 1);
        REQUIRE(sample == -1.0f);
        niyah_wave_close(wave);
        wave = niyah_wave_open(path);
        /* Move past the promised data to exercise a short read after a successful open. */
        REQUIRE(wave && fseek(wave->stream, 0, SEEK_END) == 0);
        REQUIRE(niyah_wave_read(wave, &sample, 1) == NIYAH_AUDIO_READ_ERROR);
        REQUIRE(niyah_wave_read(wave, &sample, 1) == NIYAH_AUDIO_READ_ERROR);
    } else REQUIRE(!wave);
    status = EXIT_SUCCESS;
fail:
    if (file && fclose(file)) status = EXIT_FAILURE;
    niyah_wave_close(wave);
    if (owns_path && remove(path)) status = EXIT_FAILURE;
    return status;
}

static int test_wave_headers(void)
{
    unsigned char riff[] = "RIFF" "\x30\0\0\0" "WAVE"
        "data" "\x02\0\0\0" "\0\x80" "JUNK" "\x01\0\0\0" "x\0"
        "fmt " "\x10\0\0\0" "\x01\0\x01\0" "\x80\x3e\0\0"
        "\0\x7d\0\0" "\x02\0\x10\0";
    const size_t size = sizeof(riff)-1;
    const struct { size_t pos; unsigned char value; NiyahStatus status; } issues[] = {
        {0,'X',NIYAH_ERR_CORRUPT_DATA}, {8,'X',NIYAH_ERR_CORRUPT_DATA},
        {4,2,NIYAH_ERR_CORRUPT_DATA}, {12,'?',NIYAH_ERR_CORRUPT_DATA},
        {16,1,NIYAH_ERR_CORRUPT_DATA}, {26,255,NIYAH_ERR_CORRUPT_DATA},
        {36,15,NIYAH_ERR_CORRUPT_DATA}, {40,3,NIYAH_ERR_INVALID_CONFIG},
        {42,2,NIYAH_ERR_INVALID_CONFIG}, {49,0,NIYAH_ERR_CORRUPT_DATA},
        {52,4,NIYAH_ERR_CORRUPT_DATA}, {54,24,NIYAH_ERR_INVALID_CONFIG}
    };
    int status = EXIT_FAILURE;
    REQUIRE(size == 56 && check_riff_bytes(riff, size, NIYAH_OK) == EXIT_SUCCESS);
    for (size_t i = 0; i < sizeof(issues)/sizeof(issues[0]); ++i) {
        unsigned char original = riff[issues[i].pos];
        riff[issues[i].pos] = issues[i].value;
        REQUIRE(check_riff_bytes(riff, size, issues[i].status) == EXIT_SUCCESS);
        riff[issues[i].pos] = original;
    }
    for (size_t n = 0; n < size; ++n)
        REQUIRE(check_riff_bytes(riff, n, NIYAH_ERR_CORRUPT_DATA) == EXIT_SUCCESS);
    status = EXIT_SUCCESS;
fail:
    return status;
}

static int test_mel_overlap(void)
{
    double edge[130];
    float power[201] = {0}, *weights = NULL;
    int status = EXIT_FAILURE;
    const double top = 15.0 + 27.0*log(8.0)/log(6.4);
    for (size_t i = 0; i < 130; ++i) {
        double mel = top*(double)i/129.0;
        edge[i] = mel < 15.0 ? mel*200.0/3.0 : 1000.0*pow(6.4, (mel-15.0)/27.0);
    }
    for (size_t k = 0; k <= 200; ++k) {
        double hz = (double)k*40.0, overlap = 0.0;
        power[k] = 1.0f;
        weights = niyah_mel_filterbank(power, 400, 16000, 0, 8000, 128);
        REQUIRE(weights);
        /* Undo the unit-area gain to measure triangle overlap independently. */
        for (size_t b = 0; b < 128; ++b)
            overlap += (double)weights[b]*(edge[b+2]-edge[b])/2.0;
        double expected = 1.0;
        if (hz < edge[1]) expected = hz/edge[1];
        if (hz > edge[128]) expected = (8000.0-hz)/(8000.0-edge[128]);
        REQUIRE(fabs(overlap-expected) < 1e-7);
        power[k] = 0.0f;
        free(weights);
        weights = NULL;
    }
    status = EXIT_SUCCESS;
fail:
    free(weights);
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !argv || !argv[1]) return EXIT_FAILURE;
    if (!strcmp(argv[1], "wave_headers")) return test_wave_headers();
    if (!strcmp(argv[1], "mel_overlap")) return test_mel_overlap();
    if (!strcmp(argv[1], "wave_read")) return test_wave_read();
    if (!strcmp(argv[1], "wave_close")) return test_wave_close();
    if (!strcmp(argv[1], "resample")) return test_resample();
    if (!strcmp(argv[1], "hann")) return test_hann();
    if (!strcmp(argv[1], "fft")) return test_fft();
    if (!strcmp(argv[1], "power")) return test_power();
    if (!strcmp(argv[1], "mel")) return test_mel();
    if (!strcmp(argv[1], "log_normalize")) return test_log_normalize();
    if (!strcmp(argv[1], "frame")) return test_frame();
    if (!strcmp(argv[1], "features")) return test_features();
    if (!strcmp(argv[1], "features_sine")) return check_fixture_features(FIXTURE("sine_440hz.wav"), 0);
    if (!strcmp(argv[1], "features_noise")) return check_fixture_features(FIXTURE("noise_white.wav"), 1);
    if (!strcmp(argv[1], "wave_open")) return test_wave_open();
    return EXIT_FAILURE;
}
