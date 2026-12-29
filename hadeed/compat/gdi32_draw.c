/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * gdi32 and the drawing half of user32: device contexts, pens, brushes,
 * bitmaps, shapes and text. Everything is drawn as clipped horizontal spans
 * on the screen or in a 32-bit bitmap, with integers only. There is one text
 * face; a font object records what was asked for and changes nothing. */
#include "user32_internal.h"

#define GDI_MAX_DCS      64U
#define GDI_MAX_OBJECTS  256U
#define GDI_MAX_SAVED    16U
#define GDI_FREE_BUFFERS 16U
#define GDI_MAX_POINTS   256
#define GDI_MAX_SIDE     4096
#define ROW_PIXELS       4096
#define TAG_OBJECT       0x3000U
#define TAG_DC           0x4000U
#define TAG_STOCK        0x5000U
#define TAG_SYS_BRUSH    0x5100U
#define TAG_NO_BITMAP    0x5200U
#define CLR_INVALID_     0xFFFFFFFFU
/* One layout call takes at most TEXT_MAX (128) characters. */
#define TEXT_RUN_CHARS   120U
#define LINE_BYTES       512U

#define ROP_SRCAND    0x008800C6U
#define ROP_SRCPAINT  0x00EE0086U
#define ROP_SRCINVERT 0x00660046U
#define ROP_NOTSRC    0x00330008U
#define ROP_BLACKNESS 0x00000042U
#define ROP_WHITENESS 0x00FF0062U
#define ROP_PATCOPY   0x00F00021U

typedef enum { OBJ_NONE = 0, OBJ_BRUSH, OBJ_BITMAP, OBJ_PEN, OBJ_FONT } obj_kind_t;

typedef struct {
    obj_kind_t kind;
    uint32_t   gen;
    uint32_t   abgr;
    int        hollow;      /* NULL_BRUSH, NULL_PEN */
    int        width, style;
    int        w, h, flip;
    uint32_t  *pixels;
    size_t     bytes;
} gdi_obj_t;

typedef enum { DC_NONE = 0, DC_SCREEN, DC_MEMORY } dc_kind_t;

typedef struct {
    dc_kind_t       kind;
    uint32_t        gen;
    win32_hwnd_t    hwnd;
    u32_box_t       clip;   /* in client coordinates */
    uint32_t        fg_abgr, bg_abgr, dc_brush, dc_pen;
    int             bk_mode, align, x, y, org_x, org_y;
    win32_hgdiobj_t brush, pen, font, bitmap;
} gdi_dc_t;

static gdi_obj_t g_objs[GDI_MAX_OBJECTS];
static gdi_dc_t  g_dcs[GDI_MAX_DCS];
static struct { uint32_t slot; gdi_dc_t dc; } g_saved[GDI_MAX_SAVED];
static unsigned  g_saved_count;
static struct { uint32_t *pixels; size_t bytes; } g_free[GDI_FREE_BUFFERS];
static uint32_t  g_row[ROW_PIXELS], g_row2[ROW_PIXELS];

/* COLORREFs, in Hadeed's light theme. */
static const uint32_t g_sys_colors[U32_SYS_COLORS] = {
    0xC8C8C8, 0x3A2E24, 0xFFFFFF, 0xF3F3F3, 0xFFFFFF, 0xFFFFFF, 0xB4B4B4, 0x1B1B1B,
    0x1B1B1B, 0x1B1B1B, 0xD0D0D0, 0xD0D0D0, 0xF3F3F3, 0x0847B5, 0xFFFFFF, 0xF3F3F3,
    0xC4C4C4, 0x8A8A8A, 0x1B1B1B, 0x6E6E6E, 0xFFFFFF, 0x6E6E6E, 0xE5E5E5, 0x1B1B1B,
    0xFFFFFF, 0xF3F3F3, 0x0847B5, 0xFFFFFF, 0xF3F3F3, 0x0847B5, 0xF3F3F3,
};

static win32_runtime_t *rt_now(void) { return win32_runtime_active(); }
static const win32_platform_hooks_t *hooks_now(void)
{
    const win32_runtime_t *rt = rt_now();
    return rt != NULL ? rt->hooks : NULL;
}
static uint64_t fail(uint32_t error)
{
    win32_set_last_error(rt_now(), error);
    return 0ULL;
}

uint32_t gdi_abgr(uint32_t cref) { return (cref & 0x00FFFFFFU) | 0xFF000000U; }
static uint32_t swap_rb(uint32_t c) { return (c & 0xFF00FF00U) | ((c >> 16) & 0xFFU) | ((c & 0xFFU) << 16); }
uint32_t gdi_sys_color(unsigned index) { return index < U32_SYS_COLORS ? g_sys_colors[index] : 0U; }
uint64_t gdi_sys_brush(unsigned index) { return index < U32_SYS_COLORS ? TAG_SYS_BRUSH + index : 0ULL; }

static const gdi_obj_t *stock_object(uint64_t h)
{
    static const uint32_t brushes[5] = { 0xFFFFFFFFU, 0xFFC0C0C0U, 0xFF808080U, 0xFF404040U, 0xFF000000U };
    static gdi_obj_t o;
    memset(&o, 0, sizeof o);
    if (h >= TAG_SYS_BRUSH && h < TAG_SYS_BRUSH + U32_SYS_COLORS) {
        o.kind = OBJ_BRUSH;
        o.abgr = gdi_abgr(g_sys_colors[h - TAG_SYS_BRUSH]);
        return &o;
    }
    if (h < TAG_STOCK || h > TAG_STOCK + 19U) return NULL;
    const unsigned i = (unsigned)(h - TAG_STOCK);
    if (i <= 4U) { o.kind = OBJ_BRUSH; o.abgr = brushes[i]; }
    else if (i == 5U) { o.kind = OBJ_BRUSH; o.hollow = 1; }
    else if (i == 6U || i == 7U) { o.kind = OBJ_PEN; o.width = 1; o.abgr = i == 6U ? 0xFFFFFFFFU : 0xFF000000U; }
    else if (i == 8U) { o.kind = OBJ_PEN; o.hollow = 1; }
    else if (i == 18U) { o.kind = OBJ_BRUSH; o.style = 1; }   /* DC_BRUSH: colour in the DC */
    else if (i == 19U) { o.kind = OBJ_PEN; o.width = 1; o.style = -1; }
    else if (i >= 10U && i <= 17U && i != 15U) o.kind = OBJ_FONT;
    else return NULL;
    return &o;
}

static gdi_obj_t *own_object(uint64_t h)
{
    const uint64_t low = h & 0xFFFFULL;
    if (low < TAG_OBJECT || low >= TAG_OBJECT + GDI_MAX_OBJECTS) return NULL;
    gdi_obj_t *o = &g_objs[low - TAG_OBJECT];
    return o->kind != OBJ_NONE && (uint64_t)o->gen == (h >> 16) ? o : NULL;
}

static const gdi_obj_t *any_object(uint64_t h)
{
    const gdi_obj_t *o = own_object(h);
    return o != NULL ? o : stock_object(h);
}

static uint64_t new_object(gdi_obj_t **out, obj_kind_t kind)
{
    for (uint32_t i = 0U; i < GDI_MAX_OBJECTS; ++i) {
        if (g_objs[i].kind == OBJ_NONE) {
            const uint32_t gen = g_objs[i].gen;
            memset(&g_objs[i], 0, sizeof g_objs[i]);
            g_objs[i].gen = gen;
            g_objs[i].kind = kind;
            *out = &g_objs[i];
            return ((uint64_t)gen << 16) | (TAG_OBJECT + i);
        }
    }
    return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
}

static gdi_dc_t *resolve_dc(win32_hdc_t hdc)
{
    const uint64_t low = hdc & 0xFFFFULL;
    if (low < TAG_DC || low >= TAG_DC + GDI_MAX_DCS) return NULL;
    gdi_dc_t *dc = &g_dcs[low - TAG_DC];
    return dc->kind != DC_NONE && (uint64_t)dc->gen == (hdc >> 16) ? dc : NULL;
}

static win32_hdc_t new_dc(dc_kind_t kind, win32_hwnd_t hwnd)
{
    for (uint32_t i = 0U; i < GDI_MAX_DCS; ++i) {
        gdi_dc_t *dc = &g_dcs[i];
        if (dc->kind != DC_NONE) continue;
        const uint32_t gen = dc->gen;
        memset(dc, 0, sizeof *dc);
        dc->gen = gen;
        dc->kind = kind;
        dc->hwnd = hwnd;
        dc->clip = (u32_box_t){ -0x8000, -0x8000, 0x7FFF, 0x7FFF };
        dc->fg_abgr = dc->dc_pen = 0xFF000000U;
        dc->bg_abgr = dc->dc_brush = 0xFFFFFFFFU;
        dc->bk_mode = WIN32_OPAQUE;
        dc->brush = TAG_STOCK + 0U;
        dc->pen = TAG_STOCK + 7U;
        dc->font = TAG_STOCK + 13U;
        dc->bitmap = kind == DC_MEMORY ? TAG_NO_BITMAP : 0ULL;
        return ((uint64_t)gen << 16) | (TAG_DC + i);
    }
    return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
}

win32_hdc_t gdi_window_dc(win32_hwnd_t hwnd, const u32_box_t *clip)
{
    const win32_hdc_t hdc = new_dc(DC_SCREEN, hwnd);
    if (hdc != 0ULL && clip != NULL) resolve_dc(hdc)->clip = *clip;
    return hdc;
}

void gdi_free_dc(win32_hdc_t hdc)
{
    gdi_dc_t *dc = resolve_dc(hdc);
    if (dc == NULL) return;
    dc->kind = DC_NONE;
    ++dc->gen;
}

void gdi_reset(void)
{
    memset(g_objs, 0, sizeof g_objs);
    memset(g_dcs, 0, sizeof g_dcs);
    memset(g_free, 0, sizeof g_free);
    g_saved_count = 0U;
    for (uint32_t i = 0U; i < GDI_MAX_OBJECTS; ++i) g_objs[i].gen = 1U;
    for (uint32_t i = 0U; i < GDI_MAX_DCS; ++i) g_dcs[i].gen = 1U;
}

uint32_t gdi_text_color(win32_hdc_t hdc)
{
    const gdi_dc_t *dc = resolve_dc(hdc);
    return dc != NULL ? dc->fg_abgr : 0xFF000000U;
}

void gdi_set_colors(win32_hdc_t hdc, uint32_t text_ref, uint32_t back_ref)
{
    gdi_dc_t *dc = resolve_dc(hdc);
    if (dc == NULL) return;
    dc->fg_abgr = gdi_abgr(text_ref);
    dc->bg_abgr = gdi_abgr(back_ref);
}

void gdi_transparent(win32_hdc_t hdc)
{
    gdi_dc_t *dc = resolve_dc(hdc);
    if (dc != NULL) dc->bk_mode = WIN32_TRANSPARENT;
}

static int box_and(u32_box_t *a, const u32_box_t *b)
{
    if (a->x0 < b->x0) a->x0 = b->x0;
    if (a->y0 < b->y0) a->y0 = b->y0;
    if (a->x1 > b->x1) a->x1 = b->x1;
    if (a->y1 > b->y1) a->y1 = b->y1;
    return a->x0 < a->x1 && a->y0 < a->y1;
}

static int box_same(const u32_box_t *a, const u32_box_t *b)
{
    return a->x0 == b->x0 && a->y0 == b->y0 && a->x1 == b->x1 && a->y1 == b->y1;
}

int gdi_open(win32_hdc_t hdc, gfx_t *g)
{
    static u32_box_t pieces[256];
    static unsigned piece_count;
    static win32_hdc_t piece_hdc;
    static uint32_t piece_stamp;
    static u32_box_t piece_clip;
    const gdi_dc_t *dc = resolve_dc(hdc);
    memset(g, 0, sizeof *g);
    if (dc == NULL) return 0;
    if (dc->kind == DC_MEMORY) {
        const gdi_obj_t *b = own_object(dc->bitmap);
        if (b == NULL || b->kind != OBJ_BITMAP) return 0;
        g->ox = dc->org_x;
        g->oy = dc->org_y;
        g->w = b->w;
        g->h = b->h;
        g->flip = b->flip;
        g->pixels = b->pixels;
        g->own = (u32_box_t){ 0, 0, b->w, b->h };
        g->clip = &g->own;
        g->clips = 1U;
        return 1;
    }
    g->screen = 1;
    const u32_window_t *w = u32_window(dc->hwnd);
    if (dc->hwnd != 0ULL && w == NULL) return 0;
    if (w == NULL) {
        const win32_platform_hooks_t *h = hooks_now();
        g->ox = dc->org_x;
        g->oy = dc->org_y;
        g->own = (u32_box_t){ 0, 0, h != NULL && h->fb_width != NULL ? h->fb_width(h->ctx) : 1024,
                              h != NULL && h->fb_height != NULL ? h->fb_height(h->ctx) : 768 };
        g->clip = &g->own;
        g->clips = 1U;
        return 1;
    }
    const u32_box_t client = u32_client_box(w);
    g->ox = client.x0 + dc->org_x;
    g->oy = client.y0 + dc->org_y;
    if (piece_hdc != hdc || piece_stamp != u32_layout_stamp() || !box_same(&piece_clip, &dc->clip)) {
        const u32_box_t limit = { client.x0 + dc->clip.x0, client.y0 + dc->clip.y0,
                                  client.x0 + dc->clip.x1, client.y0 + dc->clip.y1 };
        unsigned n = 0U;
        const u32_box_t *all = u32_visible_region(w, 0, &n);
        piece_count = 0U;
        for (unsigned i = 0U; i < n && piece_count < sizeof pieces / sizeof pieces[0]; ++i) {
            u32_box_t part = all[i];
            if (box_and(&part, &limit)) pieces[piece_count++] = part;
        }
        piece_hdc = hdc;
        piece_stamp = u32_layout_stamp();
        piece_clip = dc->clip;
    }
    g->clip = pieces;
    g->clips = piece_count;
    return 1;
}

/* --- Spans, shapes, text --- */

static uint32_t *mem_row(const gfx_t *g, int y)
{
    return g->pixels + (size_t)(g->flip ? g->h - 1 - y : y) * (size_t)g->w;
}

void gfx_fill(const gfx_t *g, int x0, int y0, int x1, int y1, uint32_t abgr)
{
    const win32_platform_hooks_t *h = hooks_now();
    for (unsigned i = 0U; i < g->clips; ++i) {
        u32_box_t b = { x0 + g->ox, y0 + g->oy, x1 + g->ox, y1 + g->oy };
        if (!box_and(&b, &g->clip[i])) continue;
        if (g->screen) {
            if (h != NULL && h->fb_fill_rect != NULL) h->fb_fill_rect(h->ctx, b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0, abgr);
            continue;
        }
        const uint32_t px = swap_rb(abgr);
        for (int y = b.y0; y < b.y1; ++y) {
            uint32_t *row = mem_row(g, y);
            for (int x = b.x0; x < b.x1; ++x) row[x] = px;
        }
    }
}

void gfx_frame(const gfx_t *g, int x0, int y0, int x1, int y1, uint32_t abgr)
{
    gfx_fill(g, x0, y0, x1, y0 + 1, abgr);
    gfx_fill(g, x0, y1 - 1, x1, y1, abgr);
    gfx_fill(g, x0, y0 + 1, x0 + 1, y1 - 1, abgr);
    gfx_fill(g, x1 - 1, y0 + 1, x1, y1 - 1, abgr);
}

void gdi_measure(const char *utf8, int caret, int *w, int *h, int *ascent, int *caret_x)
{
    const win32_platform_hooks_t *hk = hooks_now();
    int mw = 0, mh = 0, ma = 0, mc = 0;
    if (hk == NULL || hk->text_measure == NULL || hk->text_measure(hk->ctx, utf8, caret, &mw, &mh, &ma, &mc) != 0) {
        int chars = 0;
        for (const char *s = utf8; s[0] != '\0'; s += u32_utf8_next(s)) ++chars;
        mw = chars * 8;
        mh = 16;
        ma = 12;
        mc = (caret < 0 ? 0 : caret > chars ? chars : caret) * 8;
    }
    if (w != NULL) *w = mw;
    if (h != NULL) *h = mh;
    if (ascent != NULL) *ascent = ma;
    if (caret_x != NULL) *caret_x = mc;
}

static int text_run(const gfx_t *g, int x, int y, const u32_box_t *clip, const char *utf8, uint32_t fg)
{
    const win32_platform_hooks_t *h = hooks_now();
    int tw = 0, th = 0, ok = 1;
    gdi_measure(utf8, 0, &tw, &th, NULL, NULL);
    for (unsigned i = 0U; i < g->clips; ++i) {
        u32_box_t b = g->clip[i];
        /* Glyphs may reach a little outside their advance. */
        const u32_box_t near = { x + g->ox - 8, y + g->oy - 4, x + g->ox + tw + 8, y + g->oy + th + 4 };
        if (!box_and(&b, &near)) continue;
        if (clip != NULL) {
            const u32_box_t c = { clip->x0 + g->ox, clip->y0 + g->oy, clip->x1 + g->ox, clip->y1 + g->oy };
            if (!box_and(&b, &c)) continue;
        }
        if (g->screen) {
            if (h == NULL || h->fb_text_out == NULL ||
                h->fb_text_out(h->ctx, x + g->ox, y + g->oy, b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0, utf8, fg, 0U, 0) != 0) ok = 0;
        } else if (h == NULL || h->mem_text_out == NULL ||
                   h->mem_text_out(h->ctx, mem_row(g, 0), g->flip ? -g->w : g->w, x + g->ox, y + g->oy,
                                   b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0, utf8, fg) != 0) {
            ok = 0;
        }
    }
    return ok;
}

static int text_all(const gfx_t *g, int x, int y, const u32_box_t *clip, const char *utf8, uint32_t fg)
{
    char run[LINE_BYTES];
    int ok = 1;
    while (utf8[0] != '\0') {
        size_t n = 0U;
        for (size_t chars = 0U, step; chars < TEXT_RUN_CHARS && (step = u32_utf8_next(utf8 + n)) != 0U &&
                                      n + step < sizeof run; ++chars) n += step;
        for (size_t i = 0U; i < n; ++i) run[i] = utf8[i];
        run[n] = '\0';
        ok &= text_run(g, x, y, clip, run, fg);
        utf8 += n;
        if (utf8[0] != '\0') {
            int w = 0;
            gdi_measure(run, 0, &w, NULL, NULL, NULL);
            x += w;
        }
    }
    return ok;
}

void gfx_text(const gfx_t *g, int x, int y, const u32_box_t *clip, const char *utf8, uint32_t fg)
{
    (void)text_all(g, x, y, clip, utf8, fg);
}

/* The colour of a DC's brush or pen; 0 when it draws nothing. */
static int ink_of(const gdi_dc_t *dc, uint64_t handle, obj_kind_t kind, uint32_t *abgr)
{
    const gdi_obj_t *o = any_object(handle);
    if (o == NULL || o->kind != kind || o->hollow) return 0;
    *abgr = kind == OBJ_BRUSH && o->style == 1 ? dc->dc_brush : kind == OBJ_PEN && o->style == -1 ? dc->dc_pen : o->abgr;
    return 1;
}

int gdi_fill_with_brush(const gfx_t *g, int x0, int y0, int x1, int y1, uint64_t brush, int sys_ok)
{
    /* COLOR_xxx + 1 stands for a system brush, here as in WNDCLASS. */
    if (sys_ok && brush >= 1ULL && brush <= U32_SYS_COLORS) brush = gdi_sys_brush((unsigned)brush - 1U);
    const gdi_obj_t *o = any_object(brush);
    if (o == NULL || o->kind != OBJ_BRUSH) return 0;
    if (!o->hollow && x0 < x1 && y0 < y1) gfx_fill(g, x0, y0, x1, y1, o->style == 1 ? 0xFFFFFFFFU : o->abgr);
    return 1;
}

static uint64_t isqrt(uint64_t v)
{
    uint64_t r = 0U, bit = 1ULL << 62;
    while (bit > v) bit >>= 2;
    for (; bit != 0U; bit >>= 2) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
    }
    return r;
}

/* Pixels missing at each end of row y of a w by h box whose corners are
 * quarters of an ew by eh ellipse. */
static int corner_inset(int y, int h, int ew, int eh)
{
    if (ew <= 0 || eh <= 0) return 0;
    if (y >= h - eh / 2) y = h - 1 - y;
    if (y < 0 || y >= (eh + 1) / 2) return 0;
    const int64_t dy = eh - 2 * y - 1;
    const int64_t half = (int64_t)isqrt((uint64_t)ew * (uint64_t)ew * (uint64_t)((int64_t)eh * eh - dy * dy) /
                                        ((uint64_t)eh * (uint64_t)eh));
    return (int)((ew - half) / 2);
}

static uint64_t round_shape(const uint64_t *a, int ew, int eh)
{
    gfx_t g;
    const gdi_dc_t *dc = resolve_dc(a[0]);
    int x0 = (int32_t)a[1], y0 = (int32_t)a[2], x1 = (int32_t)a[3], y1 = (int32_t)a[4];
    if (dc == NULL || !gdi_open(a[0], &g)) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (x0 > x1) { const int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { const int t = y0; y0 = y1; y1 = t; }
    if (ew < 0) { ew = x1 - x0; eh = y1 - y0; }
    const gdi_obj_t *pen_object = any_object(dc->pen);
    int pen = pen_object != NULL ? pen_object->width : 0;
    uint32_t line = 0U, body = 0U;
    const int has_line = ink_of(dc, dc->pen, OBJ_PEN, &line);
    const int has_body = ink_of(dc, dc->brush, OBJ_BRUSH, &body);
    if (!has_line) pen = 0;
    else if (pen < 1) pen = 1;
    if (pen > 1) { x0 -= pen / 2; y0 -= pen / 2; x1 += (pen - 1) / 2; y1 += (pen - 1) / 2; ew = ew ? ew + pen - 1 : 0; eh = eh ? eh + pen - 1 : 0; }
    const int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w > 2 * GDI_MAX_SIDE || h > 2 * GDI_MAX_SIDE) return WIN32_TRUE;
    if (ew > w) ew = w;
    if (eh > h) eh = h;
    const int iw = w - 2 * pen, ih = h - 2 * pen;
    const int iew = ew > 2 * pen ? ew - 2 * pen : 0, ieh = eh > 2 * pen ? eh - 2 * pen : 0;
    for (int y = 0; y < h; ++y) {
        const int out = corner_inset(y, h, ew, eh);
        const int l = x0 + out, r = x1 - out;
        if (y < pen || y >= h - pen || iw <= 0) {
            if (has_line) gfx_fill(&g, l, y0 + y, r, y0 + y + 1, line);
            continue;
        }
        const int in = pen + corner_inset(y - pen, ih, iew, ieh);
        if (has_line) {
            const int il = x0 + in > r ? r : x0 + in, ir = x1 - in < l ? l : x1 - in;
            gfx_fill(&g, l, y0 + y, il, y0 + y + 1, line);
            gfx_fill(&g, ir, y0 + y, r, y0 + y + 1, line);
        }
        if (has_body && x0 + in < x1 - in) gfx_fill(&g, x0 + in, y0 + y, x1 - in, y0 + y + 1, body);
    }
    return WIN32_TRUE;
}

static uint64_t gdi_Rectangle(const uint64_t *a) { return round_shape(a, 0, 0); }
static uint64_t gdi_Ellipse(const uint64_t *a) { return round_shape(a, -1, -1); }
static uint64_t gdi_RoundRect(const uint64_t *a)
{
    const int ew = (int32_t)a[5], eh = (int32_t)a[6];
    return round_shape(a, ew < 0 ? -ew : ew, eh < 0 ? -eh : eh);
}

/* A line without its last point, as GDI draws it. */
static void line_to(const gfx_t *g, const gdi_dc_t *dc, int x0, int y0, int x1, int y1)
{
    const gdi_obj_t *p = any_object(dc->pen);
    uint32_t color = 0U;
    if (p == NULL || !ink_of(dc, dc->pen, OBJ_PEN, &color)) return;
    const int width = p->width < 1 ? 1 : p->width, back = width / 2;
    /* On and off lengths of PS_DASH, PS_DOT, PS_DASHDOT and PS_DASHDOTDOT. */
    static const uint8_t dash[5][6] = { { 0 }, { 18, 6 }, { 3, 3 }, { 9, 6, 3, 6 }, { 9, 3, 3, 3, 3, 3 } };
    const int style = width == 1 && p->style >= 1 && p->style <= 4 ? p->style : 0;
    const int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
    if (dx > 4 * GDI_MAX_SIDE || dy > 4 * GDI_MAX_SIDE) return;
    if (style == 0 && dy == 0 && dx != 0) {
        const int l = x0 < x1 ? x0 : x1 + 1;
        gfx_fill(g, l - back, y0 - back, l + dx - back + width - 1, y0 - back + width, color);
        return;
    }
    if (style == 0 && dx == 0 && dy != 0) {
        const int t = y0 < y1 ? y0 : y1 + 1;
        gfx_fill(g, x0 - back, t - back, x0 - back + width, t + dy - back + width - 1, color);
        return;
    }
    const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy, step = 0, part = 0;
    while (x0 != x1 || y0 != y1) {
        if (style == 0 || (part & 1) == 0) gfx_fill(g, x0 - back, y0 - back, x0 - back + width, y0 - back + width, color);
        if (style != 0 && ++step >= dash[style][part]) {
            step = 0;
            if (++part >= 6 || dash[style][part] == 0) part = 0;
        }
        const int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

static uint64_t gdi_MoveToEx(const uint64_t *a)
{
    gdi_dc_t *dc = resolve_dc(a[0]);
    WIN32_POINT *old = (WIN32_POINT *)(uintptr_t)a[3];
    if (dc == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (old != NULL) { old->x = dc->x; old->y = dc->y; }
    dc->x = (int32_t)a[1];
    dc->y = (int32_t)a[2];
    return WIN32_TRUE;
}

static uint64_t gdi_LineTo(const uint64_t *a)
{
    gfx_t g;
    gdi_dc_t *dc = resolve_dc(a[0]);
    if (dc == NULL || !gdi_open(a[0], &g)) return fail(WIN32_ERROR_INVALID_HANDLE);
    line_to(&g, dc, dc->x, dc->y, (int32_t)a[1], (int32_t)a[2]);
    dc->x = (int32_t)a[1];
    dc->y = (int32_t)a[2];
    return WIN32_TRUE;
}

static uint64_t gdi_Polyline(const uint64_t *a)
{
    gfx_t g;
    const gdi_dc_t *dc = resolve_dc(a[0]);
    const WIN32_POINT *p = (const WIN32_POINT *)(uintptr_t)a[1];
    const int n = (int32_t)a[2];
    if (dc == NULL || !gdi_open(a[0], &g)) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (p == NULL || n < 2) return fail(WIN32_ERROR_INVALID_PARAMETER);
    for (int i = 1; i < n; ++i) line_to(&g, dc, p[i - 1].x, p[i - 1].y, p[i].x, p[i].y);
    return WIN32_TRUE;
}

static uint64_t gdi_Polygon(const uint64_t *a)
{
    gfx_t g;
    static int cross[GDI_MAX_POINTS];
    const gdi_dc_t *dc = resolve_dc(a[0]);
    const WIN32_POINT *p = (const WIN32_POINT *)(uintptr_t)a[1];
    const int n = (int32_t)a[2];
    uint32_t body = 0U;
    if (dc == NULL || !gdi_open(a[0], &g)) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (p == NULL || n < 2 || n > GDI_MAX_POINTS) return fail(WIN32_ERROR_INVALID_PARAMETER);
    int top = p[0].y, bottom = p[0].y;
    for (int i = 0; i < n; ++i) {
        if (p[i].x < -GDI_MAX_SIDE * 4 || p[i].x > GDI_MAX_SIDE * 4 || p[i].y < -GDI_MAX_SIDE * 4 || p[i].y > GDI_MAX_SIDE * 4)
            return fail(WIN32_ERROR_INVALID_PARAMETER);
        if (p[i].y < top) top = p[i].y;
        if (p[i].y > bottom) bottom = p[i].y;
    }
    if (ink_of(dc, dc->brush, OBJ_BRUSH, &body)) {
        for (int y = top; y < bottom; ++y) {
            int c = 0;
            for (int i = 0; i < n; ++i) {
                WIN32_POINT u = p[i], v = p[(i + 1) % n];
                if (u.y == v.y) continue;
                if (u.y > v.y) { const WIN32_POINT t = u; u = v; v = t; }
                if (y < u.y || y >= v.y) continue;
                const int64_t num = (int64_t)(2 * (y - u.y) + 1) * (v.x - u.x), den = 2 * (int64_t)(v.y - u.y);
                int x = u.x + (int)(num >= 0 ? (num + den / 2) / den : -((-num + den / 2) / den));
                int k = c++;
                for (; k > 0 && cross[k - 1] > x; --k) cross[k] = cross[k - 1];
                cross[k] = x;
            }
            for (int i = 0; i + 1 < c; i += 2) gfx_fill(&g, cross[i], y, cross[i + 1], y + 1, body);
        }
    }
    for (int i = 0; i < n; ++i) line_to(&g, dc, p[i].x, p[i].y, p[(i + 1) % n].x, p[(i + 1) % n].y);
    return WIN32_TRUE;
}

static uint64_t gdi_SetPixel(const uint64_t *a)
{
    gfx_t g;
    if (!gdi_open(a[0], &g)) { (void)fail(WIN32_ERROR_INVALID_HANDLE); return CLR_INVALID_; }
    const int x = (int32_t)a[1], y = (int32_t)a[2];
    gfx_fill(&g, x, y, x + 1, y + 1, gdi_abgr((uint32_t)a[3]));
    return (uint32_t)a[3] & 0x00FFFFFFU;
}

static uint64_t gdi_GetPixel(const uint64_t *a)
{
    gfx_t g;
    const win32_platform_hooks_t *h = hooks_now();
    if (!gdi_open(a[0], &g)) { (void)fail(WIN32_ERROR_INVALID_HANDLE); return CLR_INVALID_; }
    const int x = (int32_t)a[1] + g.ox, y = (int32_t)a[2] + g.oy;
    for (unsigned i = 0U; i < g.clips; ++i) {
        const u32_box_t *c = &g.clip[i];
        if (x < c->x0 || x >= c->x1 || y < c->y0 || y >= c->y1) continue;
        uint32_t px = 0U;
        if (!g.screen) px = mem_row(&g, y)[x];
        else if (h != NULL && h->fb_read_row != NULL) h->fb_read_row(h->ctx, x, y, 1, &px);
        else break;
        return swap_rb(px) & 0x00FFFFFFU;
    }
    return CLR_INVALID_;
}

/* --- Objects --- */

static uint64_t gdi_CreateSolidBrush(const uint64_t *a)
{
    gdi_obj_t *o = NULL;
    const uint64_t h = new_object(&o, OBJ_BRUSH);
    if (h != 0ULL) o->abgr = gdi_abgr((uint32_t)a[0]);
    return h;
}

static uint64_t gdi_CreatePen(const uint64_t *a)
{
    gdi_obj_t *o = NULL;
    const int style = (int32_t)a[0], width = (int32_t)a[1];
    if (style < 0 || style > 6) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const uint64_t h = new_object(&o, OBJ_PEN);
    if (h == 0ULL) return 0ULL;
    o->hollow = style == 5;                    /* PS_NULL */
    o->style = style == 6 ? 0 : style;         /* PS_INSIDEFRAME draws as solid */
    o->width = width < 1 ? 1 : width > 256 ? 256 : width;
    o->abgr = gdi_abgr((uint32_t)a[2]);
    return h;
}

static uint64_t gdi_CreateFont(const uint64_t *a)
{
    gdi_obj_t *o = NULL;
    const uint64_t h = new_object(&o, OBJ_FONT);
    if (h != 0ULL) { o->h = (int32_t)a[0]; o->width = (int32_t)a[4]; }
    return h;
}

static uint64_t gdi_CreateFontIndirect(const uint64_t *a)
{
    const int32_t *lf = (const int32_t *)(uintptr_t)a[0];   /* lfHeight ... lfWeight are LONGs 0 to 4 */
    if (lf == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const uint64_t args[5] = { (uint64_t)(int64_t)lf[0], 0ULL, 0ULL, 0ULL, (uint64_t)(int64_t)lf[4] };
    return gdi_CreateFont(args);
}

/* Pool memory is never returned, so a deleted bitmap's pixels wait here for
 * the next one: a paint handler makes and deletes one every time. */
static uint32_t *take_pixels(size_t bytes, size_t *got)
{
    unsigned best = GDI_FREE_BUFFERS;
    for (unsigned i = 0U; i < GDI_FREE_BUFFERS; ++i)
        if (g_free[i].pixels != NULL && g_free[i].bytes >= bytes && (best == GDI_FREE_BUFFERS || g_free[i].bytes < g_free[best].bytes)) best = i;
    if (best != GDI_FREE_BUFFERS) {
        uint32_t *p = g_free[best].pixels;
        *got = g_free[best].bytes;
        g_free[best].pixels = NULL;
        return p;
    }
    void *buf = NULL;
    const win32_runtime_t *rt = rt_now();
    if (rt == NULL || rt->pool == NULL || mem_pool_alloc(rt->pool, bytes, 16U, &buf) != ERR_OK) return NULL;
    *got = bytes;
    return (uint32_t *)buf;
}

static void give_pixels(uint32_t *pixels, size_t bytes)
{
    unsigned slot = 0U;
    for (unsigned i = 0U; i < GDI_FREE_BUFFERS; ++i) {
        if (g_free[i].pixels == NULL) { slot = i; break; }
        if (g_free[i].bytes < g_free[slot].bytes) slot = i;
    }
    if (g_free[slot].pixels != NULL && g_free[slot].bytes >= bytes) return;
    g_free[slot].pixels = pixels;
    g_free[slot].bytes = bytes;
}

static uint64_t new_bitmap(int w, int h, int flip, const void *bits, uint32_t **out_pixels)
{
    gdi_obj_t *o = NULL;
    if (w <= 0 || h <= 0 || w > GDI_MAX_SIDE || h > GDI_MAX_SIDE) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const size_t bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
    const uint64_t handle = new_object(&o, OBJ_BITMAP);
    if (handle == 0ULL) return 0ULL;
    o->pixels = take_pixels(bytes, &o->bytes);
    if (o->pixels == NULL) {
        o->kind = OBJ_NONE;
        return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
    }
    o->w = w;
    o->h = h;
    o->flip = flip;
    if (bits != NULL) memcpy(o->pixels, bits, bytes);
    else memset(o->pixels, 0, bytes);
    if (out_pixels != NULL) *out_pixels = o->pixels;
    win32_set_last_error(rt_now(), WIN32_ERROR_SUCCESS);
    return handle;
}

static uint64_t gdi_CreateBitmap(const uint64_t *a)
{
    if ((uint32_t)a[2] != 1U || (uint32_t)a[3] != 32U) return fail(WIN32_ERROR_INVALID_PARAMETER);
    return new_bitmap((int32_t)a[0], (int32_t)a[1], 0, (const void *)(uintptr_t)a[4], NULL);
}

static uint64_t gdi_CreateCompatibleBitmap(const uint64_t *a)
{
    if (resolve_dc(a[0]) == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    return new_bitmap((int32_t)a[1], (int32_t)a[2], 0, NULL, NULL);
}

typedef struct {
    uint32_t biSize;
    int32_t  biWidth, biHeight;
    uint16_t biPlanes, biBitCount;
    uint32_t biCompression, biSizeImage;
    int32_t  biXPelsPerMeter, biYPelsPerMeter;
    uint32_t biClrUsed, biClrImportant;
} dib_header_t;

/* 32 bits a pixel only: the section's memory is the bitmap itself. */
static uint64_t gdi_CreateDIBSection(const uint64_t *a)
{
    const dib_header_t *bi = (const dib_header_t *)(uintptr_t)a[1];
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    uint32_t *pixels = NULL;
    if (out != NULL) *out = 0ULL;
    if (bi == NULL || bi->biSize < sizeof *bi || a[4] != 0ULL || bi->biHeight == INT32_MIN) return fail(WIN32_ERROR_INVALID_PARAMETER);
    if (bi->biBitCount != 32U || (bi->biCompression != 0U && bi->biCompression != 3U)) return fail(WIN32_ERROR_NOT_SUPPORTED);
    const uint64_t h = new_bitmap(bi->biWidth, bi->biHeight < 0 ? -bi->biHeight : bi->biHeight, bi->biHeight > 0, NULL, &pixels);
    if (h != 0ULL && out != NULL) *out = (uint64_t)(uintptr_t)pixels;
    return h;
}

static uint64_t gdi_SelectObject(const uint64_t *a)
{
    gdi_dc_t *dc = resolve_dc(a[0]);
    uint64_t prev = 0ULL;
    if (dc != NULL && a[1] == TAG_NO_BITMAP && dc->kind == DC_MEMORY) {
        prev = dc->bitmap;
        dc->bitmap = a[1];
        return prev;
    }
    const gdi_obj_t *o = any_object(a[1]);
    if (dc == NULL || o == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    switch (o->kind) {
    case OBJ_BRUSH: prev = dc->brush; dc->brush = a[1]; break;
    case OBJ_PEN:   prev = dc->pen;   dc->pen = a[1];   break;
    case OBJ_FONT:  prev = dc->font;  dc->font = a[1];  break;
    case OBJ_BITMAP:
        if (dc->kind != DC_MEMORY) return fail(WIN32_ERROR_INVALID_PARAMETER);
        prev = dc->bitmap;
        dc->bitmap = a[1];
        break;
    default: break;
    }
    return prev;
}

static uint64_t gdi_DeleteObject(const uint64_t *a)
{
    gdi_obj_t *o = own_object(a[0]);
    if (o == NULL) {
        if (stock_object(a[0]) != NULL) return WIN32_TRUE;   /* deleting a stock object does nothing */
        return fail(WIN32_ERROR_INVALID_HANDLE);
    }
    if (o->kind == OBJ_BITMAP) give_pixels(o->pixels, o->bytes);
    o->kind = OBJ_NONE;
    o->pixels = NULL;
    ++o->gen;
    return WIN32_TRUE;
}

static uint64_t gdi_GetStockObject(const uint64_t *a)
{
    const uint64_t h = TAG_STOCK + (uint32_t)a[0];
    return (uint32_t)a[0] <= 19U && stock_object(h) != NULL ? h : 0ULL;
}

static uint64_t gdi_GetObject(const uint64_t *a)
{
    const gdi_obj_t *o = any_object(a[0]);
    if (o == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    struct { int32_t type, w, h, row; uint16_t planes, bpp; uint32_t pad; uint64_t bits; } b;
    if (o->kind != OBJ_BITMAP) return fail(WIN32_ERROR_NOT_SUPPORTED);
    if (a[2] == 0ULL) return sizeof b;
    if ((int32_t)a[1] < (int32_t)sizeof b) return fail(WIN32_ERROR_INVALID_PARAMETER);
    memset(&b, 0, sizeof b);
    b.w = o->w;
    b.h = o->h;
    b.row = o->w * 4;
    b.planes = 1U;
    b.bpp = 32U;
    b.bits = (uint64_t)(uintptr_t)o->pixels;
    memcpy((void *)(uintptr_t)a[2], &b, sizeof b);
    return sizeof b;
}

/* --- Device contexts --- */

static uint64_t gdi_CreateCompatibleDC(const uint64_t *a) { (void)a; return new_dc(DC_MEMORY, 0ULL); }

static uint64_t gdi_DeleteDC(const uint64_t *a)
{
    const gdi_dc_t *dc = resolve_dc(a[0]);
    if (dc == NULL || dc->kind != DC_MEMORY) return WIN32_FALSE;
    gdi_free_dc(a[0]);
    return WIN32_TRUE;
}

static uint64_t gdi_SaveDC(const uint64_t *a)
{
    const gdi_dc_t *dc = resolve_dc(a[0]);
    if (dc == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (g_saved_count == GDI_MAX_SAVED) return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
    const uint32_t slot = (uint32_t)(a[0] & 0xFFFFU);
    uint64_t depth = 1ULL;
    for (unsigned i = 0U; i < g_saved_count; ++i) depth += g_saved[i].slot == slot && g_saved[i].dc.gen == dc->gen;
    g_saved[g_saved_count].slot = slot;
    g_saved[g_saved_count++].dc = *dc;
    return depth;
}

static uint64_t gdi_RestoreDC(const uint64_t *a)
{
    gdi_dc_t *dc = resolve_dc(a[0]);
    int level = (int32_t)a[1], depth = 0;
    if (dc == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    const uint32_t slot = (uint32_t)(a[0] & 0xFFFFU);
    for (unsigned i = 0U; i < g_saved_count; ++i) depth += g_saved[i].slot == slot && g_saved[i].dc.gen == dc->gen;
    if (level < 0) level = depth + 1 + level;
    if (level < 1 || level > depth) return fail(WIN32_ERROR_INVALID_PARAMETER);
    int seen = 0;
    unsigned keep = 0U;
    for (unsigned i = 0U; i < g_saved_count; ++i) {
        if (g_saved[i].slot == slot && g_saved[i].dc.gen == dc->gen && ++seen >= level) {
            if (seen == level) *dc = g_saved[i].dc;
            continue;
        }
        g_saved[keep++] = g_saved[i];
    }
    g_saved_count = keep;
    return WIN32_TRUE;
}

#define DC_COLOR(name, field)                                                    \
    static uint64_t name(const uint64_t *a)                                      \
    {                                                                            \
        gdi_dc_t *dc = resolve_dc(a[0]);                                         \
        if (dc == NULL) return CLR_INVALID_;                                     \
        const uint32_t prev = dc->field & 0x00FFFFFFU;                           \
        dc->field = gdi_abgr((uint32_t)a[1]);                                    \
        return prev;                                                             \
    }
DC_COLOR(gdi_SetBkColor, bg_abgr)
DC_COLOR(gdi_SetTextColor, fg_abgr)
DC_COLOR(gdi_SetDCBrushColor, dc_brush)
DC_COLOR(gdi_SetDCPenColor, dc_pen)

static uint64_t gdi_GetBkColor(const uint64_t *a)
{
    const gdi_dc_t *dc = resolve_dc(a[0]);
    return dc != NULL ? dc->bg_abgr & 0x00FFFFFFU : CLR_INVALID_;
}

static uint64_t gdi_GetTextColor(const uint64_t *a)
{
    const gdi_dc_t *dc = resolve_dc(a[0]);
    return dc != NULL ? dc->fg_abgr & 0x00FFFFFFU : CLR_INVALID_;
}

static uint64_t gdi_SetBkMode(const uint64_t *a)
{
    gdi_dc_t *dc = resolve_dc(a[0]);
    const int mode = (int32_t)a[1];
    if (dc == NULL || (mode != WIN32_TRANSPARENT && mode != WIN32_OPAQUE)) return 0ULL;
    const int prev = dc->bk_mode;
    dc->bk_mode = mode;
    return (uint64_t)prev;
}

static uint64_t gdi_SetTextAlign(const uint64_t *a)
{
    gdi_dc_t *dc = resolve_dc(a[0]);
    if (dc == NULL) return CLR_INVALID_;
    const int prev = dc->align;
    dc->align = (int32_t)a[1];
    return (uint64_t)(uint32_t)prev;
}

/* Pixels are taken one to one or repeated whatever the mode is. */
static uint64_t gdi_SetStretchBltMode(const uint64_t *a)
{
    if (resolve_dc(a[0]) == NULL || (int32_t)a[1] < 1 || (int32_t)a[1] > 4) return fail(WIN32_ERROR_INVALID_PARAMETER);
    return 3ULL;                                             /* COLORONCOLOR */
}

static uint64_t gdi_SetViewportOrgEx(const uint64_t *a)
{
    gdi_dc_t *dc = resolve_dc(a[0]);
    WIN32_POINT *old = (WIN32_POINT *)(uintptr_t)a[3];
    if (dc == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (old != NULL) { old->x = dc->org_x; old->y = dc->org_y; }
    dc->org_x = (int32_t)a[1];
    dc->org_y = (int32_t)a[2];
    return WIN32_TRUE;
}

static uint64_t gdi_GetDeviceCaps(const uint64_t *a)
{
    const win32_platform_hooks_t *h = hooks_now();
    if (resolve_dc(a[0]) == NULL) return fail(WIN32_ERROR_INVALID_HANDLE);
    switch ((int32_t)a[1]) {
    case 8:  return (uint64_t)(h != NULL && h->fb_width != NULL ? h->fb_width(h->ctx) : 1024);
    case 10: return (uint64_t)(h != NULL && h->fb_height != NULL ? h->fb_height(h->ctx) : 768);
    case 2:  return 1ULL;                                    /* TECHNOLOGY: raster display */
    case 12: return 32ULL;                                   /* BITSPIXEL */
    case 14: return 1ULL;                                    /* PLANES */
    case 24: return (uint64_t)(uint32_t)-1;                  /* NUMCOLORS: more than 8 bits */
    case 88: case 90: return 96ULL;                          /* LOGPIXELSX, LOGPIXELSY */
    default: return 0ULL;
    }
}

static uint64_t gdi_GdiFlush(const uint64_t *a) { (void)a; return WIN32_TRUE; }   /* nothing is batched */

/* --- Copying pixels --- */

typedef struct {
    int            screen;
    gfx_t          g;                 /* memory bitmap, or the screen */
    const uint8_t *bits;              /* device-independent bitmap */
    const uint32_t *palette;
    unsigned       bpp;
    size_t         stride;
    int            w, h, flip;
} source_t;

/* Row y of the source, columns x0 onwards, as BGRA. */
static void source_row(const source_t *s, int x0, int y, int n, uint32_t *out)
{
    const win32_platform_hooks_t *h = hooks_now();
    if (s->bits == NULL) {
        const int sx = x0 + s->g.ox, sy = y + s->g.oy;
        if (s->screen) {
            const int fw = h->fb_width != NULL ? h->fb_width(h->ctx) : 0, fh = h->fb_height != NULL ? h->fb_height(h->ctx) : 0;
            for (int i = 0; i < n; ++i) out[i] = 0U;
            const int l = sx < 0 ? 0 : sx, r = sx + n > fw ? fw : sx + n;
            if (sy >= 0 && sy < fh && l < r) h->fb_read_row(h->ctx, l, sy, r - l, out + (l - sx));
            return;
        }
        const uint32_t *row = sy >= 0 && sy < s->g.h ? mem_row(&s->g, sy) : NULL;
        for (int i = 0; i < n; ++i) out[i] = row != NULL && sx + i >= 0 && sx + i < s->g.w ? row[sx + i] : 0U;
        return;
    }
    const uint8_t *row = y >= 0 && y < s->h ? s->bits + (size_t)(s->flip ? s->h - 1 - y : y) * s->stride : NULL;
    for (int i = 0; i < n; ++i) {
        const int x = x0 + i;
        uint32_t px = 0U;
        if (row != NULL && x >= 0 && x < s->w) {
            if (s->bpp == 32U) px = (uint32_t)row[x * 4] | ((uint32_t)row[x * 4 + 1] << 8) | ((uint32_t)row[x * 4 + 2] << 16);
            else if (s->bpp == 24U) px = (uint32_t)row[x * 3] | ((uint32_t)row[x * 3 + 1] << 8) | ((uint32_t)row[x * 3 + 2] << 16);
            else px = s->palette[row[x]];
        }
        out[i] = px;
    }
}

static int rop_reads_dest(uint32_t rop) { return rop == ROP_SRCAND || rop == ROP_SRCPAINT || rop == ROP_SRCINVERT; }

static uint64_t rop_unsupported(void)
{
    w32_log(rt_now(), "WIN32_GDI_ERROR unsupported BitBlt ROP\n");
    return fail(WIN32_ERROR_NOT_SUPPORTED);
}

/* Copies sw by sh source pixels to dw by dh, repeating or skipping pixels.
 * A negative size mirrors. */
static uint64_t copy_pixels(const gfx_t *d, int dx, int dy, int dw, int dh,
                            const source_t *s, int sx, int sy, int sw, int sh, uint32_t rop)
{
    const win32_platform_hooks_t *h = hooks_now();
    int mx = 0, my = 0;
    if (h == NULL) return fail(WIN32_ERROR_NOT_SUPPORTED);
    if (dw < 0) { dx += dw; dw = -dw; mx = !mx; }
    if (dh < 0) { dy += dh; dh = -dh; my = !my; }
    if (sw < 0) { sx += sw; sw = -sw; mx = !mx; }
    if (sh < 0) { sy += sh; sh = -sh; my = !my; }
    if (dw == 0 || dh == 0 || sw == 0 || sh == 0) return WIN32_TRUE;
    if (sw > ROW_PIXELS || (d->screen && rop_reads_dest(rop) && h->fb_read_row == NULL) || (s->screen && h->fb_read_row == NULL))
        return fail(WIN32_ERROR_NOT_SUPPORTED);
    static uint32_t line[ROW_PIXELS];
    for (unsigned c = 0U; c < d->clips; ++c) {
        u32_box_t b = { dx + d->ox, dy + d->oy, dx + d->ox + dw, dy + d->oy + dh };
        if (!box_and(&b, &d->clip[c]) || b.x1 - b.x0 > ROW_PIXELS) continue;
        /* The plain case goes to the screen in one piece. */
        if (d->screen && s->bits == NULL && !s->screen && !s->g.flip && !mx && !my && dw == sw && dh == sh && rop == WIN32_SRCCOPY &&
            h->fb_blit_pixels != NULL) {
            const int ax = sx + s->g.ox - dx - d->ox, ay = sy + s->g.oy - dy - d->oy;
            const u32_box_t have = { -ax, -ay, s->g.w - ax, s->g.h - ay };
            if (box_and(&b, &have))
                h->fb_blit_pixels(h->ctx, b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0, s->g.pixels, b.x0 + ax, b.y0 + ay, s->g.w, 1);
            continue;
        }
        for (int y = b.y0; y < b.y1; ++y) {
            const int row = (int)((int64_t)(y - dy - d->oy) * sh / dh), n = b.x1 - b.x0;
            source_row(s, sx, sy + (my ? sh - 1 - row : row), sw, g_row);
            uint32_t *under = d->screen ? g_row2 : mem_row(d, y) + b.x0;
            if (d->screen && rop_reads_dest(rop)) h->fb_read_row(h->ctx, b.x0, y, n, g_row2);
            for (int i = 0; i < n; ++i) {
                const int col = (int)((int64_t)(b.x0 + i - dx - d->ox) * sw / dw);
                const uint32_t px = g_row[mx ? sw - 1 - col : col];
                line[i] = rop == ROP_SRCAND ? px & under[i] : rop == ROP_SRCPAINT ? px | under[i]
                        : rop == ROP_SRCINVERT ? px ^ under[i] : rop == ROP_NOTSRC ? ~px : px;
            }
            if (d->screen) {
                if (h->fb_blit_pixels != NULL) h->fb_blit_pixels(h->ctx, b.x0, y, n, 1, line, 0, 0, n, 1);
            } else {
                for (int i = 0; i < n; ++i) under[i] = line[i];
            }
        }
    }
    return WIN32_TRUE;
}

static uint64_t blit(const uint64_t *a, int sw, int sh, uint32_t rop, uint64_t src_dc, int sx, int sy)
{
    gfx_t d;
    static source_t s;
    const int dx = (int32_t)a[1], dy = (int32_t)a[2], dw = (int32_t)a[3], dh = (int32_t)a[4];
    const int solid = rop == ROP_BLACKNESS || rop == ROP_WHITENESS || rop == ROP_PATCOPY;
    if (!solid && rop != WIN32_SRCCOPY && rop != ROP_NOTSRC && !rop_reads_dest(rop)) return rop_unsupported();
    memset(&s, 0, sizeof s);
    if (!solid) {
        const gdi_dc_t *from = resolve_dc(src_dc);
        if (from == NULL || !gdi_open(src_dc, &s.g)) return fail(WIN32_ERROR_INVALID_HANDLE);
        s.screen = from->kind == DC_SCREEN;
    }
    const gdi_dc_t *to = resolve_dc(a[0]);
    if (to == NULL || !gdi_open(a[0], &d)) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (solid) {
        uint32_t color = rop == ROP_WHITENESS ? 0xFFFFFFFFU : 0xFF000000U;
        if (rop != ROP_PATCOPY || ink_of(to, to->brush, OBJ_BRUSH, &color)) gfx_fill(&d, dx, dy, dx + dw, dy + dh, color);
        return WIN32_TRUE;
    }
    /* Within one bitmap the rows could overwrite each other: copy backwards. */
    if (!d.screen && !s.screen && d.pixels == s.g.pixels && sw == dw && sh == dh && dw > 0 && dh > 0) {
        for (int i = 0; i < dh; ++i) {
            const int row = dy > sy ? dh - 1 - i : i;
            (void)copy_pixels(&d, dx, dy + row, dw, 1, &s, sx, sy + row, sw, 1, rop);
        }
        return WIN32_TRUE;
    }
    return copy_pixels(&d, dx, dy, dw, dh, &s, sx, sy, sw, sh, rop);
}

static uint64_t gdi_BitBlt(const uint64_t *a)
{
    return blit(a, (int32_t)a[3], (int32_t)a[4], (uint32_t)a[8], a[5], (int32_t)a[6], (int32_t)a[7]);
}

static uint64_t gdi_StretchBlt(const uint64_t *a)
{
    return blit(a, (int32_t)a[8], (int32_t)a[9], (uint32_t)a[10], a[5], (int32_t)a[6], (int32_t)a[7]);
}

static uint64_t gdi_PatBlt(const uint64_t *a)
{
    const uint32_t rop = (uint32_t)a[5];
    if (rop != ROP_BLACKNESS && rop != ROP_WHITENESS && rop != ROP_PATCOPY) return rop_unsupported();
    return blit(a, 0, 0, rop, 0ULL, 0, 0);
}

static int dib_source(source_t *s, uint64_t bits, uint64_t info)
{
    const dib_header_t *bi = (const dib_header_t *)(uintptr_t)info;
    memset(s, 0, sizeof *s);
    if (bits == 0ULL || bi == NULL || bi->biSize < sizeof *bi || bi->biWidth <= 0 || bi->biWidth > GDI_MAX_SIDE ||
        bi->biHeight == 0 || bi->biHeight == INT32_MIN) return 0;
    if ((bi->biBitCount != 32U && bi->biBitCount != 24U && bi->biBitCount != 8U) ||
        (bi->biCompression != 0U && !(bi->biCompression == 3U && bi->biBitCount == 32U))) return 0;
    s->bits = (const uint8_t *)(uintptr_t)bits;
    s->palette = (const uint32_t *)(uintptr_t)(info + bi->biSize);
    s->bpp = bi->biBitCount;
    s->w = bi->biWidth;
    s->h = bi->biHeight < 0 ? -bi->biHeight : bi->biHeight;
    s->flip = bi->biHeight > 0;
    s->stride = (((size_t)s->w * s->bpp + 31U) / 32U) * 4U;
    return 1;
}

static uint64_t gdi_StretchDIBits(const uint64_t *a)
{
    static source_t s;
    gfx_t d;
    if (!dib_source(&s, a[9], a[10])) return fail(WIN32_ERROR_NOT_SUPPORTED);
    if ((uint32_t)a[12] != WIN32_SRCCOPY) return rop_unsupported();
    if (!gdi_open(a[0], &d)) return fail(WIN32_ERROR_INVALID_HANDLE);
    /* ySrc counts from the bottom of a bottom-up bitmap. */
    const int sh = (int32_t)a[8], sy = s.flip ? s.h - (int32_t)a[6] - sh : (int32_t)a[6];
    if (copy_pixels(&d, (int32_t)a[1], (int32_t)a[2], (int32_t)a[3], (int32_t)a[4], &s, (int32_t)a[5], sy, (int32_t)a[7], sh, WIN32_SRCCOPY) == 0ULL) return 0ULL;
    return (uint64_t)(uint32_t)s.h;
}

static uint64_t gdi_SetDIBitsToDevice(const uint64_t *a)
{
    static source_t s;
    gfx_t d;
    if (!dib_source(&s, a[9], a[10])) return fail(WIN32_ERROR_NOT_SUPPORTED);
    if (!gdi_open(a[0], &d)) return fail(WIN32_ERROR_INVALID_HANDLE);
    if ((uint32_t)a[7] != 0U || (int64_t)(uint32_t)a[8] != s.h) return fail(WIN32_ERROR_NOT_SUPPORTED);   /* the whole bitmap at once */
    const int w = (int32_t)a[3], h = (int32_t)a[4], sy = s.flip ? s.h - (int32_t)a[6] - h : (int32_t)a[6];
    return copy_pixels(&d, (int32_t)a[1], (int32_t)a[2], w, h, &s, (int32_t)a[5], sy, w, h, WIN32_SRCCOPY) ? a[8] : 0ULL;
}

/* --- Text --- */

static uint64_t text_out(win32_hdc_t hdc, int x, int y, const char *utf8, const u32_box_t *clip)
{
    gfx_t g;
    gdi_dc_t *dc = resolve_dc(hdc);
    int w = 0, h = 0, ascent = 0;
    if (dc == NULL || !gdi_open(hdc, &g)) return fail(WIN32_ERROR_INVALID_HANDLE);
    if (utf8[0] == '\0') return WIN32_TRUE;
    gdi_measure(utf8, 0, &w, &h, &ascent, NULL);
    if ((dc->align & 1) != 0) { x = dc->x; y = dc->y; }      /* TA_UPDATECP */
    if ((dc->align & 6) == 6) x -= w / 2;                    /* TA_CENTER */
    else if ((dc->align & 2) != 0) { x -= w; }               /* TA_RIGHT */
    if ((dc->align & 24) == 24) y -= ascent;                 /* TA_BASELINE */
    else if ((dc->align & 8) != 0) y -= h;                   /* TA_BOTTOM */
    if (dc->bk_mode == WIN32_OPAQUE) {
        u32_box_t b = { x, y, x + w, y + h };
        if (clip == NULL || box_and(&b, clip)) gfx_fill(&g, b.x0, b.y0, b.x1, b.y1, dc->bg_abgr);
    }
    if ((dc->align & 1) != 0) dc->x = x + w;
    return text_all(&g, x, y, clip, utf8, dc->fg_abgr) ? WIN32_TRUE : fail(WIN32_ERROR_NOT_SUPPORTED);
}

static uint64_t text_out_guest(const uint64_t *a, uint64_t str, int64_t count, int wide, const u32_box_t *clip)
{
    static char utf8[2048];
    if ((str == 0ULL && count != 0) || count < 0) return fail(WIN32_ERROR_INVALID_PARAMETER);
    (void)u32_text_in(str, wide, count, utf8, sizeof utf8);
    return text_out(a[0], (int32_t)a[1], (int32_t)a[2], utf8, clip);
}

static uint64_t gdi_TextOutA(const uint64_t *a) { return text_out_guest(a, a[3], (int32_t)a[4], 0, NULL); }
static uint64_t gdi_TextOutW(const uint64_t *a) { return text_out_guest(a, a[3], (int32_t)a[4], 1, NULL); }

/* ETO_OPAQUE and ETO_CLIPPED; character spacing (lpDx) is not applied. */
static uint64_t ext_text_out(const uint64_t *a, int wide)
{
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[4];
    const uint32_t options = (uint32_t)a[3];
    gfx_t g;
    const gdi_dc_t *dc = resolve_dc(a[0]);
    if (dc == NULL || !gdi_open(a[0], &g)) return fail(WIN32_ERROR_INVALID_HANDLE);
    u32_box_t box = { 0, 0, 0, 0 };
    if (rc != NULL) box = (u32_box_t){ rc->left, rc->top, rc->right, rc->bottom };
    if (rc != NULL && (options & 2U) != 0U) gfx_fill(&g, box.x0, box.y0, box.x1, box.y1, dc->bg_abgr);
    return text_out_guest(a, a[5], (int64_t)(uint32_t)a[6], wide, rc != NULL && (options & 4U) != 0U ? &box : NULL);
}
static uint64_t gdi_ExtTextOutA(const uint64_t *a) { return ext_text_out(a, 0); }
static uint64_t gdi_ExtTextOutW(const uint64_t *a) { return ext_text_out(a, 1); }

static uint64_t text_extent(const uint64_t *a, int wide)
{
    static char utf8[2048];
    int32_t *size = (int32_t *)(uintptr_t)a[3];
    int w = 0, h = 0;
    if (resolve_dc(a[0]) == NULL || size == NULL || (int32_t)a[2] < 0) return fail(WIN32_ERROR_INVALID_PARAMETER);
    (void)u32_text_in(a[1], wide, (int32_t)a[2], utf8, sizeof utf8);
    gdi_measure(utf8, 0, &w, &h, NULL, NULL);
    size[0] = w;
    size[1] = h;
    return WIN32_TRUE;
}
static uint64_t gdi_GetTextExtentPoint32A(const uint64_t *a) { return text_extent(a, 0); }
static uint64_t gdi_GetTextExtentPoint32W(const uint64_t *a) { return text_extent(a, 1); }

static uint64_t text_metrics(const uint64_t *a, int wide)
{
    int32_t *m = (int32_t *)(uintptr_t)a[1];
    int alphabet = 0, widest = 0, h = 0, ascent = 0;
    if (resolve_dc(a[0]) == NULL || m == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    gdi_measure("abcdefghijklmnopqrstuvwxyz", 0, &alphabet, &h, &ascent, NULL);
    gdi_measure("W", 0, &widest, NULL, NULL, NULL);
    memset(m, 0, wide ? 60U : 56U);
    m[0] = h;
    m[1] = ascent;
    m[2] = h - ascent;
    m[5] = (alphabet + 13) / 26;
    m[6] = widest;
    m[7] = 400;
    m[9] = m[10] = 96;
    uint8_t *tail = (uint8_t *)&m[11];
    if (wide) {
        uint16_t *t = (uint16_t *)&m[11];
        t[0] = 0x20U; t[1] = 0xFFFDU; t[2] = 0x3FU; t[3] = 0x20U;
        tail += 8;
    } else {
        tail[0] = 0x20U; tail[1] = 0xFFU; tail[2] = 0x3FU; tail[3] = 0x20U;
        tail += 4;
    }
    tail[3] = 0x27U;       /* variable pitch, vector, TrueType, swiss */
    return WIN32_TRUE;
}
static uint64_t gdi_GetTextMetricsA(const uint64_t *a) { return text_metrics(a, 0); }
static uint64_t gdi_GetTextMetricsW(const uint64_t *a) { return text_metrics(a, 1); }

/* Takes the next line that fits width from *s into line; '&' marks go unless
 * DT_NOPREFIX. Returns 0 when the text is used up. */
static int next_line(const char **s, char *line, int width, uint32_t flags)
{
    const char *p = *s;
    size_t n = 0U, space_n = 0U;
    const char *space_p = NULL;
    if (*p == '\0') return 0;
    while (*p != '\0') {
        if ((flags & DT_SINGLELINE_) == 0U && (*p == '\n' || *p == '\r')) {
            p += p[0] == '\r' && p[1] == '\n' ? 2 : 1;
            line[n] = '\0';
            *s = p;
            return 1;
        }
        if (*p == '&' && (flags & DT_NOPREFIX_) == 0U) {
            ++p;
            if (*p != '&') continue;
        }
        const size_t step = u32_utf8_next(p);
        if (step == 0U) break;
        if (n + step + 1U > LINE_BYTES) break;
        const size_t before = n;
        for (size_t i = 0U; i < step; ++i) line[n++] = p[i] == '\n' || p[i] == '\r' || p[i] == '\t' ? ' ' : p[i];
        line[n] = '\0';
        if ((flags & DT_WORDBREAK_) != 0U && (flags & DT_SINGLELINE_) == 0U) {
            int w = 0;
            if (*p == ' ') { space_n = before; space_p = p + 1; }
            gdi_measure(line, 0, &w, NULL, NULL, NULL);
            if (w > width && *p != ' ' && space_p != NULL) {
                line[space_n] = '\0';
                *s = space_p;
                return 1;
            }
        }
        p += step;
    }
    line[n] = '\0';
    *s = p;
    return 1;
}

int gdi_draw_text(win32_hdc_t hdc, const char *utf8, WIN32_RECT *rc, uint32_t flags)
{
    static char line[LINE_BYTES];
    const char *s = utf8;
    int lines = 0, widest = 0, lh = 0;
    const int width = rc->right - rc->left;
    gdi_measure("X", 0, NULL, &lh, NULL, NULL);
    while (next_line(&s, line, width, flags)) {
        int w = 0;
        gdi_measure(line, 0, &w, NULL, NULL, NULL);
        if (w > widest) widest = w;
        ++lines;
    }
    const int height = lines * lh;
    if ((flags & DT_CALCRECT_) != 0U) {
        rc->right = rc->left + widest;
        rc->bottom = rc->top + height;
        return height;
    }
    int y = rc->top;
    if ((flags & DT_SINGLELINE_) != 0U) {
        if ((flags & DT_VCENTER_) != 0U) y = rc->top + (rc->bottom - rc->top - height) / 2;
        else if ((flags & DT_BOTTOM_) != 0U) y = rc->bottom - height;
    }
    const u32_box_t clip = { rc->left, rc->top, rc->right, rc->bottom };
    gdi_dc_t *dc = resolve_dc(hdc);
    if (dc == NULL) return 0;
    const int align = dc->align;
    dc->align = 0;
    s = utf8;
    while (next_line(&s, line, width, flags)) {
        int w = 0, x = rc->left;
        gdi_measure(line, 0, &w, NULL, NULL, NULL);
        if ((flags & DT_CENTER_) != 0U) x += (width - w) / 2;
        else if ((flags & DT_RIGHT_) != 0U) x = rc->right - w;
        (void)text_out(hdc, x, y, line, (flags & DT_NOCLIP_) != 0U ? NULL : &clip);
        y += lh;
    }
    dc->align = align;
    return height;
}

static uint64_t draw_text_guest(const uint64_t *a, int wide)
{
    static char utf8[4096];
    WIN32_RECT *rc = (WIN32_RECT *)(uintptr_t)a[3];
    if (resolve_dc(a[0]) == NULL || rc == NULL || a[1] == 0ULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    (void)u32_text_in(a[1], wide, (int32_t)a[2], utf8, sizeof utf8);
    return (uint64_t)gdi_draw_text(a[0], utf8, rc, (uint32_t)a[4]);
}
static uint64_t u32_DrawTextA(const uint64_t *a) { return draw_text_guest(a, 0); }
static uint64_t u32_DrawTextW(const uint64_t *a) { return draw_text_guest(a, 1); }

/* --- user32 drawing --- */

static uint64_t u32_FillRect(const uint64_t *a)
{
    gfx_t g;
    const gdi_dc_t *dc = resolve_dc(a[0]);
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[1];
    if (rc == NULL || dc == NULL || !gdi_open(a[0], &g)) return fail(WIN32_ERROR_INVALID_PARAMETER);
    uint32_t color = 0U;
    if (a[2] == TAG_STOCK + 18U && ink_of(dc, a[2], OBJ_BRUSH, &color)) {
        if (rc->left < rc->right && rc->top < rc->bottom) gfx_fill(&g, rc->left, rc->top, rc->right, rc->bottom, color);
        return 1ULL;
    }
    return gdi_fill_with_brush(&g, rc->left, rc->top, rc->right, rc->bottom, a[2], 1) ? 1ULL : fail(WIN32_ERROR_INVALID_PARAMETER);
}

static uint64_t u32_FrameRect(const uint64_t *a)
{
    gfx_t g;
    const gdi_dc_t *dc = resolve_dc(a[0]);
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[1];
    uint32_t color = 0U;
    if (rc == NULL || dc == NULL || !gdi_open(a[0], &g) || !ink_of(dc, a[2], OBJ_BRUSH, &color)) return fail(WIN32_ERROR_INVALID_PARAMETER);
    if (rc->left < rc->right && rc->top < rc->bottom) gfx_frame(&g, rc->left, rc->top, rc->right, rc->bottom, color);
    return 1ULL;
}

static uint64_t u32_GetSysColor(const uint64_t *a) { return gdi_sys_color((uint32_t)a[0]); }
static uint64_t u32_GetSysColorBrush(const uint64_t *a) { return gdi_sys_brush((uint32_t)a[0]); }

static const win32_export_entry_t g_exports[] = {
    { "gdi32.dll", "BitBlt",                 0U,  9U, gdi_BitBlt },
    { "gdi32.dll", "CreateBitmap",           0U,  5U, gdi_CreateBitmap },
    { "gdi32.dll", "CreateCompatibleBitmap", 0U,  3U, gdi_CreateCompatibleBitmap },
    { "gdi32.dll", "CreateCompatibleDC",     0U,  1U, gdi_CreateCompatibleDC },
    { "gdi32.dll", "CreateDIBSection",       0U,  6U, gdi_CreateDIBSection },
    { "gdi32.dll", "CreateFontA",            0U, 14U, gdi_CreateFont },
    { "gdi32.dll", "CreateFontIndirectA",    0U,  1U, gdi_CreateFontIndirect },
    { "gdi32.dll", "CreateFontIndirectW",    0U,  1U, gdi_CreateFontIndirect },
    { "gdi32.dll", "CreateFontW",            0U, 14U, gdi_CreateFont },
    { "gdi32.dll", "CreatePen",              0U,  3U, gdi_CreatePen },
    { "gdi32.dll", "CreateSolidBrush",       0U,  1U, gdi_CreateSolidBrush },
    { "gdi32.dll", "DeleteDC",               0U,  1U, gdi_DeleteDC },
    { "gdi32.dll", "DeleteObject",           0U,  1U, gdi_DeleteObject },
    { "gdi32.dll", "Ellipse",                0U,  5U, gdi_Ellipse },
    { "gdi32.dll", "ExtTextOutA",            0U,  8U, gdi_ExtTextOutA },
    { "gdi32.dll", "ExtTextOutW",            0U,  8U, gdi_ExtTextOutW },
    { "gdi32.dll", "GdiFlush",               0U,  0U, gdi_GdiFlush },
    { "gdi32.dll", "GetBkColor",             0U,  1U, gdi_GetBkColor },
    { "gdi32.dll", "GetDeviceCaps",          0U,  2U, gdi_GetDeviceCaps },
    { "gdi32.dll", "GetObjectA",             0U,  3U, gdi_GetObject },
    { "gdi32.dll", "GetObjectW",             0U,  3U, gdi_GetObject },
    { "gdi32.dll", "GetPixel",               0U,  3U, gdi_GetPixel },
    { "gdi32.dll", "GetStockObject",         0U,  1U, gdi_GetStockObject },
    { "gdi32.dll", "GetTextColor",           0U,  1U, gdi_GetTextColor },
    { "gdi32.dll", "GetTextExtentPoint32A",  0U,  4U, gdi_GetTextExtentPoint32A },
    { "gdi32.dll", "GetTextExtentPoint32W",  0U,  4U, gdi_GetTextExtentPoint32W },
    { "gdi32.dll", "GetTextMetricsA",        0U,  2U, gdi_GetTextMetricsA },
    { "gdi32.dll", "GetTextMetricsW",        0U,  2U, gdi_GetTextMetricsW },
    { "gdi32.dll", "LineTo",                 0U,  3U, gdi_LineTo },
    { "gdi32.dll", "MoveToEx",               0U,  4U, gdi_MoveToEx },
    { "gdi32.dll", "PatBlt",                 0U,  6U, gdi_PatBlt },
    { "gdi32.dll", "Polygon",                0U,  3U, gdi_Polygon },
    { "gdi32.dll", "Polyline",               0U,  3U, gdi_Polyline },
    { "gdi32.dll", "Rectangle",              0U,  5U, gdi_Rectangle },
    { "gdi32.dll", "RestoreDC",              0U,  2U, gdi_RestoreDC },
    { "gdi32.dll", "RoundRect",              0U,  7U, gdi_RoundRect },
    { "gdi32.dll", "SaveDC",                 0U,  1U, gdi_SaveDC },
    { "gdi32.dll", "SelectObject",           0U,  2U, gdi_SelectObject },
    { "gdi32.dll", "SetBkColor",             0U,  2U, gdi_SetBkColor },
    { "gdi32.dll", "SetBkMode",              0U,  2U, gdi_SetBkMode },
    { "gdi32.dll", "SetDCBrushColor",        0U,  2U, gdi_SetDCBrushColor },
    { "gdi32.dll", "SetDCPenColor",          0U,  2U, gdi_SetDCPenColor },
    { "gdi32.dll", "SetDIBitsToDevice",      0U, 12U, gdi_SetDIBitsToDevice },
    { "gdi32.dll", "SetPixel",               0U,  4U, gdi_SetPixel },
    { "gdi32.dll", "SetPixelV",              0U,  4U, gdi_SetPixel },
    { "gdi32.dll", "SetStretchBltMode",      0U,  2U, gdi_SetStretchBltMode },
    { "gdi32.dll", "SetTextAlign",           0U,  2U, gdi_SetTextAlign },
    { "gdi32.dll", "SetTextColor",           0U,  2U, gdi_SetTextColor },
    { "gdi32.dll", "SetViewportOrgEx",       0U,  4U, gdi_SetViewportOrgEx },
    { "gdi32.dll", "StretchBlt",             0U, 11U, gdi_StretchBlt },
    { "gdi32.dll", "StretchDIBits",          0U, 13U, gdi_StretchDIBits },
    { "gdi32.dll", "TextOutA",               0U,  5U, gdi_TextOutA },
    { "gdi32.dll", "TextOutW",               0U,  5U, gdi_TextOutW },
    { "user32.dll", "DrawTextA",             0U,  5U, u32_DrawTextA },
    { "user32.dll", "DrawTextW",             0U,  5U, u32_DrawTextW },
    { "user32.dll", "FillRect",              0U,  3U, u32_FillRect },
    { "user32.dll", "FrameRect",             0U,  3U, u32_FrameRect },
    { "user32.dll", "GetSysColor",           0U,  1U, u32_GetSysColor },
    { "user32.dll", "GetSysColorBrush",      0U,  1U, u32_GetSysColorBrush },
};

const win32_export_entry_t *win32_gdi32_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_exports / sizeof g_exports[0];
    return g_exports;
}
