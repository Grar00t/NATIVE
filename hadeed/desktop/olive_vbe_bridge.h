/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_DESKTOP_OLIVE_VBE_BRIDGE_H
#define HADEED_DESKTOP_OLIVE_VBE_BRIDGE_H

/*
 * olive.c stores pixels as 0xAABBGGRR (red in the low byte). A VBE 32bpp
 * direct-colour mode stores 0x00RRGGBB. The conversion moves each channel
 * to its VBE position so red stays red and blue stays blue on screen.
 */

#include <stdint.h>

static inline uint32_t olive_abgr_to_vbe_xrgb(uint32_t abgr)
{
    const uint32_t r = abgr & 0xffU;
    const uint32_t g = (abgr >> 8) & 0xffU;
    const uint32_t b = (abgr >> 16) & 0xffU;
    return (r << 16) | (g << 8) | b;
}

/*
 * Copies a width x height olive canvas (row stride canvas_stride pixels)
 * into a VBE framebuffer of fb_width x fb_height (row stride fb_stride
 * pixels) with its top-left corner at (dst_x, dst_y). Parts that fall
 * outside the framebuffer are clipped. Returns the number of pixels
 * written; 0 for NULL buffers, a stride smaller than its width, or a
 * canvas entirely off screen.
 */
static inline uint32_t blit_olive_canvas_to_vbe_framebuffer(
    const uint32_t *canvas, uint32_t width, uint32_t height,
    uint32_t canvas_stride, uint32_t *fb, uint32_t fb_width,
    uint32_t fb_height, uint32_t fb_stride, int32_t dst_x, int32_t dst_y)
{
    if (!canvas || !fb || canvas_stride < width || fb_stride < fb_width)
        return 0U;
    int64_t x0 = dst_x, y0 = dst_y;
    int64_t x1 = x0 + (int64_t)width, y1 = y0 + (int64_t)height;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > (int64_t)fb_width)
        x1 = fb_width;
    if (y1 > (int64_t)fb_height)
        y1 = fb_height;
    if (x0 >= x1 || y0 >= y1)
        return 0U;
    const uint32_t src_x = (uint32_t)(x0 - dst_x);
    const uint32_t span = (uint32_t)(x1 - x0);
    uint32_t written = 0;
    for (int64_t y = y0; y < y1; ++y) {
        const uint32_t *src =
            canvas + (uint64_t)(uint32_t)(y - dst_y) * canvas_stride + src_x;
        uint32_t *dst = fb + (uint64_t)y * fb_stride + (uint64_t)x0;
        for (uint32_t x = 0; x < span; ++x)
            dst[x] = olive_abgr_to_vbe_xrgb(src[x]);
        written += span;
    }
    return written;
}

#endif /* HADEED_DESKTOP_OLIVE_VBE_BRIDGE_H */
