/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Freestanding TrueType rasterizer backed by MIT/public-domain stb_truetype.h
 * for crisp runtime Arabic and English glyph rendering at arbitrary sizes. */
#ifndef HADEED_DESKTOP_STB_TTF_H
#define HADEED_DESKTOP_STB_TTF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const unsigned char *data;
    size_t size;
    int font_offset;
    int ascent;
    int descent;
    int line_gap;
    int valid;
} hadeed_ttf_font_t;

typedef struct {
    int width;
    int height;
    int left;
    int top;
    int advance;
} hadeed_ttf_glyph_t;

/* Initializes a TrueType font from an in-memory .ttf buffer (caller keeps the
 * buffer alive while the font is used). Returns 0 on success, negative on error. */
int hadeed_ttf_init(hadeed_ttf_font_t *font, const unsigned char *ttf_bytes, size_t size);

/* Rasterizes a single Unicode codepoint at pixel_height into alpha_out (8-bit
 * coverage 0..255, row-major width*height). Returns 0 on success, -1 if glyph
 * missing or invalid, -2 if alpha_cap is too small. */
int hadeed_ttf_rasterize_glyph(const hadeed_ttf_font_t *font, uint32_t codepoint,
                               int pixel_height, uint8_t *alpha_out, size_t alpha_cap,
                               hadeed_ttf_glyph_t *out_metrics);

/* Draws a UTF-8 string (supporting English/Latin and Arabic contextual shaping)
 * using stb_truetype.h, invoking plot(ctx, px, py, alpha) for each lit pixel.
 * Returns total horizontal advance in pixels, or negative on error. */
int hadeed_ttf_draw_utf8(const hadeed_ttf_font_t *latin_font,
                         const hadeed_ttf_font_t *arabic_font,
                         const char *utf8, int pixel_height, int rtl,
                         int x, int baseline,
                         void (*plot)(void *ctx, int px, int py, unsigned alpha),
                         void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* HADEED_DESKTOP_STB_TTF_H */
