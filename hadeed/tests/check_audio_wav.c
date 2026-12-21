/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Checks a 16-bit PCM WAV recorded by QEMU's wav audiodev for a square wave.
 *
 * Usage: check-audio-wav FILE HZ [PEAK]
 * Passes when the file holds at least 0.4 s of non-silent audio whose
 * zero-crossing rate (left channel) matches HZ within 5 percent. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fail(const char *path, const char *why)
{
    fprintf(stderr, "%s: %s\n", path, why);
    exit(1);
}

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const unsigned char *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static unsigned char *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) fail(path, "cannot open");
    size_t cap = 1U << 20, len = 0;
    unsigned char *data = malloc(cap);
    if (!data) fail(path, "out of memory");
    for (;;) {
        if (len == cap) {
            unsigned char *grown = cap > SIZE_MAX / 2 ? NULL : realloc(data, cap * 2);
            if (!grown) fail(path, "out of memory");
            data = grown;
            cap *= 2;
        }
        const size_t n = fread(data + len, 1, cap - len, f);
        len += n;
        if (n == 0) break;
    }
    if (ferror(f)) fail(path, "read error");
    fclose(f);
    *size = len;
    return data;
}

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4) {
        fputs("usage: check-audio-wav FILE HZ [PEAK]\n", stderr);
        return 2;
    }
    const char *path = argv[1];
    char *end = NULL;
    const double want_hz = strtod(argv[2], &end);
    if (!end || *end || want_hz <= 0) fail(argv[2], "HZ must be a positive number");
    long want_peak = 0;
    if (argc == 4) {
        want_peak = strtol(argv[3], &end, 10);
        if (!end || *end || want_peak <= 0 || want_peak > 32767)
            fail(argv[3], "PEAK must be 1..32767");
    }

    size_t size = 0;
    unsigned char *data = read_file(path, &size);
    if (size < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
        fail(path, "not a RIFF WAVE file");

    const unsigned char *fmt = NULL, *body = NULL;
    size_t body_len = 0, pos = 12;
    while (pos + 8 <= size) {
        const uint32_t chunk = le32(data + pos + 4);
        if (!memcmp(data + pos, "fmt ", 4) && chunk >= 16 && chunk <= size - pos - 8) {
            fmt = data + pos + 8;
        } else if (!memcmp(data + pos, "data", 4)) {
            /* QEMU fills in the size when it closes the file; read to the
             * end so a recording cut short still counts. */
            body = data + pos + 8;
            body_len = size - pos - 8;
            break;
        }
        if (chunk > size - pos - 8) break;
        pos += 8 + (size_t)chunk + (chunk & 1U);
    }
    if (!fmt || !body) fail(path, "missing fmt or data chunk");
    const unsigned format = le16(fmt), channels = le16(fmt + 2);
    const uint32_t rate = le32(fmt + 4);
    const unsigned align = le16(fmt + 12), bits = le16(fmt + 14);
    if (format != 1 || bits != 16 || channels < 1 || align != channels * 2U || rate == 0)
        fail(path, "need 16-bit PCM");

    const size_t frames = body_len / align;
    int peak = 0;
    for (size_t i = 0; i < frames; ++i) {
        const int v = (int16_t)le16(body + i * align);
        const int mag = v < 0 ? -v : v;
        if (mag > peak) peak = mag;
    }
    if (peak == 0) {
        fprintf(stderr, "%s: %zu frames, all silent\n", path, frames);
        return 1;
    }
    size_t first = frames, last = 0;
    for (size_t i = 0; i < frames; ++i) {
        const int v = (int16_t)le16(body + i * align);
        if ((v < 0 ? -v : v) > peak / 2) {
            if (first == frames) first = i;
            last = i;
        }
    }
    const double seconds = (double)(last - first + 1) / rate;
    size_t crossings = 0;
    for (size_t i = first + 1; i <= last; ++i) {
        const int a = (int16_t)le16(body + (i - 1) * align);
        const int b = (int16_t)le16(body + i * align);
        if ((a < 0) != (b < 0)) ++crossings;
    }
    const double hz = (double)crossings / 2.0 / seconds;
    printf("AUDIO_WAV rate=%u frames=%zu peak=%d tone_seconds=%.3f measured_hz=%.1f\n",
           (unsigned)rate, frames, peak, seconds, hz);
    free(data);
    if (want_peak && (peak < want_peak * 9 / 10 || peak > want_peak * 11 / 10)) {
        fprintf(stderr, "%s: expected peak about %ld, got %d\n", path, want_peak, peak);
        return 1;
    }
    if (seconds < 0.4 || hz < want_hz * 0.95 || hz > want_hz * 1.05) {
        fprintf(stderr, "%s: expected about %g Hz for 0.5 s\n", path, want_hz);
        return 1;
    }
    puts("AUDIO_WAV_CHECK=PASS");
    return 0;
}
