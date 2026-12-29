/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * The flat desktop theme: the generated palette[] and integer drawing
 * primitives on an Olive.c canvas. Solid fills and 1 px borders only.
 * Include after olive.c. */
#ifndef HADEED_THEME_H
#define HADEED_THEME_H

/* Olive.c colours are ABGR words. */
#define THEME_CHANNEL_BITS 8U
#define THEME_CHANNEL_MAX 255U
#define THEME_RGBA(r, g, b, a)                                          \
    (((u32)(a) << (3U * THEME_CHANNEL_BITS)) | ((u32)(b) << (2U * THEME_CHANNEL_BITS)) | \
     ((u32)(g) << THEME_CHANNEL_BITS) | (u32)(r))
#define THEME_RGB(r, g, b) THEME_RGBA(r, g, b, THEME_CHANNEL_MAX)

#include "c11_tokens.h"
#include "box.h"

/* Every pixel these primitives write is inside the canvas and inside this
 * clip, as edges x0 <= x < x1 and y0 <= y < y1. The compositor narrows it to
 * one layer's rectangle while that layer paints; it is otherwise open. */
#define THEME_CLIP_OPEN (1 << 30)
static struct { int x0, y0, x1, y1; } theme_clip = {0, 0, THEME_CLIP_OPEN, THEME_CLIP_OPEN};

static inline void theme_clip_set(struct box b)
{
    theme_clip.x0 = b.x;
    theme_clip.y0 = b.y;
    theme_clip.x1 = b.x + b.w;
    theme_clip.y1 = b.y + b.h;
}

static inline void theme_clip_open(void)
{
    theme_clip.x0 = 0;
    theme_clip.y0 = 0;
    theme_clip.x1 = THEME_CLIP_OPEN;
    theme_clip.y1 = THEME_CLIP_OPEN;
}

/* The rows and columns of the canvas inside the clip, as half-open edges. */
static inline int theme_clip_x0(void) { return theme_clip.x0 > 0 ? theme_clip.x0 : 0; }
static inline int theme_clip_y0(void) { return theme_clip.y0 > 0 ? theme_clip.y0 : 0; }
static inline int theme_clip_x1(Olivec_Canvas c)
{
    return theme_clip.x1 < (int)c.width ? theme_clip.x1 : (int)c.width;
}
static inline int theme_clip_y1(Olivec_Canvas c)
{
    return theme_clip.y1 < (int)c.height ? theme_clip.y1 : (int)c.height;
}

/* Blends color over one pixel by coverage 0..THEME_CHANNEL_MAX. */
static void put(Olivec_Canvas c, int x, int y, u32 color, unsigned coverage)
{
    if (x >= theme_clip_x0() && y >= theme_clip_y0() && x < theme_clip_x1(c) &&
        y < theme_clip_y1(c))
        olivec_blend_color(&OLIVEC_PIXEL(c, x, y),
                           (color & THEME_RGBA(255, 255, 255, 0)) | THEME_RGBA(0, 0, 0, coverage));
}

/* Opaque fill, clipped to the canvas and the clip. */
static void fill(Olivec_Canvas c, struct box b, u32 color)
{
    const int x0 = b.x > theme_clip_x0() ? b.x : theme_clip_x0();
    const int y0 = b.y > theme_clip_y0() ? b.y : theme_clip_y0();
    const int x1 = b.x + b.w < theme_clip_x1(c) ? b.x + b.w : theme_clip_x1(c);
    const int y1 = b.y + b.h < theme_clip_y1(c) ? b.y + b.h : theme_clip_y1(c);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) OLIVEC_PIXEL(c, x, y) = color;
}

/* A 1 px border on the inside edge of b. */
static void frame(Olivec_Canvas c, struct box b, u32 color)
{
    fill(c, (struct box){b.x, b.y, b.w, 1}, color);
    fill(c, (struct box){b.x, b.y + b.h - 1, b.w, 1}, color);
    fill(c, (struct box){b.x, b.y, 1, b.h}, color);
    fill(c, (struct box){b.x + b.w - 1, b.y, 1, b.h}, color);
}

/* Classic-meets-modern 1 px crisp bevel: light top/left, dark bottom/right. */
static void bevel_raised(Olivec_Canvas c, struct box b, u32 light_edge, u32 dark_edge)
{
    if (b.w < 2 || b.h < 2) return;
    fill(c, (struct box){b.x, b.y, b.w - 1, 1}, light_edge);
    fill(c, (struct box){b.x, b.y, 1, b.h - 1}, light_edge);
    fill(c, (struct box){b.x, b.y + b.h - 1, b.w, 1}, dark_edge);
    fill(c, (struct box){b.x + b.w - 1, b.y, 1, b.h}, dark_edge);
}

/* Recessed 1 px bezel for active tabs and the status/clock tray well. */
static void bevel_sunken(Olivec_Canvas c, struct box b, u32 dark_edge, u32 light_edge)
{
    bevel_raised(c, b, dark_edge, light_edge);
}

#endif
