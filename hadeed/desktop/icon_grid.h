/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Six desktop icons in a 3 by 2 grid, one per action. Each is a C11 line icon:
 * straight segments on a 24 px grid, stroked 1.5 px with round caps and joins.
 * Include after theme.h and layout.h. */
#ifndef HADEED_ICON_GRID_H
#define HADEED_ICON_GRID_H

enum desktop_action {
    ACTION_TERMINAL, ACTION_MEMORY, ACTION_DATE,
    ACTION_VERSION, ACTION_THEME, ACTION_LANGUAGE,
    ICON_COUNT,
    /* Reached from the launcher only. */
    ACTION_DOCUMENT = ICON_COUNT
};

#define ICON_COLS 3
#define ICON_X 16
#define ICON_Y 16
#define ICON_TILE 48
#define ICON_GAP C11_SPACE_3
#define ICON_ART 24
/* Distances are in 1/16 px. A pixel is fully inked within half the stroke
 * minus half a pixel, and fades to nothing over the next pixel. */
#define ICON_SUBPIXELS 16
#define ICON_HALF_STROKE 12

struct stroke { unsigned char x0, y0, x1, y1; };
struct line_icon { const struct stroke *strokes; int count; };

#define S(a, b, c, d) {a, b, c, d}
#define BOX(l, t, r, b) S(l, t, r, t), S(r, t, r, b), S(r, b, l, b), S(l, b, l, t)
#define RING S(9, 3, 15, 3), S(15, 3, 21, 9), S(21, 9, 21, 15), S(21, 15, 15, 21), \
             S(15, 21, 9, 21), S(9, 21, 3, 15), S(3, 15, 3, 9), S(3, 9, 9, 3)

static const struct stroke icon_terminal[] = {
    BOX(3, 4, 21, 20), S(7, 9, 10, 12), S(10, 12, 7, 15), S(12, 15, 17, 15)};
static const struct stroke icon_memory[] = {
    BOX(6, 6, 18, 18), S(9, 3, 9, 6), S(15, 3, 15, 6), S(9, 18, 9, 21), S(15, 18, 15, 21),
    S(3, 9, 6, 9), S(3, 15, 6, 15), S(18, 9, 21, 9), S(18, 15, 21, 15)};
static const struct stroke icon_date[] = {
    RING, S(12, 7, 12, 12), S(12, 12, 16, 14)};
static const struct stroke icon_version[] = {
    RING, S(12, 11, 12, 17), S(12, 7, 12, 7)};
static const struct stroke icon_theme[] = {
    S(3, 6, 21, 6), S(3, 12, 21, 12), S(3, 18, 21, 18),
    S(8, 4, 8, 8), S(16, 10, 16, 14), S(10, 16, 10, 20)};
static const struct stroke icon_language[] = {
    RING, S(3, 12, 21, 12), S(12, 3, 8, 12), S(8, 12, 12, 21),
    S(12, 3, 16, 12), S(16, 12, 12, 21)};

#define ICON(a) {a, (int)(sizeof a / sizeof a[0])}
static const struct line_icon grid_icons[] = {
    [ACTION_TERMINAL] = ICON(icon_terminal), [ACTION_MEMORY] = ICON(icon_memory),
    [ACTION_DATE] = ICON(icon_date),         [ACTION_VERSION] = ICON(icon_version),
    [ACTION_THEME] = ICON(icon_theme),       [ACTION_LANGUAGE] = ICON(icon_language),
};
_Static_assert(sizeof grid_icons / sizeof grid_icons[0] == ICON_COUNT,
               "every grid action has an icon");
#undef ICON
#undef RING
#undef BOX
#undef S

static struct box icon_tile_box(int action, int rtl)
{
    const int pitch = ICON_TILE + ICON_GAP;
    return box_mirror_rtl((struct box){ICON_X + action % ICON_COLS * pitch,
                                       ICON_Y + action / ICON_COLS * pitch,
                                       ICON_TILE, ICON_TILE}, rtl);
}

static unsigned icon_isqrt(unsigned value)
{
    unsigned root = 0, bit = 1U << 30;
    while (bit > value) bit >>= 2;
    while (bit) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else root >>= 1;
        bit >>= 2;
    }
    return root;
}

static int stroke_distance(int px, int py, struct stroke s)
{
    const int ax = s.x0 * ICON_SUBPIXELS, ay = s.y0 * ICON_SUBPIXELS;
    const int vx = s.x1 * ICON_SUBPIXELS - ax, vy = s.y1 * ICON_SUBPIXELS - ay;
    int wx = px - ax, wy = py - ay;
    const int length = vx * vx + vy * vy;
    int along = wx * vx + wy * vy;
    if (length) {
        if (along < 0) along = 0;
        if (along > length) along = length;
        wx -= (int)((long)vx * along / length);
        wy -= (int)((long)vy * along / length);
    }
    return (int)icon_isqrt((unsigned)(wx * wx + wy * wy));
}

static void icon_draw(Olivec_Canvas c, int action, int rtl, const struct palette *p, int hover)
{
    const struct box tile = icon_tile_box(action, rtl);
    const int inset = (ICON_TILE - ICON_ART) / 2;
    fill(c, tile, hover ? p->bg_panel : p->bg_surface);
    frame(c, tile, p->border_control);
    for (int y = 0; y < ICON_ART; ++y)
        for (int x = 0; x < ICON_ART; ++x) {
            int nearest = 1 << 20;
            for (int k = 0; k < grid_icons[action].count; ++k) {
                const int d = stroke_distance(x * ICON_SUBPIXELS + ICON_SUBPIXELS / 2,
                                              y * ICON_SUBPIXELS + ICON_SUBPIXELS / 2,
                                              grid_icons[action].strokes[k]);
                if (d < nearest) nearest = d;
            }
            int part = ICON_HALF_STROKE + ICON_SUBPIXELS / 2 - nearest;
            if (part <= 0) continue;
            if (part > ICON_SUBPIXELS) part = ICON_SUBPIXELS;
            put(c, tile.x + inset + x, tile.y + inset + y, p->text_primary,
                THEME_CHANNEL_MAX * (unsigned)part / ICON_SUBPIXELS);
        }
}

#endif
