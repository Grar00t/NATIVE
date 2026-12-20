/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Still picture decoding into memory the caller owns. A decoder writes straight
 * into the surface: no allocation and no intermediate copy. The surface is one
 * packed plane of R, G, B, A bytes with a byte stride. Freestanding. */
#ifndef HADEED_MEDIA_H
#define HADEED_MEDIA_H

#include <stddef.h>

enum media_result {
    MEDIA_OK = 0,
    MEDIA_UNKNOWN,   /* no decoder recognises the data */
    MEDIA_MALFORMED, /* truncated or invalid data */
    MEDIA_TOO_LARGE  /* the picture does not fit the surface */
};

struct media_surface {
    unsigned char *pixels;
    size_t capacity; /* bytes at pixels */
    size_t stride;   /* bytes from one row to the next */
    unsigned width, height; /* set by media_decode */
};

struct media_decoder {
    const char *name;
    int (*probe)(const unsigned char *data, size_t size);
    /* Reads the size and the offset of the pixel data. */
    enum media_result (*header)(const unsigned char *data, size_t size,
                                unsigned *width, unsigned *height, size_t *body);
    /* Writes exactly width by height pixels into a surface that was checked. */
    enum media_result (*pixels)(const unsigned char *data, size_t size, size_t body,
                                const struct media_surface *surface);
};

/* The decoder for this data, or NULL. Formats: QOI, and binary PPM (P6, 8 bit). */
const struct media_decoder *media_probe(const unsigned char *data, size_t size);
/* On any result but MEDIA_OK width and height are 0. Never writes outside
 * pixels[0..capacity), nor between the end of a row and the next one. */
enum media_result media_decode(const unsigned char *data, size_t size,
                               struct media_surface *surface);

#endif
