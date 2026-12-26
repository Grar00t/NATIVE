/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Desktop and menu icons: one per action. Each is a C11 line icon:
 * straight segments on a 24 px grid, stroked 1.5 px with round caps and joins.
 * Rasterized once per action into a BSS alpha cache so redraws stay fast.
 * Include after theme.h and layout.h. */
#ifndef HADEED_ICON_GRID_H
#define HADEED_ICON_GRID_H

enum desktop_action {
    ACTION_TERMINAL, ACTION_MEMORY, ACTION_DATE,
    ACTION_VERSION, ACTION_THEME, ACTION_LANGUAGE,
    ACTION_DOCUMENT, ACTION_FILES, ACTION_SETTINGS,
    ACTION_CALCULATOR, ACTION_SHEET, ACTION_DEVICES,
    ACTION_VIEWER,
    ICON_COUNT,
    /* System power actions in the Start menu. */
    ACTION_RESTART = ICON_COUNT,
    ACTION_POWER_OFF,
    ACTION_COUNT
};

#define ICON_ART 24
#define LAUNCHER_ICON 16
#define TITLE_ICON 16
_Static_assert(ICON_GAP == C11_SPACE_3, "icon gap follows the C11_SPACE_3 token");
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
static const struct stroke icon_document[] = {
    S(5, 3, 14, 3), S(14, 3, 19, 8), S(19, 8, 19, 21), S(19, 21, 5, 21), S(5, 21, 5, 3),
    S(14, 3, 14, 8), S(14, 8, 19, 8), S(8, 12, 16, 12), S(8, 16, 14, 16)};
static const struct stroke icon_files[] = {
    S(3, 6, 9, 6), S(9, 6, 11, 8), S(11, 8, 21, 8), S(21, 8, 21, 19), S(21, 19, 3, 19),
    S(3, 19, 3, 6)};
static const struct stroke icon_settings[] = {
    BOX(9, 9, 15, 15), S(12, 3, 12, 9), S(12, 15, 12, 21), S(3, 12, 9, 12), S(15, 12, 21, 12),
    S(6, 6, 9, 9), S(15, 15, 18, 18), S(18, 6, 15, 9), S(9, 15, 6, 18)};
static const struct stroke icon_calculator[] = {
    BOX(5, 3, 19, 21), BOX(8, 6, 16, 10),
    S(9, 13, 9, 14), S(12, 13, 12, 14), S(15, 13, 15, 14),
    S(9, 17, 9, 18), S(12, 17, 12, 18), S(15, 17, 15, 18)};
static const struct stroke icon_sheet[] = {
    BOX(3, 4, 21, 20), S(3, 9, 21, 9), S(3, 14, 21, 14), S(9, 4, 9, 20), S(15, 9, 15, 20)};
static const struct stroke icon_devices[] = {
    BOX(3, 4, 21, 16), S(12, 16, 12, 20), S(8, 20, 16, 20)};
static const struct stroke icon_viewer[] = {
    BOX(3, 5, 21, 19), S(4, 17, 10, 11), S(10, 11, 14, 15), S(14, 15, 17, 12),
    S(17, 12, 20, 17), S(15, 8, 15, 9)};
static const struct stroke icon_restart[] = {
    S(18, 9, 15, 5), S(15, 5, 9, 5), S(9, 5, 5, 9), S(5, 9, 5, 15),
    S(5, 15, 9, 19), S(9, 19, 15, 19), S(15, 19, 19, 15),
    S(18, 9, 18, 4), S(18, 9, 13, 9)};
static const struct stroke icon_power_off[] = {
    S(12, 3, 12, 11), S(8, 6, 5, 9), S(5, 9, 5, 15), S(5, 15, 9, 19),
    S(9, 19, 15, 19), S(15, 19, 19, 15), S(19, 15, 19, 9), S(19, 9, 16, 6)};

#define ICON(a) {a, (int)(sizeof a / sizeof a[0])}
static const struct line_icon grid_icons[] = {
    [ACTION_TERMINAL] = ICON(icon_terminal), [ACTION_MEMORY] = ICON(icon_memory),
    [ACTION_DATE] = ICON(icon_date),         [ACTION_VERSION] = ICON(icon_version),
    [ACTION_THEME] = ICON(icon_theme),       [ACTION_LANGUAGE] = ICON(icon_language),
    [ACTION_DOCUMENT] = ICON(icon_document), [ACTION_FILES] = ICON(icon_files),
    [ACTION_SETTINGS] = ICON(icon_settings), [ACTION_CALCULATOR] = ICON(icon_calculator),
    [ACTION_SHEET] = ICON(icon_sheet),       [ACTION_DEVICES] = ICON(icon_devices),
    [ACTION_VIEWER] = ICON(icon_viewer),     [ACTION_RESTART] = ICON(icon_restart),
    [ACTION_POWER_OFF] = ICON(icon_power_off),
};
_Static_assert(sizeof grid_icons / sizeof grid_icons[0] == ACTION_COUNT,
               "every action has an icon");
#undef ICON
#undef RING
#undef BOX
#undef S

static struct box icon_tile_box(int action, int rtl)
{
    return layout_icon_tile(action, SCREEN_W, rtl);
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

static unsigned char icon_alpha_cache[ACTION_COUNT][ICON_ART * ICON_ART];
static unsigned char icon_alpha_ready[ACTION_COUNT];

static void icon_ensure_cached(int action)
{
    if (action < 0 || action >= ACTION_COUNT || icon_alpha_ready[action]) return;
    unsigned char *dst = icon_alpha_cache[action];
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
            if (part <= 0) part = 0;
            else if (part > ICON_SUBPIXELS) part = ICON_SUBPIXELS;
            dst[y * ICON_ART + x] = (unsigned char)(THEME_CHANNEL_MAX * (unsigned)part / ICON_SUBPIXELS);
        }
    icon_alpha_ready[action] = 1U;
}

static void icon_draw_at(Olivec_Canvas c, int action, int x0, int y0, int size, u32 color)
{
    if (action < 0 || action >= ACTION_COUNT || size <= 0) return;
    icon_ensure_cached(action);
    const unsigned char *mask = icon_alpha_cache[action];
    if (size == ICON_ART) {
        for (int y = 0; y < ICON_ART; ++y)
            for (int x = 0; x < ICON_ART; ++x) {
                const unsigned a = mask[y * ICON_ART + x];
                if (a) put(c, x0 + x, y0 + y, color, a);
            }
        return;
    }
    for (int y = 0; y < size; ++y) {
        const int sy0 = y * ICON_ART / size;
        int sy1 = (y + 1) * ICON_ART / size;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        for (int x = 0; x < size; ++x) {
            const int sx0 = x * ICON_ART / size;
            int sx1 = (x + 1) * ICON_ART / size;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            unsigned peak = 0U;
            for (int sy = sy0; sy < sy1 && sy < ICON_ART; ++sy)
                for (int sx = sx0; sx < sx1 && sx < ICON_ART; ++sx) {
                    const unsigned v = mask[sy * ICON_ART + sx];
                    if (v > peak) peak = v;
                }
            if (peak) put(c, x0 + x, y0 + y, color, peak);
        }
    }
}

static void icon_draw(Olivec_Canvas c, int action, int rtl, const struct palette *p, int hover)
{
    const struct box tile = icon_tile_box(action, rtl);
    const int inset = (ICON_TILE - ICON_ART) / 2;
    fill(c, tile, hover ? p->bg_panel : p->bg_surface);
    frame(c, tile, hover ? p->accent : p->border_control);
    icon_draw_at(c, action, tile.x + inset, tile.y + inset, ICON_ART,
                 hover ? p->accent : p->text_primary);
}

#endif
