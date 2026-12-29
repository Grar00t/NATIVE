/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * The controls user32 provides (BUTTON, EDIT, STATIC, LISTBOX) and the
 * message box, drawn in Hadeed's style. An EDIT or LISTBOX keeps its text in
 * a buffer from the guest's pool, handed on to the next control that uses the
 * same window slot. No scroll bars are drawn: lists and long text move with
 * the keyboard and the mouse selection. */
#include "user32_internal.h"

#define SMALL_TEXT_BYTES 1024U
#define LARGE_TEXT_BYTES 32768U
#define PAD              6
#define VK_END_          0x23U
#define VK_HOME_         0x24U
#define VK_LEFT_         0x25U
#define VK_UP_           0x26U
#define VK_RIGHT_        0x27U
#define VK_DOWN_         0x28U
#define VK_DELETE_       0x2EU
#define VK_SPACE_        0x20U
#define BS_TYPE(w)       ((w)->style & 0xFU)
#define ES_CENTER_       0x1U
#define ES_RIGHT_        0x2U
#define ES_MULTILINE_    0x4U
#define ES_UPPERCASE_    0x8U
#define ES_LOWERCASE_    0x10U
#define ES_PASSWORD_     0x20U
#define ES_READONLY_     0x800U
#define ES_NUMBER_       0x2000U
#define LB_ERR_          ((uint64_t)(int64_t)-1)
#define STATE_PRESSED    0x100

static char     g_clipboard[4096];
static uint32_t g_clipboard_len;

enum u32_builtin u32_builtin_class(const char *name)
{
    if (w32_strieq(name, "BUTTON")) return U32_BUTTON;
    if (w32_strieq(name, "EDIT")) return U32_EDIT;
    if (w32_strieq(name, "STATIC")) return U32_STATIC;
    if (w32_strieq(name, "LISTBOX")) return U32_LISTBOX;
    if (w32_strieq(name, "#32770")) return U32_DIALOG;
    return U32_GUEST;
}

int u32_is_group_box(const u32_window_t *w) { return w->builtin == U32_BUTTON && BS_TYPE(w) == 7U; }

static uint32_t sys_abgr(unsigned index) { return gdi_abgr(gdi_sys_color(index)); }

static void notify(const u32_window_t *w, unsigned code)
{
    const u32_window_t *p = u32_window(w->parent);
    if (p != NULL)
        (void)u32_send(w->parent, WM_COMMAND_, (uint64_t)((code << 16) | ((uint32_t)w->id & 0xFFFFU)), u32_handle(w), p->wide);
}

static int cw(const u32_window_t *w) { const u32_box_t c = u32_client_box(w); return c.x1 - c.x0; }
static int ch(const u32_window_t *w) { const u32_box_t c = u32_client_box(w); return c.y1 - c.y0; }

static int line_height(void)
{
    int h = 0;
    gdi_measure("X", 0, NULL, &h, NULL, NULL);
    return h > 0 ? h : 16;
}

/* Asks the parent for the background brush and text colour. */
static uint32_t control_colors(const u32_window_t *w, win32_hdc_t hdc, uint32_t msg, const gfx_t *g)
{
    const u32_window_t *p = u32_window(w->parent);
    const uint64_t brush = p != NULL ? u32_send(w->parent, msg, hdc, u32_handle(w), p->wide) : u32_def_proc(u32_handle(w), msg, hdc, 0ULL, 0);
    const int cx = cw(w), cy = ch(w);
    if (brush == 0ULL || !gdi_fill_with_brush(g, 0, 0, cx, cy, brush, 0))
        gfx_fill(g, 0, 0, cx, cy, sys_abgr(msg == WM_CTLCOLOREDIT_ || msg == WM_CTLCOLORLISTBOX_ ? COLOR_WINDOW_ : COLOR_BTNFACE_));
    return w->enabled ? gdi_text_color(hdc) : sys_abgr(COLOR_GRAYTEXT_);
}

/* A title without its '&' marks. */
static void plain_title(const char *from, char *to, size_t cap)
{
    size_t n = 0U;
    for (; *from != '\0' && n + 1U < cap; ++from) {
        if (*from == '&' && *++from == '\0') break;
        to[n++] = *from;
    }
    to[n] = '\0';
}

/* --- BUTTON --- */

static int is_check(unsigned type) { return type == 2U || type == 3U || type == 5U || type == 6U; }
static int is_radio(unsigned type) { return type == 4U || type == 9U; }

static void paint_disc(const gfx_t *g, int x, int y, int d, uint32_t color)
{
    for (int row = 0; row < d; ++row) {
        const int dy = 2 * row + 1 - d;
        int l = 0;
        while (l < d / 2 && (d - 1 - 2 * l) * (d - 1 - 2 * l) + dy * dy > d * d) ++l;
        gfx_fill(g, x + l, y + row, x + d - l, y + row + 1, color);
    }
}

static void paint_button(u32_window_t *w, win32_hdc_t hdc, const gfx_t *g)
{
    const unsigned type = BS_TYPE(w);
    const int cx = cw(w), cy = ch(w), focus = u32_focus() == u32_handle(w);
    const uint32_t accent = sys_abgr(COLOR_HIGHLIGHT_);
    char text[U32_TITLE_BYTES];
    int tw = 0, th = 0;
    plain_title(w->title, text, sizeof text);
    gdi_measure(text, 0, &tw, &th, NULL, NULL);
    if (type == 7U) {                                        /* BS_GROUPBOX */
        const int mid = th / 2;
        gfx_frame(g, 0, mid, cx, cy, sys_abgr(COLOR_BTNSHADOW_));
        if (text[0] != '\0') {
            gfx_fill(g, 8, 0, 16 + tw, th, sys_abgr(COLOR_BTNFACE_));
            gfx_text(g, 12, 0, NULL, text, w->enabled ? sys_abgr(COLOR_WINDOWTEXT_) : sys_abgr(COLOR_GRAYTEXT_));
        }
        return;
    }
    if (is_check(type) || is_radio(type)) {
        const uint32_t ink = control_colors(w, hdc, WM_CTLCOLORSTATIC_, g);
        const int d = 16, y = (cy - d) / 2, on = (w->state & 3) != 0;
        const uint32_t edge = on || focus ? accent : sys_abgr(COLOR_GRAYTEXT_);
        const uint32_t face = w->pressed ? sys_abgr(COLOR_BTNSHADOW_) : sys_abgr(COLOR_WINDOW_);
        if (is_radio(type)) {
            paint_disc(g, 0, y, d, edge);
            paint_disc(g, 1, y + 1, d - 2, face);
            if (on) paint_disc(g, 4, y + 4, d - 8, w->enabled ? accent : edge);
        } else {
            gfx_fill(g, 0, y, d, y + d, on && w->enabled ? accent : face);
            gfx_frame(g, 0, y, d, y + d, edge);
            const uint32_t mark = w->enabled ? 0xFFFFFFFFU : edge;
            if ((w->state & 3) == 2) {
                gfx_fill(g, 4, y + 7, 12, y + 9, mark);
            } else if (on) {
                for (int i = 0; i < 3; ++i) gfx_fill(g, 3 + i, y + 7 + i, 5 + i, y + 9 + i, mark);
                for (int i = 0; i < 7; ++i) gfx_fill(g, 6 + i, y + 9 - i, 8 + i, y + 11 - i, mark);
            }
        }
        gfx_text(g, d + 8, (cy - th) / 2, NULL, text, ink);
        if (focus) gfx_fill(g, d + 8, (cy + th) / 2, d + 8 + tw, (cy + th) / 2 + 1, accent);
        return;
    }
    const int primary = type == 1U;
    const uint32_t body = !w->enabled ? sys_abgr(COLOR_BTNFACE_) : w->pressed ? (primary ? 0xFF063588U : 0xFFD8D8D8U)
                        : primary ? accent : sys_abgr(COLOR_WINDOW_);
    gfx_fill(g, 0, 0, cx, cy, body);
    gfx_frame(g, 0, 0, cx, cy, focus && w->enabled ? accent : sys_abgr(COLOR_WINDOWFRAME_));
    if (focus && w->enabled) gfx_frame(g, 2, 2, cx - 2, cy - 2, primary ? 0xFFFFFFFFU : accent);
    const u32_box_t room = { 2, 2, cx - 2, cy - 2 };
    gfx_text(g, (cx - tw) / 2, (cy - th) / 2, &room, text,
             !w->enabled ? sys_abgr(COLOR_GRAYTEXT_) : primary ? 0xFFFFFFFFU : sys_abgr(COLOR_WINDOWTEXT_));
}

static void set_check(u32_window_t *w, int check)
{
    if ((w->state & 3) == check) return;
    w->state = check;
    u32_invalidate(w, NULL, 0);
}

void u32_button_click(u32_window_t *w)
{
    const unsigned type = BS_TYPE(w);
    const win32_hwnd_t self = u32_handle(w), parent = w->parent;
    if (type == 3U) set_check(w, (w->state & 3) != 0 ? 0 : 1);
    else if (type == 6U) set_check(w, ((w->state & 3) + 1) % 3);
    else if (type == 9U) {
        /* Its group runs from the nearest WS_GROUP control before it to the next one after it. */
        uint32_t first = 0U, last = 0xFFFFFFFFU;
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            const u32_window_t *o = u32_slot(i);
            if (o == NULL || o->parent != parent || (o->style & WS_CHILD_) == 0U || (o->style & 0x00020000U) == 0U) continue;
            if (o->z <= w->z && o->z > first) first = o->z;
            if (o->z > w->z && o->z < last) last = o->z;
        }
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            u32_window_t *o = u32_slot(i);
            if (o != NULL && o->parent == parent && o->builtin == U32_BUTTON && BS_TYPE(o) == 9U && o->z >= first && o->z < last) set_check(o, o == w);
        }
    }
    w = u32_window(self);
    if (w != NULL) notify(w, 0U);                            /* BN_CLICKED */
}

static uint64_t button_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    const win32_hwnd_t self = u32_handle(w);
    const int x = (int)(int16_t)(uint16_t)(lp & 0xFFFFU), y = (int)(int16_t)(uint16_t)((lp >> 16) & 0xFFFFU);
    const int in = x >= 0 && y >= 0 && x < cw(w) && y < ch(w);
    if (u32_is_group_box(w) && msg >= WIN32_WM_KEYFIRST && msg <= WIN32_WM_MOUSELAST) return 0ULL;
    switch (msg) {
    case WM_GETDLGCODE_: return is_radio(BS_TYPE(w)) ? 0x40ULL : BS_TYPE(w) == 1U ? 0x10ULL : 0x20ULL;
    case WIN32_WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK_:
        w->pressed = 1U;
        w->state |= STATE_PRESSED;                           /* the mouse holds it */
        u32_invalidate(w, NULL, 0);
        u32_set_focus(self);
        return 0ULL;
    case WIN32_WM_MOUSEMOVE:
        if ((w->state & STATE_PRESSED) != 0 && w->pressed != (uint8_t)in) { w->pressed = (uint8_t)in; u32_invalidate(w, NULL, 0); }
        return 0ULL;
    case WIN32_WM_LBUTTONUP:
        if ((w->state & STATE_PRESSED) == 0) return 0ULL;
        w->state &= ~STATE_PRESSED;
        w->pressed = 0U;
        u32_invalidate(w, NULL, 0);
        if (in) u32_button_click(w);
        return 0ULL;
    case WIN32_WM_KEYDOWN:
        if (wp == VK_SPACE_ && !w->pressed) { w->pressed = 1U; u32_invalidate(w, NULL, 0); }
        return 0ULL;
    case WIN32_WM_KEYUP:
        if (wp == VK_SPACE_ && w->pressed) { w->pressed = 0U; u32_invalidate(w, NULL, 0); u32_button_click(w); }
        return 0ULL;
    case WM_KILLFOCUS_:
        w->pressed = 0U;
        w->state &= ~STATE_PRESSED;
        u32_invalidate(w, NULL, 0);
        return 0ULL;
    case WM_SETFOCUS_:
        u32_invalidate(w, NULL, 0);
        return 0ULL;
    case 0xF0U: return (uint64_t)(w->state & 3);             /* BM_GETCHECK */
    case 0xF1U: set_check(w, (int)(wp > 2ULL ? 1ULL : wp)); return 0ULL;
    case 0xF2U: return (uint64_t)(w->state & 3) | (w->pressed ? 4ULL : 0ULL);
    case 0xF3U: w->pressed = wp != 0ULL; u32_invalidate(w, NULL, 0); return 0ULL;
    case 0xF5U: u32_button_click(w); return 0ULL;            /* BM_CLICK */
    case WM_SETTEXT_:
        (void)u32_text_in(lp, wide, -1, w->title, sizeof w->title);
        u32_invalidate(w, NULL, 0);
        if (u32_is_group_box(w)) {
            u32_window_t *p = u32_window(w->parent);         /* its old text is on the parent */
            const u32_box_t part = { w->x, w->y, w->x + w->w, w->y + line_height() };
            if (p != NULL) u32_invalidate(p, &part, 1);
        }
        return WIN32_TRUE;
    default: return u32_def_proc(self, msg, wp, lp, wide);
    }
}

/* --- STATIC --- */

static void paint_static(u32_window_t *w, win32_hdc_t hdc, const gfx_t *g)
{
    const unsigned type = w->style & 0x1FU;
    const uint32_t ink = control_colors(w, hdc, WM_CTLCOLORSTATIC_, g);
    const int cx = cw(w), cy = ch(w);
    if (type >= 4U && type <= 6U) {                          /* SS_BLACKRECT, SS_GRAYRECT, SS_WHITERECT */
        gfx_fill(g, 0, 0, cx, cy, type == 4U ? 0xFF000000U : type == 5U ? 0xFF808080U : 0xFFFFFFFFU);
        return;
    }
    if (type >= 0x10U && type <= 0x12U) {                    /* SS_ETCHEDHORZ, -VERT, -FRAME */
        if (type == 0x10U) gfx_fill(g, 0, 0, cx, 1, sys_abgr(COLOR_BTNSHADOW_));
        else if (type == 0x11U) gfx_fill(g, 0, 0, 1, cy, sys_abgr(COLOR_BTNSHADOW_));
        else gfx_frame(g, 0, 0, cx, cy, sys_abgr(COLOR_BTNSHADOW_));
        return;
    }
    WIN32_RECT rc = { 0, 0, cx, cy };
    uint32_t flags = type == 1U ? DT_CENTER_ : type == 2U ? DT_RIGHT_ : 0U;
    flags |= type == 0xBU || type == 0xCU ? DT_SINGLELINE_ : DT_WORDBREAK_;   /* SS_SIMPLE, SS_LEFTNOWORDWRAP */
    if ((w->style & 0x200U) != 0U) flags = (flags & ~DT_WORDBREAK_) | DT_SINGLELINE_ | DT_VCENTER_;   /* SS_CENTERIMAGE */
    if ((w->style & 0x80U) != 0U) flags |= DT_NOPREFIX_;
    gdi_set_colors(hdc, ink & 0x00FFFFFFU, 0x00FFFFFFU);
    const char *text = w->buf != NULL && w->len != 0U ? w->buf : w->title;
    /* The background is already there. */
    gdi_transparent(hdc);
    (void)gdi_draw_text(hdc, text, &rc, flags);
}

static uint64_t static_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    if (msg == WM_GETDLGCODE_) return 0x100ULL;              /* DLGC_STATIC */
    if (msg == WM_SETTEXT_) {
        (void)u32_text_in(lp, wide, -1, w->title, sizeof w->title);
        u32_invalidate(w, NULL, 0);
        return WIN32_TRUE;
    }
    return u32_def_proc(u32_handle(w), msg, wp, lp, wide);
}

/* --- Buffers --- */

static int need_buffer(u32_window_t *w, uint32_t bytes)
{
    void *p = NULL;
    const win32_runtime_t *rt = win32_runtime_active();
    if (w->buf == NULL || w->cap < bytes) {
        if (rt == NULL || rt->pool == NULL || mem_pool_alloc(rt->pool, bytes, 16U, &p) != ERR_OK) return 0;
        w->buf = (char *)p;
        w->cap = bytes;
    }
    w->buf[0] = '\0';
    w->len = 0U;
    return 1;
}

/* --- EDIT --- */

static int multi(const u32_window_t *w) { return (w->style & ES_MULTILINE_) != 0U; }

static uint32_t step_right(const u32_window_t *w, uint32_t at)
{
    if (at >= w->len) return w->len;
    if (w->buf[at] == '\r' && at + 1U < w->len && w->buf[at + 1U] == '\n') return at + 2U;
    return at + (uint32_t)u32_utf8_next(w->buf + at);
}

static uint32_t step_left(const u32_window_t *w, uint32_t at)
{
    if (at == 0U) return 0U;
    --at;
    if (at > 0U && w->buf[at] == '\n' && w->buf[at - 1U] == '\r') return at - 1U;
    while (at > 0U && ((unsigned char)w->buf[at] & 0xC0U) == 0x80U) --at;
    return at;
}

static uint32_t line_start(const u32_window_t *w, uint32_t at)
{
    while (at > 0U && w->buf[at - 1U] != '\n') --at;
    return at;
}

static uint32_t line_end(const u32_window_t *w, uint32_t at)
{
    while (at < w->len && w->buf[at] != '\n') ++at;
    return at > 0U && at < w->len && w->buf[at - 1U] == '\r' ? at - 1U : at;
}

static int line_of(const u32_window_t *w, uint32_t at)
{
    int n = 0;
    for (uint32_t i = 0U; i < at; ++i) n += w->buf[i] == '\n';
    return n;
}

static uint32_t line_at(const u32_window_t *w, int line)
{
    uint32_t i = 0U;
    while (line > 0 && i < w->len) line -= w->buf[i++] == '\n';
    return i;
}

/* The part of a line that is laid out, and the character index of byte at. */
static int shown_line(const u32_window_t *w, uint32_t start, uint32_t at, char *out, size_t cap)
{
    const uint32_t end = line_end(w, start);
    size_t n = 0U;
    int chars = 0, index = 0;
    for (uint32_t i = start; i < end && chars < 120;) {
        const uint32_t used = (uint32_t)u32_utf8_next(w->buf + i);
        if (n + used + 1U > cap) break;
        if (i < at) index = chars + 1;
        if (w->password) out[n++] = '*';
        else for (uint32_t k = 0U; k < used; ++k) out[n++] = w->buf[i + k] == '\t' ? ' ' : w->buf[i + k];
        i += used;
        ++chars;
    }
    out[n] = '\0';
    return index;
}

static int edit_x(const u32_window_t *w, const char *text)
{
    int tw = 0;
    gdi_measure(text, 0, &tw, NULL, NULL, NULL);
    if ((w->style & ES_CENTER_) != 0U) return (cw(w) - tw) / 2;
    if ((w->style & ES_RIGHT_) != 0U) return cw(w) - PAD - tw;
    return PAD - w->scroll_x;
}

static int edit_y(const u32_window_t *w, int line)
{
    const int lh = line_height();
    return multi(w) ? 3 + (line - w->top) * lh : (ch(w) - lh) / 2;
}

static void edit_show_caret(u32_window_t *w)
{
    char text[512];
    const uint32_t start = line_start(w, w->caret);
    if (multi(w)) {
        const int line = line_of(w, w->caret), rows = (ch(w) - 6) / line_height() > 0 ? (ch(w) - 6) / line_height() : 1;
        if (line < w->top) w->top = line;
        if (line >= w->top + rows) w->top = line - rows + 1;
    }
    if ((w->style & (ES_CENTER_ | ES_RIGHT_)) == 0U) {
        int x = 0;
        const int index = shown_line(w, start, w->caret, text, sizeof text), room = cw(w) - 2 * PAD;
        gdi_measure(text, index, NULL, NULL, NULL, &x);
        if (x < w->scroll_x) w->scroll_x = x;
        if (x > w->scroll_x + room) w->scroll_x = x - room;
        if (w->scroll_x < 0) w->scroll_x = 0;
    }
    u32_invalidate(w, NULL, 0);
}

static void paint_edit(u32_window_t *w, win32_hdc_t hdc, const gfx_t *g)
{
    char text[512];
    const uint32_t ink = control_colors(w, hdc, w->readonly || !w->enabled ? WM_CTLCOLORSTATIC_ : WM_CTLCOLOREDIT_, g);
    const int focus = u32_focus() == u32_handle(w), lh = line_height(), lines = line_of(w, w->len);
    const uint32_t from = w->caret < w->anchor ? w->caret : w->anchor, to = w->caret < w->anchor ? w->anchor : w->caret;
    for (int line = w->top; line <= lines && edit_y(w, line) < ch(w); ++line) {
        const uint32_t start = line_at(w, line), end = line_end(w, start);
        const int caret = shown_line(w, start, w->caret, text, sizeof text), x = edit_x(w, text), y = edit_y(w, line);
        if (focus && from != to && from <= end && to > start) {
            int a = 0, b = 0;
            char unused[512];
            gdi_measure(text, shown_line(w, start, from, unused, sizeof unused), NULL, NULL, NULL, &a);
            gdi_measure(text, shown_line(w, start, to, unused, sizeof unused), NULL, NULL, NULL, &b);
            if (a > b) { const int t = a; a = b; b = t; }
            if (to > end) b += 4;                            /* the line break is selected too */
            gfx_fill(g, x + a, y, x + b, y + lh, 0xFFB8D4F5U);
        }
        gfx_text(g, x, y, NULL, text, ink);
        if (focus && line == line_of(w, w->caret)) {
            int c = 0;
            gdi_measure(text, caret, NULL, NULL, NULL, &c);
            gfx_fill(g, x + c, y, x + c + 1, y + lh, sys_abgr(COLOR_WINDOWTEXT_));
        }
        if (!multi(w)) break;
    }
    if (focus) gfx_fill(g, 0, ch(w) - 2, cw(w), ch(w), sys_abgr(COLOR_HIGHLIGHT_));
}

/* Puts text in place of the selection; keeps the limit. */
static int edit_replace(u32_window_t *w, const char *text, uint32_t n)
{
    const uint32_t from = w->caret < w->anchor ? w->caret : w->anchor, to = w->caret < w->anchor ? w->anchor : w->caret;
    uint32_t keep = w->len - (to - from), room = w->limit > keep ? w->limit - keep : 0U;
    if (room > w->cap - 1U - keep) room = w->cap - 1U - keep;
    if (n > room) {
        n = room;
        while (n > 0U && ((unsigned char)text[n] & 0xC0U) == 0x80U) --n;
    }
    memmove(w->buf + from + n, w->buf + to, w->len - to);
    for (uint32_t i = 0U; i < n; ++i) w->buf[from + i] = text[i];
    w->len = keep + n;
    w->buf[w->len] = '\0';
    w->caret = w->anchor = from + n;
    return n != 0U || from != to;
}

static void edit_changed(u32_window_t *w)
{
    const win32_hwnd_t self = u32_handle(w);
    edit_show_caret(w);
    notify(w, 0x400U);                                       /* EN_UPDATE */
    w = u32_window(self);
    if (w != NULL) notify(w, 0x300U);                        /* EN_CHANGE */
}

static void edit_copy(const u32_window_t *w)
{
    const uint32_t from = w->caret < w->anchor ? w->caret : w->anchor, to = w->caret < w->anchor ? w->anchor : w->caret;
    if (from == to || w->password) return;
    uint32_t n = to - from;
    if (n >= sizeof g_clipboard) {
        n = (uint32_t)sizeof g_clipboard - 1U;
        while (n > 0U && ((unsigned char)w->buf[from + n] & 0xC0U) == 0x80U) --n;
    }
    memcpy(g_clipboard, w->buf + from, n);
    g_clipboard[n] = '\0';
    g_clipboard_len = n;
}

static void edit_paste(u32_window_t *w)
{
    uint32_t n = 0U;
    /* One line takes text up to the first line break. */
    while (n < g_clipboard_len && (multi(w) || (g_clipboard[n] != '\r' && g_clipboard[n] != '\n'))) ++n;
    if (n != 0U && !w->readonly && edit_replace(w, g_clipboard, n)) edit_changed(w);
}

static void edit_erase(u32_window_t *w, int forward)
{
    if (w->readonly) return;
    if (w->caret == w->anchor) w->anchor = forward ? step_right(w, w->caret) : step_left(w, w->caret);
    if (edit_replace(w, "", 0U)) edit_changed(w);
}

static uint32_t edit_hit(const u32_window_t *w, int x, int y)
{
    char text[512], unused[512];
    int line = multi(w) ? w->top + (y < 3 ? 0 : (y - 3) / line_height()) : 0;
    const int last = line_of(w, w->len);
    if (line > last) line = last;
    const uint32_t start = line_at(w, line), end = line_end(w, start);
    (void)shown_line(w, start, start, text, sizeof text);
    const int left = edit_x(w, text);
    uint32_t best = start;
    int near = 0x7FFFFFFF;
    for (uint32_t at = start;; at = step_right(w, at)) {
        int c = 0;
        gdi_measure(text, shown_line(w, start, at, unused, sizeof unused), NULL, NULL, NULL, &c);
        const int d = left + c > x ? left + c - x : x - left - c;
        if (d < near) { near = d; best = at; }
        if (at >= end) break;
    }
    return best;
}

static void edit_move(u32_window_t *w, uint32_t to)
{
    w->caret = to;
    if ((u32_key_state() & U32_KS_SHIFT) == 0U) w->anchor = to;
    edit_show_caret(w);
}

/* A character index, as EM_SETSEL counts, to a byte offset and back. */
static uint32_t offset_of(const u32_window_t *w, uint64_t index)
{
    uint32_t at = 0U;
    while (index > 0ULL && at < w->len) { at += (uint32_t)u32_utf8_next(w->buf + at); --index; }
    return at;
}
static uint32_t index_at(const u32_window_t *w, uint32_t offset)
{
    uint32_t n = 0U;
    for (uint32_t at = 0U; at < offset; at += (uint32_t)u32_utf8_next(w->buf + at)) ++n;
    return n;
}

static uint64_t edit_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    const win32_hwnd_t self = u32_handle(w);
    const int x = (int)(int16_t)(uint16_t)(lp & 0xFFFFU), y = (int)(int16_t)(uint16_t)((lp >> 16) & 0xFFFFU);
    if (w->buf == NULL && msg != WM_NCCREATE_) return u32_def_proc(self, msg, wp, lp, wide);
    switch (msg) {
    case WM_NCCREATE_:
        if (!need_buffer(w, multi(w) ? LARGE_TEXT_BYTES : SMALL_TEXT_BYTES)) return 0ULL;
        w->limit = w->cap - 1U;
        w->readonly = (w->style & ES_READONLY_) != 0U;
        w->password = (w->style & ES_PASSWORD_) != 0U;
        w->len = (uint32_t)w32_strlcpy(w->buf, w->title, w->cap);
        return WIN32_TRUE;
    case WM_GETDLGCODE_: return 0x89ULL | (multi(w) ? 4ULL : 0ULL);
    case WM_SETTEXT_:
        w->len = (uint32_t)u32_text_in(lp, wide, -1, w->buf, w->cap);
        w->caret = w->anchor = 0U;
        w->top = w->scroll_x = 0;
        u32_invalidate(w, NULL, 0);
        notify(w, 0x400U);
        w = u32_window(self);
        if (w != NULL) notify(w, 0x300U);
        return WIN32_TRUE;
    case WM_GETTEXT_: return u32_text_out(lp, wide, (size_t)wp, w->buf);
    case WM_GETTEXTLENGTH_: return u32_text_units(w->buf, wide);
    case WM_SETFOCUS_:
    case WM_KILLFOCUS_:
        u32_invalidate(w, NULL, 0);
        notify(w, msg == WM_SETFOCUS_ ? 0x100U : 0x200U);
        return 0ULL;
    case WIN32_WM_LBUTTONDOWN:
        w->caret = edit_hit(w, x, y);
        if ((wp & 4ULL) == 0ULL) w->anchor = w->caret;       /* not MK_SHIFT */
        w->pressed = 1U;
        u32_set_focus(self);
        edit_show_caret(w);
        return 0ULL;
    case WM_LBUTTONDBLCLK_: {
        uint32_t a = w->caret, b = w->caret;
        while (a > 0U && w->buf[a - 1U] != ' ' && w->buf[a - 1U] != '\n') a = step_left(w, a);
        while (b < w->len && w->buf[b] != ' ' && w->buf[b] != '\r' && w->buf[b] != '\n') b = step_right(w, b);
        w->anchor = a;
        w->caret = b;
        u32_invalidate(w, NULL, 0);
        return 0ULL;
    }
    case WIN32_WM_MOUSEMOVE:
        if (w->pressed && (wp & 1ULL) != 0ULL) { w->caret = edit_hit(w, x, y); edit_show_caret(w); }
        return 0ULL;
    case WIN32_WM_LBUTTONUP: w->pressed = 0U; return 0ULL;
    case WIN32_WM_KEYDOWN: {
        const uint32_t start = line_start(w, w->caret);
        const int ctrl = (u32_key_state() & U32_KS_CTRL) != 0U;
        if (wp == VK_LEFT_) edit_move(w, step_left(w, w->caret));
        else if (wp == VK_RIGHT_) edit_move(w, step_right(w, w->caret));
        else if (wp == VK_HOME_) edit_move(w, ctrl ? 0U : start);
        else if (wp == VK_END_) edit_move(w, ctrl ? w->len : line_end(w, w->caret));
        else if (wp == VK_DELETE_) edit_erase(w, 1);
        else if ((wp == VK_UP_ || wp == VK_DOWN_) && multi(w)) {
            const uint32_t column = index_at(w, w->caret) - index_at(w, start);
            const uint32_t to = wp == VK_UP_ ? (start > 0U ? line_start(w, start - 1U) : start) : line_at(w, line_of(w, w->caret) + 1);
            if (wp == VK_DOWN_ && line_of(w, w->caret) == line_of(w, w->len)) return 0ULL;
            uint32_t at = to;
            const uint32_t end = line_end(w, to);
            for (uint32_t i = 0U; i < column && at < end; ++i) at = step_right(w, at);
            edit_move(w, at);
        }
        return 0ULL;
    }
    case WIN32_WM_CHAR: {
        char c[5];
        const uint16_t unit = (uint16_t)wp;
        if (unit == 1U) { w->anchor = 0U; w->caret = w->len; u32_invalidate(w, NULL, 0); return 0ULL; }   /* Ctrl+A */
        if (unit == 3U || unit == 24U) edit_copy(w);
        if (unit == 24U && !w->readonly && !w->password && w->caret != w->anchor) { if (edit_replace(w, "", 0U)) edit_changed(w); return 0ULL; }
        if (unit == 22U) { edit_paste(w); return 0ULL; }
        if (unit == 8U) { edit_erase(w, 0); return 0ULL; }
        if (w->readonly || (unit < 32U && !(unit == 13U && multi(w)))) return 0ULL;
        if ((w->style & ES_NUMBER_) != 0U && unit != 13U && (unit < '0' || unit > '9')) return 0ULL;
        if (unit == 13U) { if (edit_replace(w, "\r\n", 2U)) edit_changed(w); return 0ULL; }
        uint16_t one[2] = { unit, 0U };
        if ((w->style & ES_UPPERCASE_) != 0U && unit >= 'a' && unit <= 'z') one[0] = (uint16_t)(unit - 32U);
        if ((w->style & ES_LOWERCASE_) != 0U && unit >= 'A' && unit <= 'Z') one[0] = (uint16_t)(unit + 32U);
        const size_t n = u32_text_in((uint64_t)(uintptr_t)one, 1, 1, c, sizeof c);
        if (n != 0U && edit_replace(w, c, (uint32_t)n)) edit_changed(w);
        return 0ULL;
    }
    case WM_COPY_: edit_copy(w); return 0ULL;
    case WM_CUT_:
        edit_copy(w);
        if (!w->readonly && w->caret != w->anchor && edit_replace(w, "", 0U)) edit_changed(w);
        return 0ULL;
    case WM_PASTE_: edit_paste(w); return 0ULL;
    case WM_CLEAR_: if (!w->readonly && w->caret != w->anchor && edit_replace(w, "", 0U)) edit_changed(w); return 0ULL;
    case 0xB0U: {                                            /* EM_GETSEL */
        const uint32_t a = index_at(w, w->caret < w->anchor ? w->caret : w->anchor), b = index_at(w, w->caret < w->anchor ? w->anchor : w->caret);
        if (wp != 0ULL) *(uint32_t *)(uintptr_t)wp = a;
        if (lp != 0ULL) *(uint32_t *)(uintptr_t)lp = b;
        return (uint64_t)((b & 0xFFFFU) << 16 | (a & 0xFFFFU));
    }
    case 0xB1U:                                              /* EM_SETSEL */
        w->anchor = (int32_t)wp < 0 ? w->caret : offset_of(w, (uint32_t)wp);
        w->caret = (int32_t)wp < 0 ? w->caret : (int32_t)lp < 0 ? w->len : offset_of(w, (uint32_t)lp);
        edit_show_caret(w);
        return 0ULL;
    case 0xB7U: edit_show_caret(w); return 1ULL;             /* EM_SCROLLCARET */
    case 0xBAU: return (uint64_t)(line_of(w, w->len) + 1);   /* EM_GETLINECOUNT */
    case 0xBBU: return (int32_t)wp > line_of(w, w->len) ? LB_ERR_ : index_at(w, (int32_t)wp < 0 ? line_start(w, w->caret) : line_at(w, (int32_t)wp));
    case 0xC2U: {                                            /* EM_REPLACESEL */
        static char text[LARGE_TEXT_BYTES];
        const uint32_t n = (uint32_t)u32_text_in(lp, wide, -1, text, sizeof text);
        if (edit_replace(w, text, n)) edit_changed(w);
        return 0ULL;
    }
    case 0xC5U:                                              /* EM_SETLIMITTEXT; the buffer is the most there is */
        w->limit = wp == 0ULL || wp > w->cap - 1U ? w->cap - 1U : (uint32_t)wp;
        return 0ULL;
    case 0xC9U: return (uint64_t)line_of(w, (int32_t)wp < 0 ? w->caret : offset_of(w, wp));   /* EM_LINEFROMCHAR */
    case 0xCCU: w->password = wp != 0ULL; u32_invalidate(w, NULL, 0); return 0ULL;
    case 0xCFU: w->readonly = wp != 0ULL; u32_invalidate(w, NULL, 0); return 1ULL;
    default: return u32_def_proc(self, msg, wp, lp, wide);
    }
}

/* --- LISTBOX: items one after another in the buffer, each with its NUL --- */

static uint32_t item_at(const u32_window_t *w, int index)
{
    uint32_t at = 0U;
    while (index > 0 && at < w->len) { at += (uint32_t)w32_strlen(w->buf + at) + 1U; --index; }
    return at;
}

static int list_rows(const u32_window_t *w) { const int n = (ch(w) - 4) / (line_height() + 4); return n > 0 ? n : 1; }

static void list_select(u32_window_t *w, int index, int tell)
{
    const int changed = w->state != index;
    w->state = index;
    if (index >= 0 && index < w->top) w->top = index;
    if (index >= w->top + list_rows(w)) w->top = index - list_rows(w) + 1;
    u32_invalidate(w, NULL, 0);
    if (changed && tell && (w->style & 1U) != 0U) notify(w, 1U);   /* LBS_NOTIFY: LBN_SELCHANGE */
}

static int text_after(const char *a, const char *b)
{
    while (*a != '\0' && w32_tolower(*a) == w32_tolower(*b)) { ++a; ++b; }
    return (unsigned char)w32_tolower(*a) > (unsigned char)w32_tolower(*b);
}

static void paint_list(u32_window_t *w, win32_hdc_t hdc, const gfx_t *g)
{
    const uint32_t ink = control_colors(w, hdc, WM_CTLCOLORLISTBOX_, g);
    const int row = line_height() + 4, focus = u32_focus() == u32_handle(w);
    uint32_t at = item_at(w, w->top);
    for (int i = w->top; i < w->count && 2 + (i - w->top) * row < ch(w); ++i) {
        const int y = 2 + (i - w->top) * row;
        if (i == w->state) gfx_fill(g, 2, y, cw(w) - 2, y + row, focus ? sys_abgr(COLOR_HIGHLIGHT_) : sys_abgr(COLOR_BTNSHADOW_));
        gfx_text(g, PAD, y + 2, NULL, w->buf + at, i == w->state && focus ? sys_abgr(COLOR_HIGHLIGHTTEXT_) : ink);
        at += (uint32_t)w32_strlen(w->buf + at) + 1U;
    }
}

static uint64_t list_insert(u32_window_t *w, int index, uint64_t str, int wide)
{
    char text[1024];
    const uint32_t n = (uint32_t)u32_text_in(str, wide, -1, text, sizeof text) + 1U;
    if (w->cap - w->len < n) return (uint64_t)(int64_t)-2;   /* LB_ERRSPACE */
    const uint32_t at = item_at(w, index);
    memmove(w->buf + at + n, w->buf + at, w->len - at);
    memcpy(w->buf + at, text, n);
    w->len += n;
    ++w->count;
    if (w->state >= index) ++w->state;
    u32_invalidate(w, NULL, 0);
    return (uint64_t)index;
}

static uint64_t list_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    const win32_hwnd_t self = u32_handle(w);
    const int index = (int32_t)wp;
    if (w->buf == NULL && msg != WM_NCCREATE_) return u32_def_proc(self, msg, wp, lp, wide);
    switch (msg) {
    case WM_NCCREATE_:
        w->state = -1;
        return need_buffer(w, LARGE_TEXT_BYTES) ? WIN32_TRUE : WIN32_FALSE;
    case WM_GETDLGCODE_: return 0x81ULL;
    case WIN32_WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK_: {
        const int hit = w->top + ((int)(int16_t)(uint16_t)((lp >> 16) & 0xFFFFU) - 2) / (line_height() + 4);
        u32_set_focus(self);
        if (hit >= 0 && hit < w->count) list_select(w, hit, 1);
        w = u32_window(self);
        if (w != NULL && msg == WM_LBUTTONDBLCLK_ && (w->style & 1U) != 0U && hit < w->count) notify(w, 2U);
        return 0ULL;
    }
    case WIN32_WM_KEYDOWN: {
        const int last = w->count - 1;
        int to = w->state;
        if (wp == VK_UP_) --to;
        else if (wp == VK_DOWN_) ++to;
        else if (wp == VK_HOME_) to = 0;
        else if (wp == VK_END_) to = last;
        else return 0ULL;
        if (to < 0) to = 0;
        if (to > last) to = last;
        if (last >= 0) list_select(w, to, 1);
        return 0ULL;
    }
    case WM_SETFOCUS_:
    case WM_KILLFOCUS_: u32_invalidate(w, NULL, 0); return 0ULL;
    case 0x180U: {                                           /* LB_ADDSTRING */
        int at = w->count;
        if ((w->style & 2U) != 0U) {                         /* LBS_SORT */
            char text[1024];
            (void)u32_text_in(lp, wide, -1, text, sizeof text);
            uint32_t p = 0U;
            for (at = 0; at < w->count && !text_after(w->buf + p, text); ++at) p += (uint32_t)w32_strlen(w->buf + p) + 1U;
        }
        return list_insert(w, at, lp, wide);
    }
    case 0x181U: return index < -1 || index > w->count ? LB_ERR_ : list_insert(w, index == -1 ? w->count : index, lp, wide);
    case 0x182U: {                                           /* LB_DELETESTRING */
        if (index < 0 || index >= w->count) return LB_ERR_;
        const uint32_t at = item_at(w, index), n = (uint32_t)w32_strlen(w->buf + at) + 1U;
        memmove(w->buf + at, w->buf + at + n, w->len - at - n);
        w->len -= n;
        --w->count;
        if (w->state == index) w->state = -1;
        else if (w->state > index) --w->state;
        if (w->top > 0 && w->top >= w->count) --w->top;
        u32_invalidate(w, NULL, 0);
        return (uint64_t)w->count;
    }
    case 0x184U: w->len = 0U; w->count = w->top = 0; w->state = -1; u32_invalidate(w, NULL, 0); return 0ULL;
    case 0x186U:                                             /* LB_SETCURSEL */
        if (index < -1 || index >= w->count) return LB_ERR_;
        list_select(w, index, 0);
        return index == -1 ? LB_ERR_ : (uint64_t)index;
    case 0x188U: return (uint64_t)(int64_t)w->state;
    case 0x189U:                                             /* LB_GETTEXT */
    case 0x18AU: {                                           /* LB_GETTEXTLEN */
        if (index < 0 || index >= w->count) return LB_ERR_;
        const char *s = w->buf + item_at(w, index);
        return msg == 0x18AU ? u32_text_units(s, wide) : u32_text_out(lp, wide, 1024U, s);
    }
    case 0x18BU: return (uint64_t)w->count;
    default: return u32_def_proc(self, msg, wp, lp, wide);
    }
}

/* --- Message box --- */

static uint64_t dialog_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    if (msg == WM_COMMAND_ && (wp >> 16) == 0ULL && wp != 0ULL) {
        /* Escape asks for Cancel; a box without it takes OK, or stays. */
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            const u32_window_t *o = u32_slot(i);
            if (o != NULL && o->parent == u32_handle(w) && (o->style & WS_CHILD_) != 0U && o->id == wp) { w->state = (int)wp; return 0ULL; }
        }
        if (wp == 2ULL && w->count == 1) w->state = 1;
        return 0ULL;
    }
    if (msg == WIN32_WM_CLOSE) return dialog_proc(w, WM_COMMAND_, 2ULL, 0ULL, wide);
    return u32_def_proc(u32_handle(w), msg, wp, lp, wide);
}

uint64_t u32_message_box(win32_hwnd_t owner, const char *text, const char *title, uint32_t type)
{
    static const struct { const char *label; uint8_t id; } sets[7][3] = {
        { { "OK", 1 }, { NULL, 0 }, { NULL, 0 } },          { { "OK", 1 }, { "Cancel", 2 }, { NULL, 0 } },
        { { "Abort", 3 }, { "Retry", 4 }, { "Ignore", 5 } }, { { "Yes", 6 }, { "No", 7 }, { "Cancel", 2 } },
        { { "Yes", 6 }, { "No", 7 }, { NULL, 0 } },          { { "Retry", 4 }, { "Cancel", 2 }, { NULL, 0 } },
        { { "Cancel", 2 }, { "Try Again", 10 }, { "Continue", 11 } },
    };
    win32_runtime_t *rt = win32_runtime_active();
    const unsigned set = type & 0xFU, first = (type >> 8) & 0xFU;
    w32_log(rt, "WIN32_MESSAGE_BOX title=");
    w32_log(rt, title);
    w32_log(rt, " text=");
    w32_log(rt, text);
    w32_log(rt, "\n");
    if (set > 6U) { win32_set_last_error(rt, 1438U); return 0ULL; }   /* ERROR_INVALID_MSGBOX_STYLE */
    if (rt == NULL || rt->hooks == NULL || rt->hooks->wait_input == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);          /* nobody could press a button */
        return 0ULL;
    }
    int count = 0;
    while (count < 3 && sets[set][count].label != NULL) ++count;
    const int button_w = 96, button_h = 32, gap = 10, pad = 20;
    WIN32_RECT need = { 0, 0, 420, 0 };
    (void)gdi_draw_text(0ULL, text, &need, DT_WORDBREAK_ | DT_CALCRECT_ | DT_NOPREFIX_);
    int cx = need.right, title_w = 0;
    gdi_measure(title, 0, &title_w, NULL, NULL, NULL);
    if (cx < title_w + U32_CAPTION_BTN) cx = title_w + U32_CAPTION_BTN;
    if (cx < count * (button_w + gap) - gap) cx = count * (button_w + gap) - gap;
    if (cx < 200) cx = 200;
    cx += 2 * pad;
    const int cy = pad + need.bottom + pad + button_h + 14;
    const win32_platform_hooks_t *h = rt->hooks;
    const int sw = h->fb_width != NULL ? h->fb_width(h->ctx) : 1024, sh = h->fb_height != NULL ? h->fb_height(h->ctx) : 768;
    const int full_w = cx + 2 * U32_BORDER_W, full_h = cy + 2 * U32_BORDER_W + U32_CAPTION_H;
    const win32_hwnd_t box = u32_create(0U, "#32770", 0ULL, title, WS_CAPTION_ | WS_SYSMENU_ | WS_POPUP_, (sw - full_w) / 2, (sh - full_h) / 2,
                                        full_w, full_h, owner, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    if (box == 0ULL) return 0ULL;
    const win32_hwnd_t label = u32_create(0U, "STATIC", 0ULL, "", WS_CHILD_ | WIN32_WS_VISIBLE | 0x80U, pad, pad, cx - 2 * pad, need.bottom + 4,
                                          box, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    u32_window_t *l = u32_window(label);
    if (l != NULL && need_buffer(l, 2048U)) l->len = (uint32_t)w32_strlcpy(l->buf, text, l->cap);
    win32_hwnd_t start = 0ULL;
    for (int i = 0; i < count; ++i) {
        const int x = cx - pad - (count - i) * (button_w + gap) + gap;
        const int is_default = i == (int)(first < (unsigned)count ? first : 0U);
        const win32_hwnd_t b = u32_create(0U, "BUTTON", 0ULL, sets[set][i].label, WS_CHILD_ | WIN32_WS_VISIBLE | WS_TABSTOP_ | (is_default ? 1U : 0U),
                                          x, cy - 14 - button_h, button_w, button_h, box, sets[set][i].id, 0ULL, 0ULL, 0ULL, 0ULL, 0);
        if (is_default) start = b;
    }
    u32_window_t *w = u32_window(box), *o = u32_window(owner);
    if (w == NULL || start == 0ULL) { u32_destroy(box); win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY); return 0ULL; }
    w->count = count;
    w->last_focus = start;
    const int was_enabled = o != NULL && o->enabled;
    if (was_enabled) o->enabled = 0U;
    (void)u32_show(box, WIN32_SW_SHOW);
    uint64_t result = 0ULL;
    while ((w = u32_window(box)) != NULL) {
        if (w->state != 0) { result = (uint64_t)w->state; break; }
        WIN32_MSG m;
        if (!u32_get_message(&m, 0ULL, 0U, 0U)) {
            u32_repost_quit(m.wParam);
            break;
        }
        if (!u32_dialog_message(box, &m, 0)) {
            (void)u32_translate(&m);
            (void)u32_dispatch(&m, 0);
        }
    }
    o = u32_window(owner);
    if (o != NULL && was_enabled) o->enabled = 1U;
    u32_destroy(box);
    return result;
}

/* --- All of them --- */

uint64_t u32_control_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    const win32_hwnd_t self = u32_handle(w);
    if (msg == WM_SETFONT_) {
        w->font = wp;
        if (lp != 0ULL) u32_invalidate(w, NULL, 0);
        return 0ULL;
    }
    if (msg == WM_GETFONT_) return w->font;
    if (msg == WM_ERASEBKGND_ && w->builtin != U32_DIALOG) return 1ULL;   /* painting covers it all */
    if (msg == WIN32_WM_PAINT && w->builtin != U32_DIALOG) {
        WIN32_PAINTSTRUCT ps;
        const uint64_t args[2] = { self, (uint64_t)(uintptr_t)&ps };
        gfx_t g;
        if (u32_begin_paint(args) == 0ULL) return 0ULL;
        if (gdi_open(ps.hdc, &g)) {
            const uint64_t hdc = ps.hdc;
            if (w->builtin == U32_BUTTON) paint_button(w, hdc, &g);
            else if (w->builtin == U32_EDIT) paint_edit(w, hdc, &g);
            else if (w->builtin == U32_STATIC) paint_static(w, hdc, &g);
            else paint_list(w, hdc, &g);
        }
        (void)u32_end_paint(args);
        return 0ULL;
    }
    switch (w->builtin) {
    case U32_BUTTON:  return button_proc(w, msg, wp, lp, wide);
    case U32_EDIT:    return edit_proc(w, msg, wp, lp, wide);
    case U32_STATIC:  return static_proc(w, msg, wp, lp, wide);
    case U32_LISTBOX: return list_proc(w, msg, wp, lp, wide);
    case U32_DIALOG:  return dialog_proc(w, msg, wp, lp, wide);
    default:          return u32_def_proc(self, msg, wp, lp, wide);
    }
}
