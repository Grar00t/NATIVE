/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../LICENSE.
 *
 * The desktop theme: palette, metrics, widgets and wallpaper. Integer drawing
 * on an Olive.c canvas. Include after olive.c.
 *
 * Four colours are also sampled by desktop/check.cpp at fixed positions: the sky
 * at (20,200), the title bar 12 rows below the window top, the window body, and
 * the taskbar 18 rows below its top. */
#ifndef HADEED_THEME_H
#define HADEED_THEME_H

#define SCREEN_W 1024
#define SCREEN_H 768

/* Olive.c colours are ABGR words. */
#define THEME_RGBA(r, g, b, a) \
    (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(g) << 8) | (u32)(r))
#define THEME_RGB(r, g, b) THEME_RGBA(r, g, b, 255)

/* Palette */
#define INK          THEME_RGB(27, 41, 59)
#define INK_VALUE    THEME_RGB(29, 80, 128)
#define PAPER        THEME_RGB(236, 242, 249)
#define WHITE        THEME_RGB(247, 251, 255)
#define RULE         THEME_RGB(205, 215, 226)
#define FRAME_DARK   THEME_RGB(18, 40, 74)

/* Metrics */
#define TASK_Y 712
#define TASK_H (SCREEN_H - TASK_Y)
#define WINDOW_W 560
#define WINDOW_H 336
#define TITLE_H 44
#define WINDOW_RADIUS 9
#define SHADOW_SPREAD 14
#define SHADOW_DROP 6

struct box { int x, y, w, h; };

/* Taskbar items, right to left: the memory task, then the launcher. The clock
 * tray sits at the left end. */
static const struct box task_memory_box = {832, 720, 176, 40};
static const struct box launcher_button_box = {704, 720, 116, 40};
static const struct box clock_tray_box = {16, 722, 164, 36};
static const struct box launcher_menu_box = {560, 532, 260, 172};
static const struct box launcher_memory_box = {572, 596, 236, 44};
static const struct box launcher_close_box = {572, 648, 236, 44};

static struct box window_close_box(int x, int y)
{
    return (struct box){x + WINDOW_W - 44, y + 8, 32, 28};
}

static struct box window_button_box(int x, int y)
{
    return (struct box){x + WINDOW_W - 126, y + WINDOW_H - 54, 102, 34};
}

static int box_has(struct box b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

/* A vertical gradient: colours at rows counted from the top of the shape. */
struct stop { int row; u32 color; };

static const struct stop title_stops[] = {
    {0, THEME_RGB(168, 205, 246)}, {11, THEME_RGB(86, 142, 212)},
    {12, THEME_RGB(46, 100, 173)}, {32, THEME_RGB(24, 70, 132)},
    {43, THEME_RGB(60, 120, 194)},
};
static const struct stop task_stops[] = {
    {0, THEME_RGB(150, 192, 238)}, {1, THEME_RGB(82, 130, 192)},
    {17, THEME_RGB(48, 92, 152)}, {18, THEME_RGB(30, 66, 116)},
    {55, THEME_RGB(10, 22, 46)},
};
static const struct stop amber_stops[] = {
    {0, THEME_RGB(255, 222, 150)}, {18, THEME_RGB(226, 150, 58)},
    {19, THEME_RGB(196, 112, 32)}, {39, THEME_RGB(228, 150, 66)},
};
static const struct stop teal_stops[] = {
    {0, THEME_RGB(170, 238, 232)}, {18, THEME_RGB(46, 152, 156)},
    {19, THEME_RGB(20, 112, 128)}, {39, THEME_RGB(48, 160, 170)},
};
static const struct stop close_stops[] = {
    {0, THEME_RGB(255, 182, 168)}, {12, THEME_RGB(214, 82, 72)},
    {13, THEME_RGB(178, 46, 48)}, {27, THEME_RGB(220, 92, 78)},
};
static const struct stop button_stops[] = {
    {0, THEME_RGB(252, 254, 255)}, {16, THEME_RGB(222, 232, 244)},
    {17, THEME_RGB(204, 218, 236)}, {33, THEME_RGB(226, 236, 248)},
};

static unsigned channel(u32 color, unsigned shift)
{
    return (color >> shift) & 255U;
}

static u32 mix(u32 a, u32 b, int step, int steps)
{
    u32 out = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const int from = (int)channel(a, shift), to = (int)channel(b, shift);
        out |= (u32)(from + (to - from) * step / steps) << shift;
    }
    return out;
}

static u32 gradient_at(const struct stop *stops, int count, int row)
{
    if (row <= stops[0].row) return stops[0].color;
    for (int i = 1; i < count; ++i)
        if (row <= stops[i].row)
            return mix(stops[i - 1].color, stops[i].color,
                       row - stops[i - 1].row, stops[i].row - stops[i - 1].row);
    return stops[count - 1].color;
}

static unsigned isqrt(unsigned value)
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

static void put(Olivec_Canvas c, int x, int y, u32 color)
{
    if (x >= 0 && y >= 0 && x < (int)c.width && y < (int)c.height)
        olivec_blend_color(&OLIVEC_PIXEL(c, x, y), color);
}

/* Coverage (0..16) of pixel (x, y) by a box whose top corners have radius top
 * and bottom corners radius bottom, from 4 by 4 samples per pixel. */
static unsigned coverage(struct box b, int top, int bottom, int x, int y)
{
    const int dy = y - b.y, dx = x - b.x;
    int radius, cy;
    if (dx < 0 || dy < 0 || dx >= b.w || dy >= b.h) return 0;
    if (dy < top) { radius = top; cy = top; }
    else if (dy >= b.h - bottom) { radius = bottom; cy = b.h - bottom; }
    else return 16;
    int cx;
    if (dx < radius) cx = radius;
    else if (dx >= b.w - radius) cx = b.w - radius;
    else return 16;
    unsigned inside = 0;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx) {
            const int px = dx * 8 + 2 * sx + 1 - cx * 8, py = dy * 8 + 2 * sy + 1 - cy * 8;
            if (px * px + py * py <= radius * radius * 64) ++inside;
        }
    return inside;
}

static void fill_shape(Olivec_Canvas c, struct box b, int top, int bottom,
                       const struct stop *stops, int count)
{
    for (int y = b.y; y < b.y + b.h; ++y) {
        const u32 color = gradient_at(stops, count, y - b.y);
        for (int x = b.x; x < b.x + b.w; ++x) {
            const unsigned part = coverage(b, top, bottom, x, y);
            if (part)
                put(c, x, y, (color & 0x00ffffffU) |
                                 ((channel(color, 24) * part / 16U) << 24));
        }
    }
}

static void fill(Olivec_Canvas c, int x, int y, int w, int h, u32 color)
{
    olivec_rect(c, x, y, w, h, color);
}

/* A one pixel outline following the rounded shape. */
static void outline_shape(Olivec_Canvas c, struct box b, int top, int bottom, u32 color)
{
    const struct box inner = {b.x + 1, b.y + 1, b.w - 2, b.h - 2};
    for (int y = b.y; y < b.y + b.h; ++y)
        for (int x = b.x; x < b.x + b.w; ++x) {
            const int outer_part = (int)coverage(b, top, bottom, x, y);
            const int inner_part = (int)coverage(inner, top ? top - 1 : 0,
                                                 bottom ? bottom - 1 : 0, x, y);
            if (outer_part > inner_part)
                put(c, x, y, (color & 0x00ffffffU) |
                    ((channel(color, 24) * (unsigned)(outer_part - inner_part) / 16U) << 24));
        }
}

/* Light on the top and left edges, dark on the bottom and right. Pressing a
 * button swaps them. */
static void bevel(Olivec_Canvas c, struct box b, int pressed)
{
    const u32 light = THEME_RGBA(255, 255, 255, 150), dark = THEME_RGBA(0, 12, 32, 120);
    const u32 first = pressed ? dark : light, second = pressed ? light : dark;
    fill(c, b.x + 3, b.y + 1, b.w - 6, 1, first);
    fill(c, b.x + 1, b.y + 3, 1, b.h - 6, first);
    fill(c, b.x + 3, b.y + b.h - 2, b.w - 6, 1, second);
    fill(c, b.x + b.w - 2, b.y + 3, 1, b.h - 6, second);
}

static void theme_button(Olivec_Canvas c, struct box b, const struct stop *stops,
                         int count, int radius, int hover, int pressed)
{
    fill_shape(c, b, radius, radius, stops, count);
    if (pressed)
        fill_shape(c, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2}, radius - 1,
                   radius - 1, (const struct stop[]){{0, THEME_RGBA(0, 0, 0, 46)}}, 1);
    else if (hover)
        fill_shape(c, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2}, radius - 1,
                   radius - 1, (const struct stop[]){{0, THEME_RGBA(255, 255, 255, 44)}}, 1);
    outline_shape(c, b, radius, radius, FRAME_DARK);
    bevel(c, b, pressed);
}

/* A soft shadow that fades out SHADOW_SPREAD pixels around the shape. */
static void theme_shadow(Olivec_Canvas c, struct box b, int radius)
{
    const struct box s = {b.x, b.y + SHADOW_DROP, b.w, b.h};
    for (int y = s.y - SHADOW_SPREAD; y < s.y + s.h + SHADOW_SPREAD; ++y)
        for (int x = s.x - SHADOW_SPREAD; x < s.x + s.w + SHADOW_SPREAD; ++x) {
            /* The shape drawn afterwards hides everything inside it. */
            if (x >= b.x + radius && x < b.x + b.w - radius &&
                y >= b.y && y < b.y + b.h) continue;
            const int left = s.x + radius, right = s.x + s.w - 1 - radius;
            const int up = s.y + radius, down = s.y + s.h - 1 - radius;
            const int dx = x < left ? left - x : x > right ? x - right : 0;
            const int dy = y < up ? up - y : y > down ? y - down : 0;
            int distance = (int)isqrt((unsigned)(dx * dx + dy * dy)) - radius;
            if (distance < 0) distance = 0;
            if (distance >= SHADOW_SPREAD) continue;
            const int fade = SHADOW_SPREAD - distance;
            put(c, x, y, THEME_RGBA(0, 4, 16,
                (unsigned)(118 * fade * fade / (SHADOW_SPREAD * SHADOW_SPREAD))));
        }
}

/* Box blur of one line of count pixels, step words apart. */
static void blur_line(u32 *pixels, int count, int step, int radius, u32 *scratch)
{
    for (int i = 0; i < count; ++i) scratch[i] = pixels[i * step];
    unsigned sum[3] = {0, 0, 0};
    for (int i = -radius; i <= radius; ++i) {
        const u32 v = scratch[i < 0 ? 0 : i >= count ? count - 1 : i];
        for (unsigned k = 0; k < 3; ++k) sum[k] += channel(v, k * 8);
    }
    const unsigned width = (unsigned)(2 * radius + 1);
    for (int i = 0; i < count; ++i) {
        pixels[i * step] = THEME_RGB(sum[0] / width, sum[1] / width, sum[2] / width);
        const int leaving = i - radius, entering = i + radius + 1;
        const u32 out = scratch[leaving < 0 ? 0 : leaving];
        const u32 in = scratch[entering >= count ? count - 1 : entering];
        for (unsigned k = 0; k < 3; ++k)
            sum[k] += channel(in, k * 8) - channel(out, k * 8);
    }
}

/* A translucent panel: what lies behind is blurred, tinted and lit from above.
 * The box must lie inside the canvas and within GLASS_SIDE on each side. */
#define GLASS_SIDE 272
static void theme_glass(Olivec_Canvas c, struct box b, int radius)
{
    static u32 behind[GLASS_SIDE * 192];
    static u32 scratch[GLASS_SIDE];
    if (b.w > GLASS_SIDE || b.h > 192) return;
    for (int y = 0; y < b.h; ++y)
        for (int x = 0; x < b.w; ++x)
            behind[y * b.w + x] = OLIVEC_PIXEL(c, b.x + x, b.y + y);
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = 0; y < b.h; ++y) blur_line(behind + y * b.w, b.w, 1, 6, scratch);
        for (int x = 0; x < b.w; ++x) blur_line(behind + x, b.h, b.w, 6, scratch);
    }
    for (int y = 0; y < b.h; ++y)
        for (int x = 0; x < b.w; ++x) {
            const unsigned part = coverage(b, radius, radius, b.x + x, b.y + y);
            if (part)
                put(c, b.x + x, b.y + y,
                    (behind[y * b.w + x] & 0x00ffffffU) | ((255U * part / 16U) << 24));
        }
    static const struct stop tint[] = {
        {0, THEME_RGBA(120, 166, 226, 196)}, {40, THEME_RGBA(44, 88, 156, 196)},
        {41, THEME_RGBA(26, 62, 122, 172)}, {171, THEME_RGBA(14, 34, 78, 196)},
    };
    fill_shape(c, b, radius, radius, tint, 4);
    outline_shape(c, b, radius, radius, THEME_RGBA(10, 24, 52, 220));
    outline_shape(c, (struct box){b.x + 1, b.y + 1, b.w - 2, b.h - 2}, radius - 1,
                  radius - 1, THEME_RGBA(255, 255, 255, 96));
}

/* Window frame, glossy title bar, body and close button. */
static void theme_window(Olivec_Canvas c, int x, int y, int close_hover)
{
    const struct box outer = {x, y, WINDOW_W, WINDOW_H};
    theme_shadow(c, outer, WINDOW_RADIUS);
    fill_shape(c, (struct box){x, y, WINDOW_W, TITLE_H}, WINDOW_RADIUS, 0, title_stops, 5);
    fill_shape(c, (struct box){x, y + TITLE_H, WINDOW_W, WINDOW_H - TITLE_H}, 0, 4,
               (const struct stop[]){{0, PAPER}}, 1);
    fill(c, x + 1, y + TITLE_H, WINDOW_W - 2, 1, THEME_RGB(20, 56, 104));
    fill(c, x + 1, y + TITLE_H + 1, WINDOW_W - 2, 1, THEME_RGB(255, 255, 255));
    outline_shape(c, outer, WINDOW_RADIUS, 4, FRAME_DARK);
    fill(c, x + WINDOW_RADIUS, y + 1, WINDOW_W - 2 * WINDOW_RADIUS, 1,
         THEME_RGBA(255, 255, 255, 140));
    theme_button(c, window_close_box(x, y), close_stops, 4, 5, close_hover, 0);
}

static void theme_taskbar(Olivec_Canvas c)
{
    fill_shape(c, (struct box){0, TASK_Y, SCREEN_W, TASK_H}, 0, 0, task_stops, 5);
    /* The clock sits in a sunken tray. */
    fill_shape(c, clock_tray_box, 6, 6,
               (const struct stop[]){{0, THEME_RGBA(0, 8, 26, 96)}}, 1);
    bevel(c, clock_tray_box, 1);
}

/* Parabolic sine: the result is within -1024..1024, with the given period. */
static int wave(int t, int period)
{
    int phase = t % period;
    if (phase < 0) phase += period;
    const int half = period / 2, u = phase % half;
    const int v = (int)(4096L * u * (half - u) / ((long)half * half));
    return phase < half ? v : -v;
}

static void dune(Olivec_Canvas c, int base, int swell, int period, int shift,
                 u32 top, u32 bottom, u32 crest)
{
    for (int x = 0; x < SCREEN_W; ++x) {
        const int ridge = base - swell * wave(x + shift, period) / 1024
                        - swell * wave(x * 3 + shift, period) / 4096;
        for (int y = ridge; y < SCREEN_H; ++y) {
            const int depth = y - ridge;
            put(c, x, y, mix(top, bottom, depth > 160 ? 160 : depth, 160));
            if (depth < 3) put(c, x, y, (crest & 0x00ffffffU) |
                                          ((channel(crest, 24) * (unsigned)(3 - depth) / 3U) << 24));
        }
    }
}

/* A night sky over dunes, drawn once. The same image on every boot. */
static void theme_wallpaper(Olivec_Canvas c)
{
    for (int y = 0; y < SCREEN_H; ++y)
        fill(c, 0, y, SCREEN_W, 1, THEME_RGB(14 + y / 48, 36 + y / 16, 68 + y / 8));
    const int moon_x = 826, moon_y = 132;
    for (int y = 0; y < 420; ++y)
        for (int x = 540; x < SCREEN_W; ++x) {
            const int dx = x - moon_x, dy = y - moon_y;
            const int d = (int)isqrt((unsigned)(dx * dx + dy * dy));
            if (d < 250)
                put(c, x, y, THEME_RGBA(150, 186, 255,
                    (unsigned)(88 * (250 - d) * (250 - d) / (250 * 250))));
            const int bite = (dx - 17) * (dx - 17) + (dy + 11) * (dy + 11);
            if (d <= 34 && bite > 31 * 31)
                put(c, x, y, THEME_RGBA(255, 240, 208, d == 34 ? 128 : 255));
        }
    u32 seed = 0x48414444U;
    for (int i = 0; i < 170; ++i) {
        seed = seed * 1664525U + 1013904223U;
        const int x = (int)((seed >> 8) % SCREEN_W);
        seed = seed * 1664525U + 1013904223U;
        const int y = (int)((seed >> 8) % 450U);
        const unsigned glow = 70U + (seed >> 24) % 150U;
        put(c, x, y, THEME_RGBA(235, 243, 255, glow));
        if (glow > 185U) {
            put(c, x - 1, y, THEME_RGBA(235, 243, 255, glow / 3U));
            put(c, x + 1, y, THEME_RGBA(235, 243, 255, glow / 3U));
            put(c, x, y - 1, THEME_RGBA(235, 243, 255, glow / 3U));
            put(c, x, y + 1, THEME_RGBA(235, 243, 255, glow / 3U));
        }
    }
    dune(c, 540, 38, 760, 90, THEME_RGB(66, 78, 128), THEME_RGB(36, 52, 100),
         THEME_RGBA(190, 180, 214, 120));
    dune(c, 606, 46, 600, 430, THEME_RGB(82, 66, 100), THEME_RGB(40, 36, 76),
         THEME_RGBA(240, 188, 150, 140));
    dune(c, 668, 30, 920, 700, THEME_RGB(52, 40, 70), THEME_RGB(20, 22, 48),
         THEME_RGBA(255, 196, 120, 150));
}

#endif
