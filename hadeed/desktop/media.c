/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "media.h"

#define PIXEL_BYTES 4U
#define QOI_HEADER 14U
#define QOI_END 8U

static int starts_with(const unsigned char *data, size_t size, const char *magic, size_t length)
{
    if (size < length) return 0;
    for (size_t i = 0; i < length; ++i) if (data[i] != (unsigned char)magic[i]) return 0;
    return 1;
}

static void store(const struct media_surface *s, unsigned x, unsigned y, const unsigned char px[4])
{
    unsigned char *out = s->pixels + y * s->stride + x * (size_t)PIXEL_BYTES;
    for (unsigned i = 0; i < PIXEL_BYTES; ++i) out[i] = px[i];
}

/* QOI, qoiformat.org specification version 1.0. */
static int qoi_probe(const unsigned char *data, size_t size)
{
    return starts_with(data, size, "qoif", 4U);
}

static unsigned big_endian(const unsigned char *p)
{
    return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static enum media_result qoi_header(const unsigned char *data, size_t size,
                                    unsigned *width, unsigned *height, size_t *body)
{
    if (size < QOI_HEADER + QOI_END) return MEDIA_MALFORMED;
    if ((data[12] != 3U && data[12] != 4U) || data[13] > 1U) return MEDIA_MALFORMED;
    *width = big_endian(data + 4);
    *height = big_endian(data + 8);
    *body = QOI_HEADER;
    return MEDIA_OK;
}

static enum media_result qoi_pixels(const unsigned char *data, size_t size, size_t at,
                                    const struct media_surface *s)
{
    unsigned char seen[64][4] = {{0}}, px[4] = {0, 0, 0, 255};
    const size_t end = size - QOI_END;
    unsigned run = 0;
    for (unsigned y = 0; y < s->height; ++y)
        for (unsigned x = 0; x < s->width; ++x) {
            if (run) {
                --run;
            } else {
                if (at >= end) return MEDIA_MALFORMED;
                const unsigned tag = data[at++];
                if (tag >= 0xfeU) {
                    const size_t n = tag == 0xffU ? 4U : 3U;
                    if (n > end - at) return MEDIA_MALFORMED;
                    for (size_t i = 0; i < n; ++i) px[i] = data[at++];
                } else if (tag >> 6 == 0U) {
                    for (unsigned i = 0; i < 4U; ++i) px[i] = seen[tag][i];
                } else if (tag >> 6 == 1U) {
                    px[0] = (unsigned char)(px[0] + ((tag >> 4) & 3U) - 2U);
                    px[1] = (unsigned char)(px[1] + ((tag >> 2) & 3U) - 2U);
                    px[2] = (unsigned char)(px[2] + (tag & 3U) - 2U);
                } else if (tag >> 6 == 2U) {
                    if (at >= end) return MEDIA_MALFORMED;
                    const unsigned pair = data[at++], green = (tag & 63U) - 32U;
                    px[0] = (unsigned char)(px[0] + green + (pair >> 4) - 8U);
                    px[1] = (unsigned char)(px[1] + green);
                    px[2] = (unsigned char)(px[2] + green + (pair & 15U) - 8U);
                } else {
                    run = tag & 63U;
                }
                unsigned char *slot = seen[(px[0] * 3U + px[1] * 5U + px[2] * 7U + px[3] * 11U) % 64U];
                for (unsigned i = 0; i < 4U; ++i) slot[i] = px[i];
            }
            store(s, x, y, px);
        }
    /* The stream ends with the last pixel, then seven zero bytes and a one. */
    if (run || at != end) return MEDIA_MALFORMED;
    for (size_t i = 0; i < QOI_END; ++i)
        if (data[end + i] != (i == QOI_END - 1U)) return MEDIA_MALFORMED;
    return MEDIA_OK;
}

/* Binary PPM: "P6", width, height and 255 separated by white space. */
static int ppm_space(unsigned char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

static int ppm_probe(const unsigned char *data, size_t size)
{
    return size >= 3U && starts_with(data, size, "P6", 2U) && ppm_space(data[2]);
}

static enum media_result ppm_number(const unsigned char *data, size_t size, size_t *at, unsigned *out)
{
    while (*at < size && (ppm_space(data[*at]) || data[*at] == '#')) {
        if (data[*at] == '#') while (*at < size && data[*at] != '\n') ++*at;
        else ++*at;
    }
    unsigned value = 0, digits = 0;
    for (; *at < size && data[*at] >= '0' && data[*at] <= '9'; ++*at, ++digits) {
        if (value > 100000U) return MEDIA_TOO_LARGE;
        value = value * 10U + (unsigned)(data[*at] - '0');
    }
    *out = value;
    return digits ? MEDIA_OK : MEDIA_MALFORMED;
}

static enum media_result ppm_header(const unsigned char *data, size_t size,
                                    unsigned *width, unsigned *height, size_t *body)
{
    size_t at = 2U;
    unsigned maximum;
    enum media_result result = ppm_number(data, size, &at, width);
    if (!result) result = ppm_number(data, size, &at, height);
    if (!result) result = ppm_number(data, size, &at, &maximum);
    if (result) return result;
    if (maximum != 255U || at >= size || !ppm_space(data[at])) return MEDIA_MALFORMED;
    *body = at + 1U;
    return MEDIA_OK;
}

static enum media_result ppm_pixels(const unsigned char *data, size_t size, size_t at,
                                    const struct media_surface *s)
{
    if ((size - at) / 3U / s->width < s->height) return MEDIA_MALFORMED;
    for (unsigned y = 0; y < s->height; ++y)
        for (unsigned x = 0; x < s->width; ++x, at += 3U) {
            const unsigned char px[4] = {data[at], data[at + 1U], data[at + 2U], 255};
            store(s, x, y, px);
        }
    return MEDIA_OK;
}

static const struct media_decoder decoders[] = {
    {"QOI", qoi_probe, qoi_header, qoi_pixels},
    {"PPM", ppm_probe, ppm_header, ppm_pixels},
};

const struct media_decoder *media_probe(const unsigned char *data, size_t size)
{
    for (size_t i = 0; data && i < sizeof decoders / sizeof decoders[0]; ++i)
        if (decoders[i].probe(data, size)) return &decoders[i];
    return NULL;
}

enum media_result media_decode(const unsigned char *data, size_t size,
                               struct media_surface *surface)
{
    unsigned width = 0, height = 0;
    size_t body = 0;
    surface->width = surface->height = 0;
    const struct media_decoder *decoder = media_probe(data, size);
    if (!decoder) return MEDIA_UNKNOWN;
    enum media_result result = decoder->header(data, size, &width, &height, &body);
    if (result) return result;
    if (!width || !height) return MEDIA_MALFORMED;
    if (!surface->pixels || width > surface->stride / PIXEL_BYTES ||
        height > surface->capacity / surface->stride) return MEDIA_TOO_LARGE;
    surface->width = width;
    surface->height = height;
    result = decoder->pixels(data, size, body, surface);
    if (result) surface->width = surface->height = 0;
    return result;
}
