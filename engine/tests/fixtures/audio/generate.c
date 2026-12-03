/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum signal_kind { SINE, SILENCE, NOISE };

static int le(FILE *f, uint32_t v, unsigned n)
{
    if (!f || n > 4) return 0;
    for (unsigned i = 0; i < n; ++i)
        if (fputc((int)((v >> (8U * i)) & 255U), f) == EOF) return 0;
    return 1;
}

static int header(FILE *f, uint32_t rate, uint32_t channels, uint32_t bytes)
{
    const char note[] = "SPDX-License-Identifier: MIT";
    uint32_t padded = ((uint32_t)sizeof(note) + 1U) & ~1U;
    uint32_t list = 12U + padded;
    if (!f || channels == 0 || channels > 2 || rate > UINT32_MAX / 4U ||
        bytes > UINT32_MAX - 44U - list) return 0;
    /* An odd-sized subchunk and a LIST before data exercise real RIFF padding. */
    return fwrite("RIFF", 1, 4, f) == 4 && le(f, 36U + 8U + list + bytes, 4) &&
           fwrite("WAVEfmt ", 1, 8, f) == 8 && le(f, 16, 4) && le(f, 1, 2) &&
           le(f, channels, 2) && le(f, rate, 4) && le(f, rate * channels * 2U, 4) &&
           le(f, channels * 2U, 2) && le(f, 16, 2) && fwrite("LIST", 1, 4, f) == 4 &&
           le(f, list, 4) && fwrite("INFOICOP", 1, 8, f) == 8 && le(f, sizeof(note), 4) &&
           fwrite(note, 1, sizeof(note), f) == sizeof(note) &&
           (!(sizeof(note) & 1U) || fputc(0, f) != EOF) &&
           fwrite("data", 1, 4, f) == 4 && le(f, bytes, 4);
}

static int write_fixture(const char *path, enum signal_kind kind, uint32_t rate,
                         uint32_t channels, uint32_t actual_frames)
{
    FILE *f = NULL;
    uint32_t rng = UINT32_C(0x935f27ab);
    int success = 0;
    if (!path || rate == 0 || channels == 0 || channels > 2 ||
        rate > UINT32_MAX / 4U || actual_frames > rate) return 0;
    f = fopen(path, "wb");
    if (!f || !header(f, rate, channels, rate * channels * 2U)) goto fail;
    for (uint32_t i = 0; i < actual_frames; ++i) {
        int sample = 0;
        if (kind == SINE) sample = (int)lround(16000.0 * sin(2.0 * acos(-1.0) * 440.0 * i / rate));
        if (kind == NOISE) {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            sample = (int)((rng - 1U) % 65535U) - 32767;
        }
        for (uint32_t c = 0; c < channels; ++c)
            if (!le(f, (uint16_t)sample, 2)) goto fail;
    }
    success = 1;
fail:
    if (f && fclose(f) != 0) success = 0;
    return success;
}

int main(void)
{
    return write_fixture("sine_440hz.wav", SINE, 16000, 1, 16000) &&
           write_fixture("silence.wav", SILENCE, 16000, 1, 16000) &&
           write_fixture("noise_white.wav", NOISE, 16000, 1, 16000) &&
           write_fixture("truncated.wav", SILENCE, 16000, 1, 17) &&
           write_fixture("stereo_44k.wav", SINE, 44100, 2, 44100)
           ? EXIT_SUCCESS : EXIT_FAILURE;
}
