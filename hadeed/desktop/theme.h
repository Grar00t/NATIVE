/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * The flat desktop theme: the generated palette[] and integer drawing
 * primitives on an Olive.c canvas. Solid fills and 1 px borders only.
 * Include after olive.c. */
#ifndef HADEED_THEME_H
#define HADEED_THEME_H

#define SCREEN_W 1024
#define SCREEN_H 768

/* Olive.c colours are ABGR words. */
#define THEME_CHANNEL_BITS 8U
#define THEME_CHANNEL_MAX 255U
#define THEME_RGBA(r, g, b, a)                                          \
    (((u32)(a) << (3U * THEME_CHANNEL_BITS)) | ((u32)(b) << (2U * THEME_CHANNEL_BITS)) | \
     ((u32)(g) << THEME_CHANNEL_BITS) | (u32)(r))
#define THEME_RGB(r, g, b) THEME_RGBA(r, g, b, THEME_CHANNEL_MAX)

#include "c11_tokens.h"

struct box { int x, y, w, h; };

static int box_has(struct box b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

/* Blends color over one pixel by coverage 0..THEME_CHANNEL_MAX. */
static void put(Olivec_Canvas c, int x, int y, u32 color, unsigned coverage)
{
    if (x >= 0 && y >= 0 && x < (int)c.width && y < (int)c.height)
        olivec_blend_color(&OLIVEC_PIXEL(c, x, y),
                           (color & THEME_RGBA(255, 255, 255, 0)) | THEME_RGBA(0, 0, 0, coverage));
}

/* Opaque fill, clipped to the canvas. */
static void fill(Olivec_Canvas c, struct box b, u32 color)
{
    for (int y = b.y < 0 ? 0 : b.y; y < b.y + b.h && y < (int)c.height; ++y)
        for (int x = b.x < 0 ? 0 : b.x; x < b.x + b.w && x < (int)c.width; ++x)
            OLIVEC_PIXEL(c, x, y) = color;
}

/* A 1 px border on the inside edge of b. */
static void frame(Olivec_Canvas c, struct box b, u32 color)
{
    fill(c, (struct box){b.x, b.y, b.w, 1}, color);
    fill(c, (struct box){b.x, b.y + b.h - 1, b.w, 1}, color);
    fill(c, (struct box){b.x, b.y, 1, b.h}, color);
    fill(c, (struct box){b.x + b.w - 1, b.y, 1, b.h}, color);
}

#endif
