/* SPDX-License-Identifier: MIT */
#include "niyah/audio.h"
#include "niyah_publish_internal.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(CHAR_BIT == 8, "RIFF requires octets");
_Static_assert(NIYAH_AUDIO_NFFT == NIYAH_AUDIO_WINDOW_SAMPLES, "training window and DFT must match");

static NiyahStatus read_bytes(FILE *stream, void *out, size_t bytes)
{
    if (!stream || !out) return NIYAH_ERR_INVALID_ARGUMENT;
    if (fread(out, 1, bytes, stream) == bytes) return NIYAH_OK;
    return ferror(stream) ? NIYAH_ERR_IO : NIYAH_ERR_CORRUPT_DATA;
}

static NiyahStatus read_uint(FILE *stream, unsigned width, uint32_t *out)
{
    unsigned char b[4];
    uint32_t value = 0;
    if (!stream || !out || width == 0 || width > sizeof(b)) return NIYAH_ERR_INVALID_ARGUMENT;
    NiyahStatus status = read_bytes(stream, b, width);
    if (status != NIYAH_OK) return status;
    for (unsigned i = 0; i < width; ++i) value |= (uint32_t)b[i] << (8U * i);
    *out = value;
    return NIYAH_OK;
}

static NiyahStatus skip_bytes(FILE *stream, uint64_t bytes)
{
    if (!stream) return NIYAH_ERR_INVALID_ARGUMENT;
    if (!bytes) return NIYAH_OK;
    /* A successful seek can pass EOF. Reading the final byte detects truncation. */
    --bytes;
    while (bytes > (uint64_t)LONG_MAX) {
        if (fseek(stream, LONG_MAX, SEEK_CUR)) return NIYAH_ERR_IO;
        bytes -= (uint64_t)LONG_MAX;
    }
    if (bytes && fseek(stream, (long)bytes, SEEK_CUR)) return NIYAH_ERR_IO;
    if (fgetc(stream) == EOF) return ferror(stream) ? NIYAH_ERR_IO : NIYAH_ERR_CORRUPT_DATA;
    return NIYAH_OK;
}

static NiyahStatus read_format(niyah_wave_t *wave, uint32_t length)
{
    const unsigned widths[] = {2, 2, 4, 4, 2, 2};
    uint32_t fields[6], extra;
    NiyahStatus status;
    if (!wave || !wave->stream) return NIYAH_ERR_INVALID_ARGUMENT;
    if (length < 16 || length == 17) return NIYAH_ERR_CORRUPT_DATA;
    for (size_t i = 0; i < 6; ++i) {
        status = read_uint(wave->stream, widths[i], &fields[i]);
        if (status != NIYAH_OK) return status;
    }
    if (fields[0] != 1 || fields[1] != NIYAH_AUDIO_CHANNELS || fields[5] != 16)
        return NIYAH_ERR_INVALID_CONFIG;
    if (!fields[2] || fields[2] > UINT32_MAX / 2 || fields[3] != 2U * fields[2] || fields[4] != 2)
        return NIYAH_ERR_CORRUPT_DATA;
    wave->sample_rate = fields[2];
    wave->channels = (uint16_t)fields[1];
    wave->bits_per_sample = (uint16_t)fields[5];
    if (length == 16) return NIYAH_OK;
    status = read_uint(wave->stream, 2, &extra);
    if (status != NIYAH_OK) return status;
    if (extra > length - 18U) return NIYAH_ERR_CORRUPT_DATA;
    return skip_bytes(wave->stream, length - 18U);
}

static NiyahStatus read_chunks(niyah_wave_t *wave, uint32_t remaining)
{
    unsigned char id[4];
    fpos_t data_pos;
    int have_fmt = 0, have_data = 0;
    if (!wave || !wave->stream) return NIYAH_ERR_INVALID_ARGUMENT;
    while (remaining != 0) {
        uint32_t length;
        if (remaining < 8) return NIYAH_ERR_CORRUPT_DATA;
        NiyahStatus status = read_bytes(wave->stream, id, sizeof(id));
        if (status == NIYAH_OK) status = read_uint(wave->stream, 4, &length);
        if (status != NIYAH_OK) return status;
        uint64_t padded = (uint64_t)length + (length & 1U);
        if (padded > remaining - 8U) return NIYAH_ERR_CORRUPT_DATA;
        if (!memcmp(id, "fmt ", 4)) {
            if (have_fmt) return NIYAH_ERR_CORRUPT_DATA;
            have_fmt = 1;
            status = read_format(wave, length);
            if (status == NIYAH_OK) status = skip_bytes(wave->stream, length & 1U);
        } else {
            if (!memcmp(id, "data", 4)) {
                if (have_data || (length & 1U)) return NIYAH_ERR_CORRUPT_DATA;
                if (fgetpos(wave->stream, &data_pos)) return NIYAH_ERR_IO;
                have_data = 1;
                wave->sample_count = length / 2U;
            }
            status = skip_bytes(wave->stream, padded);
        }
        if (status != NIYAH_OK) return status;
        remaining -= 8U + (uint32_t)padded;
    }
    if (!have_fmt || !have_data) return NIYAH_ERR_CORRUPT_DATA;
    if (fsetpos(wave->stream, &data_pos)) return NIYAH_ERR_IO;
    wave->remaining = wave->sample_count;
    wave->duration_seconds = (double)wave->sample_count / wave->sample_rate;
    return NIYAH_OK;
}

NiyahStatus niyah_wave_open_ex(const char *path, niyah_wave_t **out)
{
    char id[4];
    uint32_t length;
    niyah_wave_t *wave = NULL;
    NiyahStatus status = NIYAH_ERR_INVALID_ARGUMENT;
    if (!out) return status;
    *out = NULL;
    if (!path || !*path) return status;
    wave = calloc(1, sizeof(*wave));
    if (!wave) return NIYAH_ERR_OUT_OF_MEMORY;
    wave->stream = niyah_file_open(path, "rb");
    if (!wave->stream) { status = NIYAH_ERR_IO; goto fail; }
    status = read_bytes(wave->stream, id, sizeof(id));
    if (status != NIYAH_OK) goto fail;
    if (memcmp(id, "RIFF", 4)) { status = NIYAH_ERR_CORRUPT_DATA; goto fail; }
    status = read_uint(wave->stream, 4, &length);
    if (status == NIYAH_OK) status = read_bytes(wave->stream, id, sizeof(id));
    if (status != NIYAH_OK) goto fail;
    if (length < 4 || memcmp(id, "WAVE", 4)) { status = NIYAH_ERR_CORRUPT_DATA; goto fail; }
    status = read_chunks(wave, length - 4U);
    if (status != NIYAH_OK) goto fail;
    wave->hann_window = niyah_hann_window(NIYAH_AUDIO_WINDOW_SAMPLES);
    if (!wave->hann_window) { status = NIYAH_ERR_OUT_OF_MEMORY; goto fail; }
    *out = wave;
    return NIYAH_OK;
fail:
    niyah_wave_close(wave);
    return status;
}

niyah_wave_t *niyah_wave_open(const char *path)
{
    niyah_wave_t *wave = NULL;
    if (path) (void)niyah_wave_open_ex(path, &wave);
    return wave;
}

int niyah_wave_read(niyah_wave_t *wave, float *buf, size_t count)
{
    unsigned char bytes[1024];
    size_t done = 0;
    if (!wave || !wave->stream || wave->read_failed || (!buf && count) || count > INT_MAX)
        return NIYAH_AUDIO_READ_ERROR;
    if (count > wave->remaining) count = wave->remaining;
    while (done < count) {
        size_t chunk = count - done;
        if (chunk > sizeof(bytes) / 2) chunk = sizeof(bytes) / 2;
        if (fread(bytes, 2, chunk, wave->stream) != chunk) {
            wave->read_failed = 1;
            return NIYAH_AUDIO_READ_ERROR;
        }
        for (size_t i = 0; i < chunk; ++i) {
            int32_t value = bytes[2*i] | ((int32_t)bytes[2*i+1] << 8);
            if (value >= 32768) value -= 65536;
            buf[done+i] = (float)value / 32768.0f;
        }
        done += chunk;
    }
    wave->remaining -= (uint32_t)done;
    return (int)done;
}

void niyah_wave_close(niyah_wave_t *wave)
{
    if (!wave) return;
    if (wave->stream) fclose(wave->stream);
    free(wave->hann_window);
    free(wave);
}

NiyahStatus niyah_resample_count(size_t n_samples, uint32_t src_rate,
                                 uint32_t dst_rate, size_t *out_count)
{
    if (!out_count) return NIYAH_ERR_INVALID_ARGUMENT;
    *out_count = 0;
    if (!n_samples || !src_rate || !dst_rate) return NIYAH_ERR_INVALID_ARGUMENT;
    if (n_samples > SIZE_MAX / sizeof(float) || n_samples / src_rate > SIZE_MAX / dst_rate)
        return NIYAH_ERR_OVERFLOW;
    size_t whole = (n_samples / src_rate) * dst_rate;
    uint64_t tail = (uint64_t)(n_samples % src_rate) * dst_rate;
    uint64_t extra = tail / src_rate;
    uint64_t twice = 2 * (tail % src_rate);
    if (twice > src_rate || (twice == src_rate && ((whole ^ extra) & 1U))) ++extra;
    if (extra > SIZE_MAX - whole || whole + (size_t)extra > SIZE_MAX / sizeof(float))
        return NIYAH_ERR_OVERFLOW;
    *out_count = whole + (size_t)extra;
    return *out_count ? NIYAH_OK : NIYAH_ERR_INVALID_CONFIG;
}

float *niyah_resample_linear(const float *src, uint32_t src_rate,
                             uint32_t dst_rate, size_t n_samples)
{
    float *dst = NULL;
    size_t count;
    if (!src || niyah_resample_count(n_samples, src_rate, dst_rate, &count) != NIYAH_OK)
        return NULL;
    for (size_t i = 0; i < n_samples; ++i) if (!isfinite(src[i])) return NULL;
    dst = malloc(count * sizeof(*dst));
    if (!dst) return NULL;
    if (count == n_samples) {
        memcpy(dst, src, count * sizeof(*dst));
        return dst;
    }
    const double scale = (double)n_samples / (double)count;
    for (size_t i = 0; i < count; ++i) {
        double position = ((double)i + 0.5) * scale - 0.5;
        if (position <= 0) dst[i] = src[0];
        else if (position >= (double)(n_samples - 1)) dst[i] = src[n_samples - 1];
        else {
            size_t left = (size_t)position;
            double fraction = position - (double)left;
            dst[i] = (float)((1.0 - fraction) * src[left] + fraction * src[left+1]);
        }
    }
    return dst;
}

float *niyah_hann_window(size_t size)
{
    if (!size || size > SIZE_MAX / sizeof(float)) return NULL;
    float *window = malloc(size * sizeof(*window));
    if (!window) return NULL;
    const double step = 2.0 * acos(-1.0) / (double)size;
    for (size_t i = 0; i < size; ++i) window[i] = (float)(0.5 * (1.0 - cos(step * (double)i)));
    return window;
}
