/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * stb_image over the decoder arena. */
#include "codecs.h"

#define STBI_ASSERT(x) ((void)(x))
#define STBI_MALLOC(sz) codec_alloc((sz))
#define STBI_REALLOC(p, newsz) codec_realloc((p), (newsz))
#define STBI_FREE(p) codec_free((p))
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_MAX_DIMENSIONS 4096
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

int hadeed_image_decode(const void *bytes, size_t size, unsigned *pixels, size_t max_pixels,
                        int *width, int *height)
{
    int w = 0, h = 0, channels = 0;
    *width = *height = 0;
    if (!bytes || !size || size > 0x7fffffffU) return -1;
    codec_arena_reset();
    if (!stbi_info_from_memory(bytes, (int)size, &w, &h, &channels) || w <= 0 || h <= 0) return -1;
    if ((size_t)w > max_pixels / (size_t)h) return -2;
    unsigned char *const rgba = stbi_load_from_memory(bytes, (int)size, &w, &h, &channels, 4);
    if (!rgba) return codec_arena_was_full() ? -3 : -1;
    if (w <= 0 || h <= 0 || (size_t)w > max_pixels / (size_t)h) return -2;
    for (size_t i = 0; i < (size_t)w * (size_t)h; ++i)
        pixels[i] = (unsigned)rgba[4 * i] | (unsigned)rgba[4 * i + 1] << 8 |
                    (unsigned)rgba[4 * i + 2] << 16 | (unsigned)rgba[4 * i + 3] << 24;
    *width = w;
    *height = h;
    return 0;
}
