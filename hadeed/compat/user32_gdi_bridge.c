/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * user32 windows, messages, input and timers for one guest thread. Windows
 * overlap and nest; drawing is clipped to what is visible of each. The frame
 * (title bar, maximize and close buttons) is drawn here in Hadeed's style.
 * There is no task bar while a guest runs, so a window cannot be minimized. */
#include "user32_internal.h"

#define HWND_TAG        0x2000U
#define PROC_TAG        0xFFFF0100ULL     /* + enum u32_builtin: the class procedure of a control */
#define CURSOR_TAG      0x00070000ULL
#define ICON_TAG        0x00080000ULL
#define CW_USEDEFAULT_  ((int)0x80000000U)
#define ERROR_INVALID_WINDOW_HANDLE_ 1400U
#define ERROR_TLW_WITH_WSCHILD_      1406U
#define SC_MAXIMIZE_    0xF030U
#define SC_CLOSE_       0xF060U
#define SC_RESTORE_     0xF120U
#define CS_DBLCLKS_     0x0008U
#define VK_TAB_         0x09U
#define VK_RETURN_      0x0DU
#define VK_ESCAPE_      0x1BU
#define VK_F4_          0x73U
#define DOUBLE_CLICK_MS 500U
#define MAX_PIECES      256U

typedef struct {
    char     name[64];
    uint64_t wndproc, hbr_bg, hinstance;
    uint32_t style, extra;
    uint8_t  used, wide;
} u32_class_t;

typedef struct {
    win32_hwnd_t hwnd;
    uint64_t id, proc, next;
    uint32_t period;
    uint8_t  used;
} u32_timer_t;

static u32_class_t  g_classes[U32_MAX_CLASSES];
static u32_window_t g_windows[U32_MAX_WINDOWS];
static WIN32_MSG    g_msg_q[U32_MAX_MSGS];
static uint32_t     g_msg_head, g_msg_tail;
static u32_timer_t  g_timers[U32_MAX_TIMERS];
static uint64_t     g_timer_ids;
static int          g_quit_posted;
static uint64_t     g_quit_code;
static uint32_t     g_z_next, g_stamp = 1U, g_cascade;
static win32_hwnd_t g_focus, g_active;
static win32_hwnd_t g_capture;          /* takes every mouse message */
static int          g_capture_auto;     /* a held button took it, not SetCapture */
static uint32_t     g_key_state;        /* U32_KS_* bits */
static uint8_t      g_key_down[256], g_key_hit[256], g_key_toggle[256];
static int          g_mouse_x, g_mouse_y;
static uint64_t     g_cursor;
static int          g_cursor_count;
static uint32_t     g_caption_press;    /* window index + 1 whose frame button is held */
static int          g_caption_button, g_caption_inside;
static uint32_t     g_drag;             /* window index + 1 being moved */
static int          g_drag_dx, g_drag_dy;
static uint64_t     g_click_time;
static win32_hwnd_t g_click_window;
static int          g_click_x, g_click_y;
static uint32_t     g_click_msg;

static uint64_t fail(uint32_t error)
{
    win32_set_last_error(win32_runtime_active(), error);
    return 0ULL;
}

static const win32_platform_hooks_t *hooks_now(void)
{
    const win32_runtime_t *rt = win32_runtime_active();
    return rt != NULL ? rt->hooks : NULL;
}

static u32_box_t screen_box(void)
{
    const win32_platform_hooks_t *h = hooks_now();
    return (u32_box_t){ 0, 0, h != NULL && h->fb_width != NULL ? h->fb_width(h->ctx) : 1024,
                        h != NULL && h->fb_height != NULL ? h->fb_height(h->ctx) : 768 };
}

static int box_and(u32_box_t *a, const u32_box_t *b)
{
    if (a->x0 < b->x0) a->x0 = b->x0;
    if (a->y0 < b->y0) a->y0 = b->y0;
    if (a->x1 > b->x1) a->x1 = b->x1;
    if (a->y1 > b->y1) a->y1 = b->y1;
    return a->x0 < a->x1 && a->y0 < a->y1;
}

static int box_has(const u32_box_t *b, int x, int y) { return x >= b->x0 && x < b->x1 && y >= b->y0 && y < b->y1; }

/* --- Windows --- */

u32_window_t *u32_window(win32_hwnd_t hwnd)
{
    const uint64_t low = hwnd & 0xFFFFULL;
    if (low < HWND_TAG || low >= HWND_TAG + U32_MAX_WINDOWS) return NULL;
    u32_window_t *w = &g_windows[low - HWND_TAG];
    return w->used && (uint64_t)w->gen == (hwnd >> 16) ? w : NULL;
}

u32_window_t *u32_slot(uint32_t index) { return index < U32_MAX_WINDOWS && g_windows[index].used ? &g_windows[index] : NULL; }
static uint32_t index_of(const u32_window_t *w) { return (uint32_t)(w - g_windows); }
win32_hwnd_t u32_handle(const u32_window_t *w) { return ((uint64_t)w->gen << 16) | (HWND_TAG + index_of(w)); }
uint32_t u32_layout_stamp(void) { return g_stamp; }
win32_hwnd_t u32_focus(void) { return g_focus; }
win32_hwnd_t u32_active(void) { return g_active; }
uint32_t u32_key_state(void) { return g_key_state; }

static int is_child(const u32_window_t *w) { return (w->style & WS_CHILD_) != 0U; }

static u32_window_t *root_of(u32_window_t *w)
{
    while (w != NULL && is_child(w)) w = u32_window(w->parent);
    return w;
}

static int has_caption(uint32_t style)
{
    /* An overlapped window always gets a title bar. */
    return (style & WS_CAPTION_) == WS_CAPTION_ || (style & (WS_CHILD_ | WS_POPUP_)) == 0U;
}

/* Frame thickness: left, right and bottom are the same. */
static void frame_size(uint32_t style, uint32_t exstyle, int *border, int *top)
{
    const int caption = has_caption(style);
    *border = caption || (style & WS_BORDER_) != 0U || (exstyle & WS_EX_CLIENTEDGE_) != 0U ? U32_BORDER_W : 0;
    *top = *border + (caption ? U32_CAPTION_H : 0);
}

u32_box_t u32_outer_box(const u32_window_t *w)
{
    u32_box_t b = { w->x, w->y, w->x + w->w, w->y + w->h };
    if (is_child(w)) {
        const u32_window_t *p = u32_window(w->parent);
        if (p != NULL) {
            const u32_box_t c = u32_client_box(p);
            b.x0 += c.x0; b.x1 += c.x0;
            b.y0 += c.y0; b.y1 += c.y0;
        }
    }
    return b;
}

u32_box_t u32_client_box(const u32_window_t *w)
{
    u32_box_t b = u32_outer_box(w);
    int border = 0, top = 0;
    frame_size(w->style, w->exstyle, &border, &top);
    b.x0 += border;
    b.y0 += top;
    b.x1 = b.x1 - border < b.x0 ? b.x0 : b.x1 - border;
    b.y1 = b.y1 - border < b.y0 ? b.y0 : b.y1 - border;
    return b;
}

int u32_shown(const u32_window_t *w)
{
    for (; w != NULL; w = u32_window(w->parent)) {
        if (!w->visible || w->destroying) return 0;
        if (!is_child(w)) return 1;
    }
    return 0;
}

/* Cuts box b out of the pieces. A frame of pieces that no longer fits is
 * left undrawn, never drawn over another window. */
static unsigned cut(u32_box_t *p, unsigned n, const u32_box_t *b)
{
    static u32_box_t out[MAX_PIECES];
    unsigned m = 0U;
    for (unsigned i = 0U; i < n; ++i) {
        u32_box_t in = p[i];
        if (!box_and(&in, b)) {
            if (m < MAX_PIECES) out[m++] = p[i];
            continue;
        }
        const u32_box_t part[4] = {
            { p[i].x0, p[i].y0, p[i].x1, in.y0 }, { p[i].x0, in.y1, p[i].x1, p[i].y1 },
            { p[i].x0, in.y0, in.x0, in.y1 },     { in.x1, in.y0, p[i].x1, in.y1 },
        };
        for (unsigned k = 0U; k < 4U; ++k)
            if (part[k].x0 < part[k].x1 && part[k].y0 < part[k].y1 && m < MAX_PIECES) out[m++] = part[k];
    }
    memcpy(p, out, m * sizeof out[0]);
    return m;
}

const u32_box_t *u32_visible_region(const u32_window_t *w, int frame, unsigned *count)
{
    static u32_box_t pieces[MAX_PIECES];
    const u32_box_t screen = screen_box();
    u32_box_t area = frame ? u32_outer_box(w) : u32_client_box(w);
    unsigned n = 0U;
    *count = 0U;
    if (!u32_shown(w) || !box_and(&area, &screen)) return pieces;
    for (const u32_window_t *c = w; is_child(c);) {
        c = u32_window(c->parent);
        if (c == NULL) return pieces;
        const u32_box_t inside = u32_client_box(c);
        if (!box_and(&area, &inside)) return pieces;
    }
    pieces[n++] = area;
    if (!frame) {
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS && n != 0U; ++i) {
            const u32_window_t *c = &g_windows[i];
            if (!c->used || !c->visible || c->destroying || !is_child(c) || c->parent != u32_handle(w) || u32_is_group_box(c)) continue;
            const u32_box_t b = u32_outer_box(c);
            n = cut(pieces, n, &b);
        }
    }
    /* Whatever is above w, or above a parent of w, beside it. */
    for (const u32_window_t *c = w; c != NULL; c = is_child(c) ? u32_window(c->parent) : NULL) {
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS && n != 0U; ++i) {
            const u32_window_t *o = &g_windows[i];
            if (!o->used || !o->visible || o->destroying || o == c || o->z <= c->z || is_child(o) != is_child(c)) continue;
            if (is_child(c) && (o->parent != c->parent || u32_is_group_box(o))) continue;
            const u32_box_t b = u32_outer_box(o);
            n = cut(pieces, n, &b);
        }
    }
    *count = n;
    return pieces;
}

/* --- Painting --- */

static u32_box_t caption_button(const u32_window_t *w, int which)   /* 0 close, 1 maximize; frame coordinates */
{
    const int right = w->w - U32_BORDER_W - which * U32_CAPTION_BTN;
    return (u32_box_t){ right - U32_CAPTION_BTN, U32_BORDER_W, right, U32_BORDER_W + U32_CAPTION_H };
}

static int has_button(const u32_window_t *w, int which)
{
    return (w->style & WS_SYSMENU_) != 0U && (which == 0 || (w->style & WS_MAXIMIZEBOX_) != 0U);
}

static void paint_frame(const u32_window_t *w)
{
    int border = 0, top = 0;
    frame_size(w->style, w->exstyle, &border, &top);
    if (border == 0) return;
    gfx_t g;
    memset(&g, 0, sizeof g);
    g.screen = 1;
    const u32_box_t outer = u32_outer_box(w);
    g.ox = outer.x0;
    g.oy = outer.y0;
    g.clip = u32_visible_region(w, 1, &g.clips);
    gfx_frame(&g, 0, 0, w->w, w->h, gdi_abgr(gdi_sys_color(is_child(w) ? COLOR_BTNSHADOW_ : COLOR_WINDOWFRAME_)));
    if (top == border) return;
    const int active = g_active == u32_handle(w);
    const uint32_t ink = gdi_abgr(gdi_sys_color(active ? COLOR_WINDOWTEXT_ : COLOR_GRAYTEXT_));
    gfx_fill(&g, border, border, w->w - border, top, gdi_abgr(gdi_sys_color(COLOR_WINDOW_)));
    if (active) gfx_fill(&g, 0, 0, w->w, 3, gdi_abgr(gdi_sys_color(COLOR_HIGHLIGHT_)));
    int right = w->w - border;
    for (int k = 0; k < 2; ++k) {
        if (!has_button(w, k)) continue;
        const u32_box_t b = caption_button(w, k);
        const int held = g_caption_press == index_of(w) + 1U && g_caption_button == k && g_caption_inside;
        const uint32_t mark = held && k == 0 ? 0xFFFFFFFFU : ink;
        if (held) gfx_fill(&g, b.x0, b.y0, b.x1, b.y1, k == 0 ? gdi_abgr(0x001C2BC4U) : gdi_abgr(gdi_sys_color(COLOR_BTNSHADOW_)));
        const int cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2;
        if (k == 1) {
            gfx_frame(&g, cx - 5, cy - 5, cx + 5, cy + 5, mark);
            if (w->maximized) gfx_fill(&g, cx - 3, cy - 7, cx + 7, cy - 6, mark);
        } else {
            for (int i = -5; i < 5; ++i) {
                gfx_fill(&g, cx + i, cy + i, cx + i + 2, cy + i + 1, mark);
                gfx_fill(&g, cx - i - 1, cy + i, cx - i + 1, cy + i + 1, mark);
            }
        }
        right = b.x0;
    }
    int tw = 0, th = 0;
    gdi_measure(w->title, 0, &tw, &th, NULL, NULL);
    const u32_box_t room = { border + 12, border, right - 4, top };
    gfx_text(&g, room.x0, border + (U32_CAPTION_H - th) / 2, &room, w->title, ink);
}

void u32_invalidate(u32_window_t *w, const u32_box_t *part, int erase)
{
    if (!u32_shown(w)) return;
    const u32_box_t client = u32_client_box(w);
    u32_box_t b = { 0, 0, client.x1 - client.x0, client.y1 - client.y0 };
    const int fits = part == NULL ? b.x0 < b.x1 && b.y0 < b.y1 : box_and(&b, part);
    if (erase) w->erase = 1U;
    w->paint_pending = 1U;
    if (!fits) return;
    if (w->update.x0 >= w->update.x1) {
        w->update = b;
    } else {
        if (b.x0 < w->update.x0) w->update.x0 = b.x0;
        if (b.y0 < w->update.y0) w->update.y0 = b.y0;
        if (b.x1 > w->update.x1) w->update.x1 = b.x1;
        if (b.y1 > w->update.y1) w->update.y1 = b.y1;
    }
    /* A group box lets its parent show through, so it is drawn again after it. */
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && is_child(&g_windows[i]) && g_windows[i].parent == u32_handle(w) && u32_is_group_box(&g_windows[i]))
            u32_invalidate(&g_windows[i], NULL, 0);
}

/* Draws again the part of w and its children inside a screen rectangle. */
static void refresh(u32_window_t *w, const u32_box_t *screen_part)
{
    u32_box_t hit = u32_outer_box(w);
    if (!w->visible || w->destroying || !box_and(&hit, screen_part)) return;
    paint_frame(w);
    const u32_box_t client = u32_client_box(w);
    const u32_box_t part = { hit.x0 - client.x0, hit.y0 - client.y0, hit.x1 - client.x0, hit.y1 - client.y0 };
    u32_invalidate(w, &part, 1);
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && is_child(&g_windows[i]) && g_windows[i].parent == u32_handle(w)) refresh(&g_windows[i], screen_part);
}

/* A window no longer covers this screen rectangle. */
static void expose(const u32_window_t *w, const u32_box_t *area)
{
    if (is_child(w)) {
        u32_window_t *p = u32_window(w->parent);
        if (p != NULL && u32_shown(p)) refresh(p, area);
        return;
    }
    const win32_platform_hooks_t *h = hooks_now();
    if (h != NULL && h->fb_restore != NULL) h->fb_restore(h->ctx, area->x0, area->y0, area->x1 - area->x0, area->y1 - area->y0);
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && !is_child(&g_windows[i])) refresh(&g_windows[i], area);
}

static uint64_t pack_point(int x, int y)
{
    return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint32_t)(uint16_t)(int16_t)x;
}

static void send_size(win32_hwnd_t hwnd)
{
    const u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return;
    const u32_box_t c = u32_client_box(w);
    (void)u32_send(hwnd, WM_SIZE_, w->maximized ? 2ULL : 0ULL, pack_point(c.x1 - c.x0, c.y1 - c.y0), w->wide);
}

static void send_move(win32_hwnd_t hwnd)
{
    const u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return;
    int border = 0, top = 0;
    frame_size(w->style, w->exstyle, &border, &top);
    (void)u32_send(hwnd, WM_MOVE_, 0ULL, pack_point(w->x + border, w->y + top), w->wide);
}

static void place(win32_hwnd_t hwnd, int x, int y, int cx, int cy)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return;
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (!is_child(w) && has_caption(w->style)) {
        if (cx < 120) cx = 120;
        if (cy < U32_CAPTION_H + 2 * U32_BORDER_W) cy = U32_CAPTION_H + 2 * U32_BORDER_W;
    }
    const int moved = x != w->x || y != w->y, sized = cx != w->w || cy != w->h;
    if (!moved && !sized) return;
    const u32_box_t old = u32_outer_box(w);
    const int shown = u32_shown(w);
    w->x = x; w->y = y; w->w = cx; w->h = cy;
    ++g_stamp;
    if (shown) {
        const u32_box_t now = u32_outer_box(w);
        expose(w, &old);
        refresh(w, &now);
    }
    if (moved) send_move(hwnd);
    if (sized) send_size(hwnd);
}

static void maximize(win32_hwnd_t hwnd, int on)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL || w->maximized == (uint8_t)on || is_child(w)) return;
    const u32_box_t s = screen_box();
    w->maximized = (uint8_t)on;
    if (on) {
        w->nx = w->x; w->ny = w->y; w->nw = w->w; w->nh = w->h;
        place(hwnd, 0, 0, s.x1, s.y1);
    } else {
        place(hwnd, w->nx, w->ny, w->nw, w->nh);
    }
}

/* --- Focus and activation --- */

static int inside(win32_hwnd_t hwnd, win32_hwnd_t ancestor)
{
    for (const u32_window_t *w = u32_window(hwnd); w != NULL; w = is_child(w) ? u32_window(w->parent) : NULL)
        if (u32_handle(w) == ancestor) return 1;
    return 0;
}

void u32_set_focus(win32_hwnd_t hwnd)
{
    const win32_hwnd_t old = g_focus;
    u32_window_t *w = u32_window(hwnd);
    if (hwnd == old) return;
    g_focus = w != NULL ? hwnd : 0ULL;
    if (w != NULL) {
        u32_window_t *root = root_of(w);
        if (root != NULL) root->last_focus = hwnd;
    }
    const u32_window_t *o = u32_window(old);
    if (o != NULL) (void)u32_send(old, WM_KILLFOCUS_, g_focus, 0ULL, o->wide);
    if (g_focus == hwnd && u32_window(hwnd) != NULL) (void)u32_send(hwnd, WM_SETFOCUS_, old, 0ULL, w->wide);
}

static void raise_window(u32_window_t *w)
{
    int above = 0;
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        const u32_window_t *o = &g_windows[i];
        if (o->used && o->visible && !is_child(o) && o->z > w->z) above = 1;
    }
    if (above) {
        w->z = ++g_z_next;
        ++g_stamp;
        const u32_box_t b = u32_outer_box(w);
        refresh(w, &b);
    }
    /* What it owns stays above it. */
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        u32_window_t *o = &g_windows[i];
        if (o->used && o->visible && !is_child(o) && o->parent == u32_handle(w)) raise_window(o);
    }
}

static void activate(win32_hwnd_t hwnd, int by_click)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL || is_child(w) || !w->enabled || !w->visible) return;
    raise_window(w);
    if (g_active == hwnd) return;
    const win32_hwnd_t old = g_active;
    g_active = hwnd;
    u32_window_t *o = u32_window(old);
    if (o != NULL) {
        paint_frame(o);
        (void)u32_send(old, WM_ACTIVATE_, 0ULL, hwnd, o->wide);
    }
    w = u32_window(hwnd);
    if (w == NULL) return;
    paint_frame(w);
    (void)u32_send(hwnd, WM_ACTIVATE_, by_click ? 2ULL : 1ULL, old, w->wide);
    w = u32_window(hwnd);
    if (w != NULL && g_active == hwnd && !inside(g_focus, hwnd))
        u32_set_focus(inside(w->last_focus, hwnd) ? w->last_focus : hwnd);
}

static void activate_next(win32_hwnd_t preferred)
{
    u32_window_t *best = u32_window(preferred);
    if (best != NULL) best = root_of(best);
    if (best == NULL || !best->visible || best->destroying || !best->enabled) {
        best = NULL;
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            u32_window_t *o = &g_windows[i];
            if (o->used && o->visible && o->enabled && !o->destroying && !is_child(o) && (best == NULL || o->z > best->z)) best = o;
        }
    }
    if (best != NULL) activate(u32_handle(best), 0);
}

uint64_t u32_show(win32_hwnd_t hwnd, int cmd)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    const uint64_t prev = w->visible ? WIN32_TRUE : WIN32_FALSE;
    const int wide = w->wide;
    if (cmd == WIN32_SW_HIDE) {
        if (!w->visible) return prev;
        const int shown = u32_shown(w);
        const u32_box_t b = u32_outer_box(w);
        w->visible = 0U;
        w->style &= ~WIN32_WS_VISIBLE;
        ++g_stamp;
        if (shown) expose(w, &b);
        (void)u32_send(hwnd, WM_SHOWWINDOW_, 0ULL, 0ULL, wide);
        if (inside(g_focus, hwnd)) u32_set_focus(0ULL);
        if (g_active == hwnd) { g_active = 0ULL; w = u32_window(hwnd); activate_next(w != NULL ? w->parent : 0ULL); }
        return prev;
    }
    if (!w->visible) {
        w->visible = 1U;
        w->style |= WIN32_WS_VISIBLE;
        if (!is_child(w)) w->z = ++g_z_next;
        ++g_stamp;
        (void)u32_send(hwnd, WM_SHOWWINDOW_, 1ULL, 0ULL, wide);
        w = u32_window(hwnd);
        if (w == NULL) return prev;
        const u32_box_t b = u32_outer_box(w);
        if (u32_shown(w)) refresh(w, &b);
        if (!w->shown_once && !is_child(w)) {
            w->shown_once = 1U;
            send_size(hwnd);
            send_move(hwnd);
        }
    }
    w = u32_window(hwnd);
    if (w == NULL) return prev;
    if (cmd == 3) maximize(hwnd, 1);                       /* SW_SHOWMAXIMIZED */
    else if (cmd == 9 || cmd == 1) maximize(hwnd, 0);      /* SW_RESTORE, SW_SHOWNORMAL */
    if (!is_child(w) && cmd != 4 && cmd != 8) activate(hwnd, 0);   /* not SW_SHOWNOACTIVATE, SW_SHOWNA */
    return prev;
}

/* --- Classes, creation, destruction --- */

static u32_class_t *find_class(const char *name, uint64_t atom)
{
    if (name == NULL) return atom >= 1ULL && atom <= U32_MAX_CLASSES && g_classes[atom - 1U].used ? &g_classes[atom - 1U] : NULL;
    for (uint32_t i = 0U; i < U32_MAX_CLASSES; ++i)
        if (g_classes[i].used && w32_strieq(g_classes[i].name, name)) return &g_classes[i];
    return NULL;
}

static uint64_t register_class(uint32_t style, uint64_t proc, int32_t extra, uint64_t hinst, uint64_t brush, uint64_t name_ptr, int wide)
{
    char name[64];
    if (proc == 0ULL || name_ptr <= 0xFFFFULL || extra < 0 || u32_text_in(name_ptr, wide, -1, name, sizeof name) == 0U)
        return fail(WIN32_ERROR_INVALID_PARAMETER);
    if ((uint32_t)extra > U32_EXTRA_BYTES) return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
    if (find_class(name, 0ULL) != NULL || u32_builtin_class(name) != U32_GUEST) return fail(WIN32_ERROR_CLASS_EXISTS);
    for (uint32_t i = 0U; i < U32_MAX_CLASSES; ++i) {
        u32_class_t *c = &g_classes[i];
        if (c->used) continue;
        memset(c, 0, sizeof *c);
        c->used = 1U;
        c->wide = (uint8_t)wide;
        w32_strlcpy(c->name, name, sizeof c->name);
        c->wndproc = proc;
        c->hbr_bg = brush;
        c->hinstance = hinst;
        c->style = style;
        c->extra = (uint32_t)extra;
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
        return i + 1U;
    }
    return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
}

static uint64_t register_a(const uint64_t *a, int wide)
{
    const WIN32_WNDCLASSA *c = (const WIN32_WNDCLASSA *)(uintptr_t)a[0];
    if (c == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    return register_class(c->style, c->lpfnWndProc, c->cbWndExtra, c->hInstance, c->hbrBackground, (uint64_t)(uintptr_t)c->lpszClassName, wide);
}

/* The small icon is not kept: no caption shows one. */
static uint64_t register_ex(const uint64_t *a, int wide)
{
    const WIN32_WNDCLASSEXA *c = (const WIN32_WNDCLASSEXA *)(uintptr_t)a[0];
    if (c == NULL || c->cbSize != (uint32_t)sizeof *c) return fail(WIN32_ERROR_INVALID_PARAMETER);
    return register_class(c->style, c->lpfnWndProc, c->cbWndExtra, c->hInstance, c->hbrBackground, (uint64_t)(uintptr_t)c->lpszClassName, wide);
}

static uint64_t u_RegisterClassA(const uint64_t *a) { return register_a(a, 0); }
static uint64_t u_RegisterClassW(const uint64_t *a) { return register_a(a, 1); }
static uint64_t u_RegisterClassExA(const uint64_t *a) { return register_ex(a, 0); }
static uint64_t u_RegisterClassExW(const uint64_t *a) { return register_ex(a, 1); }

static uint64_t unregister(const uint64_t *a, int wide)
{
    char name[64];
    const int by_atom = a[0] <= 0xFFFFULL;
    if (!by_atom) (void)u32_text_in(a[0], wide, -1, name, sizeof name);
    u32_class_t *c = find_class(by_atom ? NULL : name, a[0]);
    if (c == NULL) return fail(WIN32_ERROR_CLASS_NOT_FOUND);
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && g_windows[i].class_index == (uint32_t)(c - g_classes) + 1U) return fail(1412U);  /* ERROR_CLASS_HAS_WINDOWS */
    c->used = 0U;
    return WIN32_TRUE;
}
static uint64_t u_UnregisterClassA(const uint64_t *a) { return unregister(a, 0); }
static uint64_t u_UnregisterClassW(const uint64_t *a) { return unregister(a, 1); }

typedef struct {
    uint64_t lpCreateParams, hInstance, hMenu, hwndParent;
    int32_t  cy, cx, y, x;
    uint32_t style, pad0;
    uint64_t lpszName, lpszClass;
    uint32_t dwExStyle, pad1;
} create_struct_t;
_Static_assert(sizeof(create_struct_t) == 80U, "CREATESTRUCT x64 size");

win32_hwnd_t u32_create(uint32_t exstyle, const char *cls_name, uint64_t atom, const char *title, uint32_t style,
                        int x, int y, int w, int h, win32_hwnd_t parent, uint64_t id, uint64_t hinst,
                        uint64_t param, uint64_t raw_title, uint64_t raw_class, int wide)
{
    const u32_class_t *cls = find_class(cls_name, atom);
    const enum u32_builtin builtin = cls == NULL && cls_name != NULL ? u32_builtin_class(cls_name) : U32_GUEST;
    if (cls == NULL && builtin == U32_GUEST) return fail(WIN32_ERROR_CLASS_NOT_FOUND);
    const u32_window_t *p = u32_window(parent);
    if ((style & WS_CHILD_) != 0U && p == NULL) return fail(parent == 0ULL ? ERROR_TLW_WITH_WSCHILD_ : ERROR_INVALID_WINDOW_HANDLE_);
    if ((style & WS_CHILD_) == 0U) {
        if (p != NULL) parent = u32_handle(root_of(u32_window(parent)));
        if (has_caption(style)) style |= WS_CAPTION_;
        if (x == CW_USEDEFAULT_) {
            x = 40 + (int)(g_cascade % 8U) * 28;
            y = 40 + (int)(g_cascade % 8U) * 28;
            ++g_cascade;
        } else if (y == CW_USEDEFAULT_) {
            y = 40;
        }
        if (w == CW_USEDEFAULT_) { w = 640; h = 480; }
        if (h == CW_USEDEFAULT_) h = 480;
    } else {
        if (x == CW_USEDEFAULT_) x = y = 0;
        if (w == CW_USEDEFAULT_) w = h = 0;
    }
    u32_window_t *n = NULL;
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS && n == NULL; ++i)
        if (!g_windows[i].used) n = &g_windows[i];
    if (n == NULL) return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
    char *const buf = n->buf;
    const uint32_t cap = n->cap, gen = n->gen;
    memset(n, 0, sizeof *n);
    n->buf = buf;
    n->cap = cap;
    n->gen = gen;
    n->used = n->enabled = 1U;
    if ((style & WS_DISABLED_) != 0U) n->enabled = 0U;
    n->builtin = (uint8_t)builtin;
    n->wide = (uint8_t)(cls != NULL ? cls->wide : wide);
    if (cls != NULL) {
        n->wndproc = cls->wndproc;
        n->hbr_bg = cls->hbr_bg;
        n->class_style = cls->style;
        n->class_index = (uint32_t)(cls - g_classes) + 1U;
        n->extra_bytes = cls->extra;
    } else {
        n->class_style = CS_DBLCLKS_;
        n->hbr_bg = COLOR_BTNFACE_ + 1U;
    }
    n->hinstance = hinst;
    n->parent = parent;
    n->id = id;
    n->style = style & ~WIN32_WS_VISIBLE;
    n->exstyle = exstyle;
    n->z = ++g_z_next;
    n->x = x; n->y = y;
    n->w = w < 0 ? 0 : w; n->h = h < 0 ? 0 : h;
    if ((style & WS_CHILD_) == 0U && has_caption(style)) {
        if (n->w < 120) n->w = 120;
        if (n->h < U32_CAPTION_H + 2) n->h = U32_CAPTION_H + 2;
    }
    if (title != NULL) w32_strlcpy(n->title, title, sizeof n->title);
    ++g_stamp;
    const win32_hwnd_t hwnd = u32_handle(n);
    create_struct_t cs;
    memset(&cs, 0, sizeof cs);
    cs.lpCreateParams = param;
    cs.hInstance = hinst;
    cs.hMenu = id;
    cs.hwndParent = parent;
    cs.cx = n->w; cs.cy = n->h; cs.x = n->x; cs.y = n->y;
    cs.style = style;
    cs.lpszName = raw_title;
    cs.lpszClass = raw_class;
    cs.dwExStyle = exstyle;
    if (u32_send(hwnd, WM_NCCREATE_, 0ULL, (uint64_t)(uintptr_t)&cs, wide) == 0ULL ||
        (u32_window(hwnd) != NULL && (int32_t)u32_send(hwnd, WM_CREATE_, 0ULL, (uint64_t)(uintptr_t)&cs, wide) == -1)) {
        u32_destroy(hwnd);
        return 0ULL;
    }
    if (u32_window(hwnd) == NULL) return 0ULL;
    if ((style & WS_CHILD_) != 0U) {
        send_size(hwnd);
        send_move(hwnd);
    }
    if ((style & WIN32_WS_VISIBLE) != 0U) (void)u32_show(hwnd, WIN32_SW_SHOW);
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    return u32_window(hwnd) != NULL ? hwnd : 0ULL;
}

static uint64_t create_guest(const uint64_t *a, int wide)
{
    char cls[64];
    static char title[4096];
    const int by_atom = a[1] <= 0xFFFFULL;
    if (!by_atom) (void)u32_text_in(a[1], wide, -1, cls, sizeof cls);
    title[0] = '\0';
    if (a[2] > 0xFFFFULL) (void)u32_text_in(a[2], wide, -1, title, sizeof title);
    return u32_create((uint32_t)a[0], by_atom ? NULL : cls, a[1], title, (uint32_t)a[3], (int32_t)a[4], (int32_t)a[5], (int32_t)a[6],
                      (int32_t)a[7], a[8], a[9], a[10], a[11], a[2], a[1], wide);
}
static uint64_t u_CreateWindowExA(const uint64_t *a) { return create_guest(a, 0); }
static uint64_t u_CreateWindowExW(const uint64_t *a) { return create_guest(a, 1); }

void u32_destroy(win32_hwnd_t hwnd)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL || w->destroying) return;
    const int wide = w->wide;
    const win32_hwnd_t parent = w->parent;
    /* Windows it owns go first. */
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && !is_child(&g_windows[i]) && g_windows[i].parent == hwnd) u32_destroy(u32_handle(&g_windows[i]));
    w = u32_window(hwnd);
    if (w == NULL) return;
    const int shown = u32_shown(w);
    const u32_box_t area = u32_outer_box(w);
    w->destroying = 1U;
    ++g_stamp;
    if (shown) expose(w, &area);
    const int was_active = g_active == hwnd;
    if (inside(g_focus, hwnd)) g_focus = 0ULL;
    if (inside(g_capture, hwnd)) g_capture = 0ULL;
    (void)u32_send(hwnd, WIN32_WM_DESTROY, 0ULL, 0ULL, wide);
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && is_child(&g_windows[i]) && g_windows[i].parent == hwnd) u32_destroy(u32_handle(&g_windows[i]));
    (void)u32_send(hwnd, WM_NCDESTROY_, 0ULL, 0ULL, wide);
    w = u32_window(hwnd);
    if (w == NULL) return;
    for (uint32_t i = 0U; i < U32_MAX_TIMERS; ++i)
        if (g_timers[i].used && g_timers[i].hwnd == hwnd) g_timers[i].used = 0U;
    if (g_caption_press == index_of(w) + 1U) g_caption_press = 0U;
    if (g_drag == index_of(w) + 1U) g_drag = 0U;
    /* Its queued messages die with it. */
    uint32_t keep = g_msg_head;
    for (uint32_t pos = g_msg_head; pos != g_msg_tail; pos = (pos + 1U) % U32_MAX_MSGS) {
        if (g_msg_q[pos].hwnd == hwnd) continue;
        g_msg_q[keep] = g_msg_q[pos];
        keep = (keep + 1U) % U32_MAX_MSGS;
    }
    g_msg_tail = keep;
    w->used = 0U;
    w->gen = (w->gen + 1U) & 0x3FFFU;
    if (was_active) {
        g_active = 0ULL;
        activate_next(parent);
    }
}

static uint64_t u_DestroyWindow(const uint64_t *a)
{
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    u32_destroy(a[0]);
    return WIN32_TRUE;
}

/* --- Sending and default handling --- */

uint64_t u32_send(win32_hwnd_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return 0ULL;
    if (w->wndproc != 0ULL) return win32_call_guest((const void *)(uintptr_t)w->wndproc, hwnd, msg, wp, lp);
    return u32_control_proc(w, msg, wp, lp, wide);
}

/* WM_SETTEXT carries a string of the receiving window's kind. */
static uint64_t send_text(win32_hwnd_t hwnd, uint64_t str, int wide)
{
    static uint16_t converted[2048];
    static char utf8[4096];
    const u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (w->wndproc == 0ULL || w->wide == (uint8_t)wide || str == 0ULL) return u32_send(hwnd, WM_SETTEXT_, 0ULL, str, wide);
    (void)u32_text_in(str, wide, -1, utf8, sizeof utf8);
    if (!w->wide) return u32_send(hwnd, WM_SETTEXT_, 0ULL, (uint64_t)(uintptr_t)utf8, 0);
    (void)u32_text_out((uint64_t)(uintptr_t)converted, 1, sizeof converted / sizeof converted[0], utf8);
    return u32_send(hwnd, WM_SETTEXT_, 0ULL, (uint64_t)(uintptr_t)converted, 1);
}

uint64_t u32_def_proc(win32_hwnd_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, int wide)
{
    u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return 0ULL;
    switch (msg) {
    case WM_NCCREATE_:
        return WIN32_TRUE;
    case WIN32_WM_CLOSE:
        u32_destroy(hwnd);
        return 0ULL;
    case WM_SETTEXT_:
        (void)u32_text_in(lp, wide, -1, w->title, sizeof w->title);
        if (u32_shown(w)) paint_frame(w);
        return WIN32_TRUE;
    case WM_GETTEXT_:
        return u32_text_out(lp, wide, (size_t)wp, w->title);
    case WM_GETTEXTLENGTH_:
        return u32_text_units(w->title, wide);
    case WM_ERASEBKGND_: {
        gfx_t g;
        const u32_box_t c = u32_client_box(w);
        if (w->hbr_bg == 0ULL || !gdi_open(wp, &g)) return 0ULL;
        return gdi_fill_with_brush(&g, 0, 0, c.x1 - c.x0, c.y1 - c.y0, w->hbr_bg, 1) ? 1ULL : 0ULL;
    }
    case WIN32_WM_PAINT: {
        WIN32_PAINTSTRUCT ps;
        const uint64_t args[2] = { hwnd, (uint64_t)(uintptr_t)&ps };
        if (u32_begin_paint(args) != 0ULL) (void)u32_end_paint(args);
        return 0ULL;
    }
    case WM_CTLCOLOREDIT_:
    case WM_CTLCOLORLISTBOX_:
        gdi_set_colors(wp, gdi_sys_color(COLOR_WINDOWTEXT_), gdi_sys_color(COLOR_WINDOW_));
        return gdi_sys_brush(COLOR_WINDOW_);
    case WM_CTLCOLORBTN_:
    case WM_CTLCOLORSTATIC_:
        gdi_set_colors(wp, gdi_sys_color(COLOR_WINDOWTEXT_), gdi_sys_color(COLOR_BTNFACE_));
        return gdi_sys_brush(COLOR_BTNFACE_);
    case WIN32_WM_SYSKEYDOWN:
        if (wp == VK_F4_) (void)u32_post(u32_handle(root_of(w)), WM_SYSCOMMAND_, SC_CLOSE_, 0);
        return 0ULL;
    case WM_SYSCOMMAND_:
        if ((wp & 0xFFF0U) == SC_CLOSE_) (void)u32_send(hwnd, WIN32_WM_CLOSE, 0ULL, 0ULL, wide);
        else if ((wp & 0xFFF0U) == SC_MAXIMIZE_) maximize(hwnd, 1);
        else if ((wp & 0xFFF0U) == SC_RESTORE_) maximize(hwnd, 0);
        return 0ULL;
    default:
        return 0ULL;
    }
}

static uint64_t u_DefWindowProcA(const uint64_t *a) { return u32_def_proc(a[0], (uint32_t)a[1], a[2], a[3], 0); }
static uint64_t u_DefWindowProcW(const uint64_t *a) { return u32_def_proc(a[0], (uint32_t)a[1], a[2], a[3], 1); }

static uint64_t send_guest(const uint64_t *a, int wide)
{
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    return u32_send(a[0], (uint32_t)a[1], a[2], a[3], wide);
}
static uint64_t u_SendMessageA(const uint64_t *a) { return send_guest(a, 0); }
static uint64_t u_SendMessageW(const uint64_t *a) { return send_guest(a, 1); }

static uint64_t call_proc(const uint64_t *a, int wide)
{
    if (a[0] > PROC_TAG && a[0] <= PROC_TAG + U32_DIALOG) {
        u32_window_t *w = u32_window(a[1]);
        return w != NULL ? u32_control_proc(w, (uint32_t)a[2], a[3], a[4], wide) : 0ULL;
    }
    return a[0] != 0ULL ? win32_call_guest((const void *)(uintptr_t)a[0], a[1], (uint32_t)a[2], a[3], a[4]) : 0ULL;
}
static uint64_t u_CallWindowProcA(const uint64_t *a) { return call_proc(a, 0); }
static uint64_t u_CallWindowProcW(const uint64_t *a) { return call_proc(a, 1); }

/* --- The message queue --- */

static int queue_push(win32_hwnd_t hwnd, uint32_t message, uint64_t wp, int64_t lp)
{
    const uint32_t next = (g_msg_tail + 1U) % U32_MAX_MSGS;
    if (next == g_msg_head) return 0;
    WIN32_MSG *m = &g_msg_q[g_msg_tail];
    memset(m, 0, sizeof *m);
    m->hwnd = hwnd;
    m->message = message;
    m->wParam = wp;
    m->lParam = lp;
    m->pt.x = g_mouse_x;
    m->pt.y = g_mouse_y;
    g_msg_tail = next;
    return 1;
}

int u32_post(win32_hwnd_t hwnd, uint32_t msg, uint64_t wp, int64_t lp) { return queue_push(hwnd, msg, wp, lp); }

static uint64_t u_PostMessage(const uint64_t *a)
{
    if (a[0] != 0ULL && u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if ((uint32_t)a[1] == WIN32_WM_QUIT) { g_quit_posted = 1; g_quit_code = a[2]; return WIN32_TRUE; }
    return queue_push(a[0], (uint32_t)a[1], a[2], (int64_t)a[3]) ? WIN32_TRUE : fail(1816U);   /* ERROR_NOT_ENOUGH_QUOTA */
}

static u32_window_t *top_window_at(int x, int y)
{
    u32_window_t *best = NULL;
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        u32_window_t *w = &g_windows[i];
        if (!w->used || !w->visible || w->destroying || is_child(w)) continue;
        const u32_box_t b = u32_outer_box(w);
        if (box_has(&b, x, y) && (best == NULL || w->z > best->z)) best = w;
    }
    return best;
}

/* The innermost enabled window at a point of top's client area. */
static u32_window_t *deepest_at(u32_window_t *top, int x, int y)
{
    for (;;) {
        u32_window_t *next = NULL;
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            u32_window_t *c = &g_windows[i];
            if (!c->used || !c->visible || !c->enabled || c->destroying || !is_child(c) || c->parent != u32_handle(top)) continue;
            if (u32_is_group_box(c) || c->builtin == U32_STATIC) continue;   /* the mouse goes through */
            const u32_box_t b = u32_client_box(c);
            if (box_has(&b, x, y) && (next == NULL || c->z > next->z)) next = c;
        }
        if (next == NULL) return top;
        top = next;
    }
}

static void caption_repaint(uint32_t slot) { if (slot != 0U && g_windows[slot - 1U].used) paint_frame(&g_windows[slot - 1U]); }

static uint64_t now_ms(void) { return win32_guest_now_ms(); }

/* Mouse on a frame: buttons act on release over them, the title bar drags. */
static void route_frame(u32_window_t *w, uint32_t msg, int x, int y)
{
    const u32_box_t o = u32_outer_box(w);
    if (msg != WIN32_WM_LBUTTONDOWN || !has_caption(w->style)) return;
    for (int k = 0; k < 2; ++k) {
        const u32_box_t b = caption_button(w, k);
        if (has_button(w, k) && box_has(&b, x - o.x0, y - o.y0)) {
            g_caption_press = index_of(w) + 1U;
            g_caption_button = k;
            g_caption_inside = 1;
            paint_frame(w);
            return;
        }
    }
    if (y - o.y0 < U32_BORDER_W + U32_CAPTION_H && !w->maximized) {
        g_drag = index_of(w) + 1U;
        g_drag_dx = x - w->x;
        g_drag_dy = y - w->y;
    }
}

static int route_mouse(uint32_t msg, uint64_t wp, int x, int y)
{
    g_mouse_x = x;
    g_mouse_y = y;
    if (g_drag != 0U && g_windows[g_drag - 1U].used) {
        if (msg == WIN32_WM_LBUTTONUP) g_drag = 0U;
        return 1;    /* drain_input moves the window once, to the last position */
    }
    if (g_caption_press != 0U && g_windows[g_caption_press - 1U].used) {
        const u32_window_t *w = &g_windows[g_caption_press - 1U];
        const u32_box_t o = u32_outer_box(w), b = caption_button(w, g_caption_button);
        const int in = box_has(&b, x - o.x0, y - o.y0);
        const uint32_t slot = g_caption_press;
        if (msg == WIN32_WM_LBUTTONUP) {
            g_caption_press = 0U;
            if (in) (void)queue_push(u32_handle(w), WM_SYSCOMMAND_, g_caption_button == 0 ? SC_CLOSE_ : w->maximized ? SC_RESTORE_ : SC_MAXIMIZE_, 0);
            caption_repaint(slot);
        } else if (in != g_caption_inside) {
            g_caption_inside = in;
            caption_repaint(slot);
        }
        return 1;
    }
    u32_window_t *w = u32_window(g_capture);
    if (w == NULL) {
        g_capture = 0ULL;
        w = top_window_at(x, y);
        if (w == NULL || !w->enabled) return 1;               /* the desktop, or behind a modal window */
        const win32_hwnd_t top = u32_handle(w);
        const u32_box_t client = u32_client_box(w);
        const int press = msg == WIN32_WM_LBUTTONDOWN || msg == WIN32_WM_RBUTTONDOWN;
        if (press) activate(top, 1);
        w = u32_window(top);
        if (w == NULL) return 1;
        if (!box_has(&client, x, y)) {
            route_frame(w, msg, x, y);
            return 1;
        }
        w = deepest_at(w, x, y);
        if (press) {
            g_capture = u32_handle(w);
            g_capture_auto = 1;
        }
    }
    const win32_hwnd_t hwnd = u32_handle(w);
    if ((msg == WIN32_WM_LBUTTONUP || msg == WIN32_WM_RBUTTONUP) && g_capture == hwnd && g_capture_auto) g_capture = 0ULL;
    if (msg == WIN32_WM_LBUTTONDOWN || msg == WIN32_WM_RBUTTONDOWN) {
        const uint64_t now = now_ms();
        const int near = x - g_click_x < 5 && g_click_x - x < 5 && y - g_click_y < 5 && g_click_y - y < 5;
        const int again = g_click_msg == msg && g_click_window == hwnd && near && now - g_click_time <= DOUBLE_CLICK_MS;
        g_click_msg = again ? 0U : msg;
        g_click_window = hwnd;
        g_click_time = now;
        g_click_x = x;
        g_click_y = y;
        if (again && (w->class_style & CS_DBLCLKS_) != 0U) msg = msg == WIN32_WM_LBUTTONDOWN ? WM_LBUTTONDBLCLK_ : WM_RBUTTONDBLCLK_;
    }
    const u32_box_t c = u32_client_box(w);
    return queue_push(hwnd, msg, wp, (int64_t)pack_point(x - c.x0, y - c.y0));
}

static int route_key(uint32_t msg, uint64_t vk, int64_t lp)
{
    const int down = msg == WIN32_WM_KEYDOWN || msg == WIN32_WM_SYSKEYDOWN;
    static const struct { uint8_t vk; uint32_t bit; } mods[] = { { 0x10U, U32_KS_SHIFT }, { 0x11U, U32_KS_CTRL }, { 0x12U, U32_KS_ALT } };
    if (vk < 256ULL) {
        if (down && !g_key_down[vk]) g_key_toggle[vk] ^= 1U;
        if (down) g_key_hit[vk] = 1U;
        for (unsigned i = 0U; i < 3U; ++i)
            if (vk == mods[i].vk) g_key_state = down ? g_key_state | mods[i].bit : g_key_state & ~mods[i].bit;
        if (vk == 0x14ULL && down && !g_key_down[vk]) g_key_state ^= U32_KS_CAPS;
        g_key_down[vk] = (uint8_t)down;
    }
    const win32_hwnd_t to = u32_window(g_focus) != NULL ? g_focus : u32_window(g_active) != NULL ? g_active : 0ULL;
    const u32_window_t *w = u32_window(to);
    if (w == NULL || !w->enabled) return 1;
    return queue_push(to, msg, vk, lp);
}

static void drain_input(void)
{
    const win32_platform_hooks_t *h = hooks_now();
    uint32_t msg = 0U;
    uint64_t wp = 0ULL;
    int64_t lp = 0LL;
    if (h == NULL || h->poll_input == NULL) return;
    const uint32_t dragged = g_drag;
    /* Stop while the queue may not take the next event, so none is dropped:
     * the platform keeps it until the guest has drained the queue. */
    while (((g_msg_tail + 2U) % U32_MAX_MSGS) != g_msg_head && ((g_msg_tail + 1U) % U32_MAX_MSGS) != g_msg_head &&
           h->poll_input(h->ctx, &msg, &wp, &lp)) {
        if (msg >= WIN32_WM_MOUSEFIRST && msg <= WIN32_WM_MOUSELAST)
            (void)route_mouse(msg, wp, (int)(int16_t)(uint16_t)((uint64_t)lp & 0xFFFFU), (int)(int16_t)(uint16_t)(((uint64_t)lp >> 16) & 0xFFFFU));
        else if (msg >= WIN32_WM_KEYFIRST && msg <= WIN32_WM_KEYLAST) (void)route_key(msg, wp, lp);
        else (void)queue_push(u32_window(g_active) != NULL ? g_active : 0ULL, msg, wp, lp);
        if (dragged != 0U && g_drag == 0U) break;            /* the drop: move before what follows it */
    }
    if (dragged != 0U && g_windows[dragged - 1U].used) {
        const u32_window_t *w = &g_windows[dragged - 1U];
        const u32_box_t s = screen_box();
        int y = g_mouse_y - g_drag_dy;
        if (y < 0) y = 0;                                    /* the title bar stays in reach */
        if (y > s.y1 - U32_CAPTION_H) y = s.y1 - U32_CAPTION_H;
        place(u32_handle(w), g_mouse_x - g_drag_dx, y, w->w, w->h);
    }
}

static int matches(const WIN32_MSG *m, win32_hwnd_t hwnd, uint32_t min_msg, uint32_t max_msg)
{
    if (hwnd != 0ULL && m->hwnd != hwnd && !inside(m->hwnd, hwnd)) return 0;
    return (min_msg == 0U && max_msg == 0U) || (m->message >= min_msg && m->message <= max_msg);
}

static void stamp(WIN32_MSG *m)
{
    m->time = (uint32_t)now_ms();
}

/* Never blocks. Posted and input messages come first, oldest first, skipping
 * those the filter rejects; then WM_PAINT, WM_QUIT and WM_TIMER. */
static int peek(WIN32_MSG *out, win32_hwnd_t hwnd, uint32_t min_msg, uint32_t max_msg, int take)
{
    drain_input();
    for (uint32_t pos = g_msg_head; pos != g_msg_tail; pos = (pos + 1U) % U32_MAX_MSGS) {
        if (!matches(&g_msg_q[pos], hwnd, min_msg, max_msg)) continue;
        *out = g_msg_q[pos];
        stamp(out);
        if (take) {
            for (uint32_t next = (pos + 1U) % U32_MAX_MSGS; next != g_msg_tail; pos = next, next = (next + 1U) % U32_MAX_MSGS) g_msg_q[pos] = g_msg_q[next];
            g_msg_tail = pos;
        }
        return 1;
    }
    WIN32_MSG m;
    memset(&m, 0, sizeof m);
    m.pt.x = g_mouse_x;
    m.pt.y = g_mouse_y;
    /* Parents before children, group boxes before what stands on them. */
    u32_window_t *paint = NULL;
    int paint_rank = 0;
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        u32_window_t *w = &g_windows[i];
        if (!w->used || !w->paint_pending || !u32_shown(w)) continue;
        m.hwnd = u32_handle(w);
        m.message = WIN32_WM_PAINT;
        if (!matches(&m, hwnd, min_msg, max_msg)) continue;
        int rank = u32_is_group_box(w) ? 0 : 1;
        for (const u32_window_t *c = w; c != NULL && is_child(c); c = u32_window(c->parent)) rank += 2;
        if (paint == NULL || rank < paint_rank) { paint = w; paint_rank = rank; }
    }
    if (paint != NULL) {
        m.hwnd = u32_handle(paint);
        m.message = WIN32_WM_PAINT;
        stamp(&m);
        *out = m;
        if (take) paint->paint_pending = 0U;
        return 1;
    }
    m.hwnd = 0ULL;
    if (g_quit_posted) {
        m.message = WIN32_WM_QUIT;
        m.wParam = g_quit_code;
        if ((min_msg == 0U && max_msg == 0U) || (m.message >= min_msg && m.message <= max_msg)) {
            *out = m;
            if (take) g_quit_posted = 0;
            return 1;
        }
    }
    uint64_t now = 0ULL;
    for (uint32_t i = 0U; i < U32_MAX_TIMERS; ++i) {
        u32_timer_t *t = &g_timers[i];
        if (!t->used) continue;
        if (now == 0ULL) now = now_ms();
        if (now < t->next) continue;
        m.hwnd = t->hwnd;
        m.message = WM_TIMER_;
        m.wParam = t->id;
        m.lParam = (int64_t)t->proc;
        if (!matches(&m, hwnd, min_msg, max_msg)) continue;
        stamp(&m);
        *out = m;
        if (take) t->next = now + t->period;                  /* missed ticks are not made up for */
        return 1;
    }
    return 0;
}

static uint64_t peek_guest(const uint64_t *a)
{
    WIN32_MSG *out = (WIN32_MSG *)(uintptr_t)a[0];
    if (out == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    return peek(out, a[1], (uint32_t)a[2], (uint32_t)a[3], (a[4] & 1ULL) != 0ULL) ? WIN32_TRUE : WIN32_FALSE;
}

/* Waits for input or the next timer. 0: nothing can ever come. */
static int wait_message(void)
{
    const win32_platform_hooks_t *h = hooks_now();
    uint64_t next = 0ULL;
    int timers = 0;
    for (uint32_t i = 0U; i < U32_MAX_TIMERS; ++i)
        if (g_timers[i].used && (!timers || g_timers[i].next < next)) { next = g_timers[i].next; timers = 1; }
    if (!timers) return h != NULL && h->wait_input != NULL && h->wait_input(h->ctx) != 0;
    const uint64_t now = now_ms();
    if (now >= next) return 1;
    const uint32_t ms = next - now > 60000ULL ? 60000U : (uint32_t)(next - now);
    if (h != NULL && h->wait_input_for != NULL) return h->wait_input_for(h->ctx, ms) != 0;
    win32_guest_sleep_ms(ms);
    return 1;
}

/* A platform with nothing to wait on ends the loop with WM_QUIT (exit code
 * 0) instead of spinning forever. */
int u32_get_message(WIN32_MSG *m, win32_hwnd_t hwnd, uint32_t min_msg, uint32_t max_msg)
{
    while (!peek(m, hwnd, min_msg, max_msg, 1)) {
        if (!wait_message()) {
            memset(m, 0, sizeof *m);
            m->message = WIN32_WM_QUIT;
            return 0;
        }
    }
    return m->message != WIN32_WM_QUIT;
}

static uint64_t get_message_guest(const uint64_t *a)
{
    WIN32_MSG *out = (WIN32_MSG *)(uintptr_t)a[0];
    if (out == NULL) { (void)fail(WIN32_ERROR_INVALID_PARAMETER); return (uint64_t)(int64_t)-1; }
    return u32_get_message(out, a[1], (uint32_t)a[2], (uint32_t)a[3]) ? 1ULL : 0ULL;
}

static uint64_t u_WaitMessage(const uint64_t *a)
{
    WIN32_MSG m;
    (void)a;
    while (!peek(&m, 0ULL, 0U, 0U, 0))
        if (!wait_message()) return fail(WIN32_ERROR_NOT_SUPPORTED);
    return WIN32_TRUE;
}

uint64_t u32_dispatch(const WIN32_MSG *m, int wide)
{
    if (m->message == WM_TIMER_ && m->lParam != 0)
        return win32_call_guest((const void *)(uintptr_t)(uint64_t)m->lParam, m->hwnd, WM_TIMER_, m->wParam, m->time);
    return u32_send(m->hwnd, m->message, m->wParam, (uint64_t)m->lParam, wide);
}

static uint64_t dispatch_guest(const uint64_t *a, int wide)
{
    const WIN32_MSG *m = (const WIN32_MSG *)(uintptr_t)a[0];
    return m != NULL ? u32_dispatch(m, wide) : 0ULL;
}
static uint64_t u_DispatchMessageA(const uint64_t *a) { return dispatch_guest(a, 0); }
static uint64_t u_DispatchMessageW(const uint64_t *a) { return dispatch_guest(a, 1); }

void u32_repost_quit(uint64_t code) { g_quit_posted = 1; g_quit_code = code; }
static uint64_t u_PostQuitMessage(const uint64_t *a) { u32_repost_quit((uint32_t)a[0]); return 0ULL; }

/* The character a virtual key types on a US layout, or 0 for none. */
static uint32_t vk_to_char(uint64_t vk, uint32_t ks)
{
    static const char shifted_digits[] = ")!@#$%^&*(";
    const int shift = (ks & U32_KS_SHIFT) != 0U;
    if (vk >= 0x41ULL && vk <= 0x5AULL) {
        if ((ks & U32_KS_CTRL) != 0U) return (uint32_t)(vk - 0x40ULL);      /* control characters */
        const int upper = shift ^ ((ks & U32_KS_CAPS) != 0U);
        return (uint32_t)(upper ? vk : vk + 0x20ULL);
    }
    if (vk >= 0x30ULL && vk <= 0x39ULL) return shift ? (uint32_t)(uint8_t)shifted_digits[vk - 0x30ULL] : (uint32_t)vk;
    if (vk >= 0x60ULL && vk <= 0x69ULL) return (uint32_t)(vk - 0x60ULL + '0');
    switch (vk) {
        case 0x08: case 0x09: case 0x0D: case 0x1B: case 0x20: return (uint32_t)vk;
        case 0x6A: return '*';
        case 0x6B: return '+';
        case 0x6D: return '-';
        case 0x6E: return '.';
        case 0x6F: return '/';
        case 0xBA: return shift ? ':' : ';';
        case 0xBB: return shift ? '+' : '=';
        case 0xBC: return shift ? '<' : ',';
        case 0xBD: return shift ? '_' : '-';
        case 0xBE: return shift ? '>' : '.';
        case 0xBF: return shift ? '?' : '/';
        case 0xC0: return shift ? '~' : '`';
        case 0xDB: return shift ? '{' : '[';
        case 0xDC: return shift ? '|' : '\\';
        case 0xDD: return shift ? '}' : ']';
        case 0xDE: return shift ? '"' : '\'';
        default:   return 0U;
    }
}

int u32_translate(const WIN32_MSG *m)
{
    if (m->message != WIN32_WM_KEYDOWN) return 0;
    const uint32_t ch = vk_to_char(m->wParam, g_key_state);
    if (ch == 0U) return 0;
    /* Next in line, before keys pressed after this one. */
    const uint32_t before = (g_msg_head + U32_MAX_MSGS - 1U) % U32_MAX_MSGS;
    if (before == g_msg_tail) return 0;
    WIN32_MSG c = *m;
    c.message = WIN32_WM_CHAR;
    c.wParam = ch;
    g_msg_head = before;
    g_msg_q[before] = c;
    return 1;
}

static uint64_t u_TranslateMessage(const uint64_t *a)
{
    const WIN32_MSG *m = (const WIN32_MSG *)(uintptr_t)a[0];
    return m != NULL && u32_translate(m) ? WIN32_TRUE : WIN32_FALSE;
}

/* Tab, Enter and Escape in a window with controls. */
int u32_dialog_message(win32_hwnd_t dialog, const WIN32_MSG *m, int wide)
{
    if (u32_window(dialog) == NULL || !inside(m->hwnd, dialog)) return 0;
    if (m->message == WIN32_WM_KEYDOWN && m->wParam == VK_TAB_) {
        const int back = (g_key_state & U32_KS_SHIFT) != 0U;
        const u32_window_t *cur = u32_window(g_focus);
        const uint32_t at = cur != NULL && cur->parent == dialog ? cur->z : back ? 0xFFFFFFFFU : 0U;
        u32_window_t *near = NULL, *far = NULL;             /* next in order, and the wrap-around */
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            u32_window_t *c = &g_windows[i];
            if (!c->used || !is_child(c) || c->parent != dialog || !c->visible || !c->enabled || (c->style & WS_TABSTOP_) == 0U) continue;
            if ((back ? c->z < at : c->z > at) && (near == NULL || (back ? c->z > near->z : c->z < near->z))) near = c;
            if (far == NULL || (back ? c->z > far->z : c->z < far->z)) far = c;
        }
        if (near == NULL) near = far;
        if (near != NULL) u32_set_focus(u32_handle(near));
        return 1;
    }
    if (m->message == WIN32_WM_KEYDOWN && (m->wParam == VK_RETURN_ || m->wParam == VK_ESCAPE_)) {
        const u32_window_t *focus = u32_window(g_focus);
        if (m->wParam == VK_RETURN_ && focus != NULL && focus->builtin == U32_EDIT && (focus->style & 0x1000U) != 0U) {
            (void)u32_translate(m);                          /* ES_WANTRETURN */
            (void)u32_dispatch(m, wide);
            return 1;
        }
        u32_window_t *hit = NULL;
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            u32_window_t *c = &g_windows[i];
            if (!c->used || !is_child(c) || c->parent != dialog || c->builtin != U32_BUTTON || !c->visible || !c->enabled) continue;
            if (m->wParam == VK_ESCAPE_ ? (c->id & 0xFFFFU) == 2U : u32_handle(c) == g_focus || (hit == NULL && (c->style & 0xFU) == 1U)) hit = c;
        }
        if (hit != NULL) u32_button_click(hit);
        else (void)u32_send(dialog, WM_COMMAND_, m->wParam == VK_ESCAPE_ ? 2ULL : 1ULL, 0ULL, wide);
        return 1;
    }
    (void)u32_translate(m);
    (void)u32_dispatch(m, wide);
    return 1;
}

static uint64_t is_dialog(const uint64_t *a, int wide)
{
    const WIN32_MSG *m = (const WIN32_MSG *)(uintptr_t)a[1];
    return m != NULL && u32_dialog_message(a[0], m, wide) ? WIN32_TRUE : WIN32_FALSE;
}
static uint64_t u_IsDialogMessageA(const uint64_t *a) { return is_dialog(a, 0); }
static uint64_t u_IsDialogMessageW(const uint64_t *a) { return is_dialog(a, 1); }

/* --- Timers --- */

static uint64_t u_SetTimer(const uint64_t *a)
{
    u32_timer_t *t = NULL;
    if (a[0] != 0ULL && u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    for (uint32_t i = 0U; i < U32_MAX_TIMERS; ++i)
        if (g_timers[i].used && g_timers[i].hwnd == a[0] && g_timers[i].id == a[1] && a[1] != 0ULL) t = &g_timers[i];
    const int reused = t != NULL;
    for (uint32_t i = 0U; i < U32_MAX_TIMERS && t == NULL; ++i)
        if (!g_timers[i].used) t = &g_timers[i];
    if (t == NULL) return fail(WIN32_ERROR_NOT_ENOUGH_MEMORY);
    const uint32_t ms = (uint32_t)a[2];
    if (!reused) t->id = a[0] == 0ULL ? 0x7F00ULL + ++g_timer_ids : a[1];   /* a window's timer keeps the caller's id */
    t->used = 1U;
    t->hwnd = a[0];
    t->proc = a[3];
    t->period = ms < 10U ? 10U : ms > 0x7FFFFFFFU ? 0x7FFFFFFFU : ms;
    t->next = now_ms() + t->period;
    return a[0] == 0ULL ? t->id : t->id != 0ULL ? t->id : 1ULL;
}

static uint64_t u_KillTimer(const uint64_t *a)
{
    for (uint32_t i = 0U; i < U32_MAX_TIMERS; ++i) {
        if (!g_timers[i].used || g_timers[i].hwnd != a[0] || g_timers[i].id != a[1]) continue;
        g_timers[i].used = 0U;
        for (uint32_t pos = g_msg_head; pos != g_msg_tail; pos = (pos + 1U) % U32_MAX_MSGS)
            if (g_msg_q[pos].message == WM_TIMER_ && g_msg_q[pos].hwnd == a[0] && g_msg_q[pos].wParam == a[1]) g_msg_q[pos].message = 0U;
        return WIN32_TRUE;
    }
    return fail(WIN32_ERROR_INVALID_PARAMETER);
}

/* --- Painting calls --- */

uint64_t u32_begin_paint(const uint64_t *a)
{
    WIN32_PAINTSTRUCT *ps = (WIN32_PAINTSTRUCT *)(uintptr_t)a[1];
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL || ps == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    memset(ps, 0, sizeof *ps);
    const u32_box_t part = w->update;
    const int erase = w->erase && part.x0 < part.x1;
    const win32_hdc_t hdc = gdi_window_dc(a[0], &part);
    if (hdc == 0ULL) return 0ULL;
    w->update = (u32_box_t){ 0, 0, 0, 0 };
    w->paint_pending = 0U;
    w->erase = 0U;
    ps->hdc = hdc;
    ps->rcPaint.left = part.x0;
    ps->rcPaint.top = part.y0;
    ps->rcPaint.right = part.x1;
    ps->rcPaint.bottom = part.y1;
    if (erase) ps->fErase = u32_send(a[0], WM_ERASEBKGND_, hdc, 0ULL, w->wide) == 0ULL ? WIN32_TRUE : WIN32_FALSE;
    return hdc;
}

uint64_t u32_end_paint(const uint64_t *a)
{
    const WIN32_PAINTSTRUCT *ps = (const WIN32_PAINTSTRUCT *)(uintptr_t)a[1];
    if (ps == NULL) return WIN32_FALSE;
    gdi_free_dc(ps->hdc);
    return WIN32_TRUE;
}

static uint64_t u_UpdateWindow(const uint64_t *a)
{
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (w->paint_pending && u32_shown(w)) {
        w->paint_pending = 0U;
        (void)u32_send(a[0], WIN32_WM_PAINT, 0ULL, 0ULL, w->wide);
    }
    return WIN32_TRUE;
}

static uint64_t u_InvalidateRect(const uint64_t *a)
{
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[1];
    if (a[0] == 0ULL) {
        const u32_box_t all = screen_box();
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
            if (g_windows[i].used && !is_child(&g_windows[i])) refresh(&g_windows[i], &all);
        return WIN32_TRUE;
    }
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (rc != NULL) {
        const u32_box_t b = { rc->left, rc->top, rc->right, rc->bottom };
        const u32_box_t c = u32_client_box(w);
        u32_box_t in = { 0, 0, c.x1 - c.x0, c.y1 - c.y0 };
        if (box_and(&in, &b)) u32_invalidate(w, &b, (int32_t)a[2] != 0);
    } else {
        u32_invalidate(w, NULL, (int32_t)a[2] != 0);
    }
    return WIN32_TRUE;
}

/* A part of the client area is dropped from the update only when it covers
 * all of it: the update area is one rectangle. */
static uint64_t u_ValidateRect(const uint64_t *a)
{
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[1];
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (rc == NULL || (rc->left <= w->update.x0 && rc->top <= w->update.y0 && rc->right >= w->update.x1 && rc->bottom >= w->update.y1)) {
        w->update = (u32_box_t){ 0, 0, 0, 0 };
        w->paint_pending = 0U;
        w->erase = 0U;
    }
    return WIN32_TRUE;
}

static uint64_t u_GetDC(const uint64_t *a)
{
    if (a[0] != 0ULL && u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    return gdi_window_dc(a[0], NULL);
}

static uint64_t u_ReleaseDC(const uint64_t *a)
{
    gfx_t g;
    if (!gdi_open(a[1], &g) || !g.screen) return 0ULL;
    gdi_free_dc(a[1]);
    return 1ULL;
}

/* --- Geometry --- */

static uint64_t rect_out(uint64_t to, const u32_box_t *b)
{
    WIN32_RECT *rc = (WIN32_RECT *)(uintptr_t)to;
    if (rc == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    rc->left = b->x0;
    rc->top = b->y0;
    rc->right = b->x1;
    rc->bottom = b->y1;
    return WIN32_TRUE;
}

static uint64_t u_GetClientRect(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const u32_box_t c = u32_client_box(w);
    const u32_box_t b = { 0, 0, c.x1 - c.x0, c.y1 - c.y0 };
    return rect_out(a[1], &b);
}

static uint64_t u_GetWindowRect(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    const u32_box_t b = u32_outer_box(w);
    return rect_out(a[1], &b);
}

static uint64_t adjust(uint64_t rect, uint32_t style, uint32_t exstyle)
{
    WIN32_RECT *rc = (WIN32_RECT *)(uintptr_t)rect;
    int border = 0, top = 0;
    if (rc == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    frame_size(style, exstyle, &border, &top);
    rc->left -= border;
    rc->top -= top;
    rc->right += border;
    rc->bottom += border;
    return WIN32_TRUE;
}
static uint64_t u_AdjustWindowRect(const uint64_t *a) { return adjust(a[0], (uint32_t)a[1], 0U); }
static uint64_t u_AdjustWindowRectEx(const uint64_t *a) { return adjust(a[0], (uint32_t)a[1], (uint32_t)a[3]); }

static uint64_t map_point(const uint64_t *a, int sign)
{
    const u32_window_t *w = u32_window(a[0]);
    WIN32_POINT *p = (WIN32_POINT *)(uintptr_t)a[1];
    if (w == NULL || p == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const u32_box_t c = u32_client_box(w);
    p->x += sign * c.x0;
    p->y += sign * c.y0;
    return WIN32_TRUE;
}
static uint64_t u_ClientToScreen(const uint64_t *a) { return map_point(a, 1); }
static uint64_t u_ScreenToClient(const uint64_t *a) { return map_point(a, -1); }

static uint64_t u_MoveWindow(const uint64_t *a)
{
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    place(a[0], (int32_t)a[1], (int32_t)a[2], (int32_t)a[3], (int32_t)a[4]);
    return WIN32_TRUE;
}

static uint64_t u_SetWindowPos(const uint64_t *a)
{
    const uint32_t flags = (uint32_t)a[6];
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if ((flags & 4U) == 0U) {                                /* not SWP_NOZORDER */
        if (a[1] == 1ULL) {                                  /* HWND_BOTTOM */
            for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) ++g_windows[i].z;
            ++g_z_next;
            w->z = 0U;
        } else {
            w->z = ++g_z_next;
        }
        ++g_stamp;
        const u32_box_t b = u32_outer_box(w);
        if (u32_shown(w)) expose(w, &b);
    }
    place(a[0], (flags & 2U) != 0U ? w->x : (int32_t)a[2], (flags & 2U) != 0U ? w->y : (int32_t)a[3],
          (flags & 1U) != 0U ? w->w : (int32_t)a[4], (flags & 1U) != 0U ? w->h : (int32_t)a[5]);
    w = u32_window(a[0]);
    if (w != NULL && (flags & 0x20U) != 0U && u32_shown(w)) { /* SWP_FRAMECHANGED */
        const u32_box_t b = u32_outer_box(w);
        ++g_stamp;
        refresh(w, &b);
    }
    if ((flags & 0x40U) != 0U) (void)u32_show(a[0], (flags & 0x10U) != 0U ? 8 : WIN32_SW_SHOW);
    if ((flags & 0x80U) != 0U) (void)u32_show(a[0], WIN32_SW_HIDE);
    return WIN32_TRUE;
}

static uint64_t u_SetRect(const uint64_t *a)
{
    const u32_box_t b = { (int32_t)a[1], (int32_t)a[2], (int32_t)a[3], (int32_t)a[4] };
    return rect_out(a[0], &b);
}

static uint64_t change_rect(const uint64_t *a, int inflate)
{
    WIN32_RECT *rc = (WIN32_RECT *)(uintptr_t)a[0];
    if (rc == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const int dx = (int32_t)a[1], dy = (int32_t)a[2];
    rc->left += inflate ? -dx : dx;
    rc->top += inflate ? -dy : dy;
    rc->right += dx;
    rc->bottom += dy;
    return WIN32_TRUE;
}
static uint64_t u_InflateRect(const uint64_t *a) { return change_rect(a, 1); }
static uint64_t u_OffsetRect(const uint64_t *a) { return change_rect(a, 0); }

static uint64_t u_CopyRect(const uint64_t *a)
{
    const WIN32_RECT *from = (const WIN32_RECT *)(uintptr_t)a[1];
    if (from == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    const u32_box_t b = { from->left, from->top, from->right, from->bottom };
    return rect_out(a[0], &b);
}

static uint64_t u_PtInRect(const uint64_t *a)
{
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[0];
    const int x = (int32_t)(uint32_t)a[1], y = (int32_t)(uint32_t)(a[1] >> 32);     /* POINT by value */
    return rc != NULL && x >= rc->left && x < rc->right && y >= rc->top && y < rc->bottom ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t u_IsRectEmpty(const uint64_t *a)
{
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)a[0];
    return rc == NULL || rc->left >= rc->right || rc->top >= rc->bottom ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t u_IntersectRect(const uint64_t *a)
{
    const WIN32_RECT *p = (const WIN32_RECT *)(uintptr_t)a[1], *q = (const WIN32_RECT *)(uintptr_t)a[2];
    if (p == NULL || q == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    u32_box_t x = { p->left, p->top, p->right, p->bottom };
    const u32_box_t y = { q->left, q->top, q->right, q->bottom };
    const int hit = box_and(&x, &y);
    if (!hit) x = (u32_box_t){ 0, 0, 0, 0 };
    return rect_out(a[0], &x) && hit ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t u_GetSystemMetrics(const uint64_t *a)
{
    const u32_box_t s = screen_box();
    switch ((int32_t)a[0]) {
    case 0: case 16: case 61: case 78: return (uint64_t)s.x1;                /* screen, full screen, maximized, virtual */
    case 1: case 17: case 62: case 79: return (uint64_t)s.y1;
    case 4:  return U32_CAPTION_H;
    case 5: case 6: case 7: case 8: case 32: case 33: return U32_BORDER_W;   /* borders and frames */
    case 2: case 3: return 16ULL;                                            /* scroll bar sizes programs lay out by */
    case 11: case 12: case 13: case 14: return 32ULL;                        /* icon, cursor */
    case 49: case 50: return 16ULL;                                          /* small icon */
    case 19: case 80: return 1ULL;                                           /* a mouse; one monitor */
    case 43: return 2ULL;                                                    /* buttons */
    default: return 0ULL;
    }
}

/* --- Window attributes --- */

static uint64_t u_ShowWindow(const uint64_t *a) { return u32_show(a[0], (int32_t)a[1]); }
static uint64_t u_IsWindow(const uint64_t *a) { return u32_window(a[0]) != NULL ? WIN32_TRUE : WIN32_FALSE; }
static uint64_t u_IsWindowVisible(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    return w != NULL && u32_shown(w) ? WIN32_TRUE : WIN32_FALSE;
}
static uint64_t u_IsWindowEnabled(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    return w != NULL && w->enabled ? WIN32_TRUE : WIN32_FALSE;
}
static uint64_t u_IsZoomed(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    return w != NULL && w->maximized ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t u_EnableWindow(const uint64_t *a)
{
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    const uint64_t was_disabled = w->enabled ? WIN32_FALSE : WIN32_TRUE;
    const uint8_t on = (int32_t)a[1] != 0;
    if (w->enabled != on) {
        w->enabled = on;
        w->style = on ? w->style & ~WS_DISABLED_ : w->style | WS_DISABLED_;
        if (!on && inside(g_focus, a[0])) u32_set_focus(0ULL);
        if (w->builtin != U32_GUEST) u32_invalidate(w, NULL, 1);
        (void)u32_send(a[0], WM_ENABLE_, on, 0ULL, w->wide);
    }
    return was_disabled;
}

static uint64_t u_SetWindowTextA(const uint64_t *a) { return send_text(a[0], a[1], 0) ? WIN32_TRUE : WIN32_FALSE; }
static uint64_t u_SetWindowTextW(const uint64_t *a) { return send_text(a[0], a[1], 1) ? WIN32_TRUE : WIN32_FALSE; }

static uint64_t get_text(win32_hwnd_t hwnd, uint64_t to, int32_t cap, int wide)
{
    static uint16_t raw[2048];
    static char utf8[8192];
    const u32_window_t *w = u32_window(hwnd);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (to == 0ULL || cap <= 0) return 0ULL;
    if (w->wndproc == 0ULL || w->wide == (uint8_t)wide) return u32_send(hwnd, WM_GETTEXT_, (uint64_t)cap, to, wide);
    raw[0] = 0U;
    (void)u32_send(hwnd, WM_GETTEXT_, sizeof raw / sizeof raw[0], (uint64_t)(uintptr_t)raw, w->wide);
    raw[sizeof raw / sizeof raw[0] - 1U] = 0U;
    (void)u32_text_in((uint64_t)(uintptr_t)raw, w->wide, -1, utf8, sizeof utf8);
    return u32_text_out(to, wide, (size_t)cap, utf8);
}
static uint64_t u_GetWindowTextA(const uint64_t *a) { return get_text(a[0], a[1], (int32_t)a[2], 0); }
static uint64_t u_GetWindowTextW(const uint64_t *a) { return get_text(a[0], a[1], (int32_t)a[2], 1); }
static uint64_t text_length(const uint64_t *a, int wide)
{
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    return u32_send(a[0], WM_GETTEXTLENGTH_, 0ULL, 0ULL, wide);
}
static uint64_t u_GetWindowTextLengthA(const uint64_t *a) { return text_length(a, 0); }
static uint64_t u_GetWindowTextLengthW(const uint64_t *a) { return text_length(a, 1); }

static uint64_t window_long(const uint64_t *a, int set, uint32_t bytes)
{
    u32_window_t *w = u32_window(a[0]);
    const int index = (int32_t)a[1];
    uint64_t old = 0ULL;
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    const uint64_t v = bytes == 4U ? (uint64_t)(int64_t)(int32_t)(uint32_t)a[2] : a[2];
    if (index >= 0) {
        if ((uint32_t)index + bytes > w->extra_bytes) return fail(1413U);   /* ERROR_INVALID_INDEX */
        memcpy(&old, w->extra + index, bytes);
        if (set) memcpy(w->extra + index, &v, bytes);
        return bytes == 4U ? (uint64_t)(int64_t)(int32_t)(uint32_t)old : old;
    }
    switch (index) {
    case -4:
        if (bytes == 4U) return fail(1413U);
        old = w->wndproc != 0ULL ? w->wndproc : PROC_TAG + w->builtin;
        if (set) w->wndproc = v > PROC_TAG && v <= PROC_TAG + U32_DIALOG ? 0ULL : v;
        return old;
    case -6:  old = w->hinstance; if (set) w->hinstance = v; return old;
    case -8:  old = w->parent; if (set && !is_child(w)) w->parent = v; return old;
    case -12: old = w->id; if (set) w->id = v; return old;
    case -16:
        old = (uint64_t)(int64_t)(int32_t)(w->style | (w->visible ? WIN32_WS_VISIBLE : 0U));
        if (set) { w->style = ((uint32_t)v & ~(WS_CHILD_ | WIN32_WS_VISIBLE)) | (w->style & (WS_CHILD_ | WIN32_WS_VISIBLE)); ++g_stamp; }
        return old;
    case -20: old = (uint64_t)(int64_t)(int32_t)w->exstyle; if (set) { w->exstyle = (uint32_t)v; ++g_stamp; } return old;
    case -21: old = w->userdata; if (set) w->userdata = v; return old;
    default: return fail(1413U);
    }
}
static uint64_t u_GetWindowLong(const uint64_t *a) { return window_long(a, 0, 4U); }
static uint64_t u_SetWindowLong(const uint64_t *a) { return window_long(a, 1, 4U); }
static uint64_t u_GetWindowLongPtr(const uint64_t *a) { return window_long(a, 0, 8U); }
static uint64_t u_SetWindowLongPtr(const uint64_t *a) { return window_long(a, 1, 8U); }

static uint64_t u_GetParent(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    return u32_window(w->parent) != NULL ? w->parent : 0ULL;
}

static uint64_t u_IsChild(const uint64_t *a) { return a[0] != a[1] && inside(a[1], a[0]) ? WIN32_TRUE : WIN32_FALSE; }

static win32_hwnd_t dialog_item(win32_hwnd_t dialog, uint64_t id)
{
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i)
        if (g_windows[i].used && is_child(&g_windows[i]) && g_windows[i].parent == dialog && (uint32_t)g_windows[i].id == (uint32_t)id)
            return u32_handle(&g_windows[i]);
    return fail(1421U);                                      /* ERROR_CONTROL_ID_NOT_FOUND */
}
static uint64_t u_GetDlgItem(const uint64_t *a) { return dialog_item(a[0], a[1]); }
static uint64_t u_GetDlgCtrlID(const uint64_t *a)
{
    const u32_window_t *w = u32_window(a[0]);
    return w != NULL ? (uint32_t)w->id : fail(ERROR_INVALID_WINDOW_HANDLE_);
}
static uint64_t u_SetDlgItemTextA(const uint64_t *a) { return send_text(dialog_item(a[0], a[1]), a[2], 0) ? WIN32_TRUE : WIN32_FALSE; }
static uint64_t u_SetDlgItemTextW(const uint64_t *a) { return send_text(dialog_item(a[0], a[1]), a[2], 1) ? WIN32_TRUE : WIN32_FALSE; }
static uint64_t u_GetDlgItemTextA(const uint64_t *a) { return get_text(dialog_item(a[0], a[1]), a[2], (int32_t)a[3], 0); }
static uint64_t u_GetDlgItemTextW(const uint64_t *a) { return get_text(dialog_item(a[0], a[1]), a[2], (int32_t)a[3], 1); }

static uint64_t u_SetDlgItemInt(const uint64_t *a)
{
    char text[24];
    size_t n = 0U;
    uint64_t v = (uint32_t)a[2];
    if ((int32_t)a[3] != 0 && (int32_t)(uint32_t)a[2] < 0) { text[n++] = '-'; v = 0ULL - (uint64_t)(int64_t)(int32_t)(uint32_t)a[2]; }
    (void)w32_fmt_u64(text, n, sizeof text, v);
    return send_text(dialog_item(a[0], a[1]), (uint64_t)(uintptr_t)text, 0) ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t u_GetDlgItemInt(const uint64_t *a)
{
    char text[32];
    int32_t *ok = (int32_t *)(uintptr_t)a[2];
    if (ok != NULL) *ok = 0;
    if (get_text(dialog_item(a[0], a[1]), (uint64_t)(uintptr_t)text, (int32_t)sizeof text, 0) == 0ULL) return 0ULL;
    size_t i = 0U;
    int minus = 0, digits = 0;
    uint64_t v = 0ULL;
    while (text[i] == ' ') ++i;
    if ((int32_t)a[3] != 0 && text[i] == '-') { minus = 1; ++i; }
    for (; text[i] >= '0' && text[i] <= '9' && v <= 0xFFFFFFFFULL; ++i, ++digits) v = v * 10ULL + (uint64_t)(text[i] - '0');
    const uint64_t most = (int32_t)a[3] != 0 ? 0x7FFFFFFFULL + (uint64_t)minus : 0xFFFFFFFFULL;
    if (digits == 0 || text[i] != '\0' || v > most) return 0ULL;
    if (ok != NULL) *ok = 1;
    return (uint32_t)(minus ? 0ULL - v : v);
}

static uint64_t item_message(const uint64_t *a, int wide)
{
    const win32_hwnd_t item = dialog_item(a[0], a[1]);
    return item != 0ULL ? u32_send(item, (uint32_t)a[2], a[3], a[4], wide) : 0ULL;
}
static uint64_t u_SendDlgItemMessageA(const uint64_t *a) { return item_message(a, 0); }
static uint64_t u_SendDlgItemMessageW(const uint64_t *a) { return item_message(a, 1); }
static uint64_t u_CheckDlgButton(const uint64_t *a)
{
    const uint64_t m[5] = { a[0], a[1], 0xF1ULL, a[2], 0ULL };                /* BM_SETCHECK */
    (void)item_message(m, 0);
    return u32_window(dialog_item(a[0], a[1])) != NULL ? WIN32_TRUE : WIN32_FALSE;
}
static uint64_t u_IsDlgButtonChecked(const uint64_t *a)
{
    const uint64_t m[5] = { a[0], a[1], 0xF0ULL, 0ULL, 0ULL };                /* BM_GETCHECK */
    return item_message(m, 0);
}
static uint64_t u_CheckRadioButton(const uint64_t *a)
{
    for (uint32_t id = (uint32_t)a[1]; id <= (uint32_t)a[2] && id - (uint32_t)a[1] < U32_MAX_WINDOWS; ++id) {
        const uint64_t m[3] = { a[0], id, id == (uint32_t)a[3] };
        (void)u_CheckDlgButton(m);
    }
    return WIN32_TRUE;
}

/* --- Focus, mouse and keyboard state --- */

static uint64_t u_SetFocus(const uint64_t *a)
{
    const win32_hwnd_t old = g_focus;
    u32_window_t *w = u32_window(a[0]);
    if (a[0] != 0ULL && (w == NULL || !w->enabled)) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (w != NULL) {
        u32_window_t *root = root_of(w);
        if (root != NULL) {
            root->last_focus = a[0];
            activate(u32_handle(root), 0);
        }
    }
    u32_set_focus(a[0]);
    return old;
}
static uint64_t u_GetFocus(const uint64_t *a) { (void)a; return g_focus; }
static uint64_t u_GetActiveWindow(const uint64_t *a) { (void)a; return g_active; }
static uint64_t u_SetForegroundWindow(const uint64_t *a)
{
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    activate(a[0], 0);
    return g_active == a[0] ? WIN32_TRUE : WIN32_FALSE;
}
static uint64_t u_SetActiveWindow(const uint64_t *a)
{
    const win32_hwnd_t old = g_active;
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    activate(a[0], 0);
    return old;
}
static uint64_t u_BringWindowToTop(const uint64_t *a)
{
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    if (is_child(w)) { const uint64_t p[7] = { a[0], 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 3ULL }; return u_SetWindowPos(p); }
    activate(a[0], 0);
    return WIN32_TRUE;
}

static uint64_t u_SetCapture(const uint64_t *a)
{
    const win32_hwnd_t old = g_capture_auto ? 0ULL : g_capture;
    if (u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    g_capture = a[0];
    g_capture_auto = 0;
    return old;
}
static uint64_t u_ReleaseCapture(const uint64_t *a) { (void)a; g_capture = 0ULL; g_capture_auto = 0; return WIN32_TRUE; }
static uint64_t u_GetCapture(const uint64_t *a) { (void)a; return g_capture_auto ? 0ULL : g_capture; }

static uint64_t u_GetCursorPos(const uint64_t *a)
{
    WIN32_POINT *p = (WIN32_POINT *)(uintptr_t)a[0];
    if (p == NULL) return fail(WIN32_ERROR_INVALID_PARAMETER);
    drain_input();
    p->x = g_mouse_x;
    p->y = g_mouse_y;
    return WIN32_TRUE;
}

static uint64_t u_GetKeyState(const uint64_t *a)
{
    const uint32_t vk = (uint32_t)a[0] & 0xFFU;
    return (uint64_t)(int64_t)(int16_t)(uint16_t)((g_key_down[vk] ? 0x8000U : 0U) | g_key_toggle[vk]);
}

/* Reads the keyboard now: a game may never look at its queue for keys. */
static uint64_t u_GetAsyncKeyState(const uint64_t *a)
{
    const uint32_t vk = (uint32_t)a[0] & 0xFFU;
    drain_input();
    const uint32_t hit = g_key_hit[vk];
    g_key_hit[vk] = 0U;
    return (uint64_t)(int64_t)(int16_t)(uint16_t)((g_key_down[vk] ? 0x8000U : 0U) | hit);
}

/* Only the stock cursors and icons are known. A resource in a module, or a
 * name, fails instead of giving a handle that stands for nothing. The
 * pointer on the screen keeps Hadeed's shape whichever cursor is set. */
static uint64_t u_LoadCursor(const uint64_t *a)
{
    const uint64_t id = a[1];
    const int stock = (id >= 32512ULL && id <= 32516ULL) || (id >= 32640ULL && id <= 32651ULL && id != 32647ULL);
    if (a[0] != 0ULL || !stock) return fail(WIN32_ERROR_NOT_SUPPORTED);
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    return CURSOR_TAG + id;
}
static uint64_t u_LoadIcon(const uint64_t *a)
{
    if (a[0] != 0ULL || a[1] < 32512ULL || a[1] > 32518ULL) return fail(WIN32_ERROR_NOT_SUPPORTED);
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    return ICON_TAG + a[1];
}
static uint64_t u_SetCursor(const uint64_t *a) { const uint64_t old = g_cursor; g_cursor = a[0]; return old; }
static uint64_t u_ShowCursor(const uint64_t *a) { g_cursor_count += (int32_t)a[0] != 0 ? 1 : -1; return (uint64_t)(int64_t)g_cursor_count; }

static uint64_t message_box(const uint64_t *a, int wide)
{
    static char text[2048];
    char title[U32_TITLE_BYTES];
    (void)u32_text_in(a[1], wide, -1, text, sizeof text);
    if (a[2] != 0ULL) (void)u32_text_in(a[2], wide, -1, title, sizeof title);
    else (void)w32_strlcpy(title, "Error", sizeof title);
    if (a[0] != 0ULL && u32_window(a[0]) == NULL) return fail(ERROR_INVALID_WINDOW_HANDLE_);
    return u32_message_box(a[0], text, title, (uint32_t)a[3]);
}
static uint64_t u_MessageBoxA(const uint64_t *a) { return message_box(a, 0); }
static uint64_t u_MessageBoxW(const uint64_t *a) { return message_box(a, 1); }

void win32_user32_gdi_reset(win32_runtime_t *rt)
{
    (void)rt;
    memset(g_classes, 0, sizeof g_classes);
    memset(g_windows, 0, sizeof g_windows);
    memset(g_msg_q, 0, sizeof g_msg_q);
    memset(g_timers, 0, sizeof g_timers);
    memset(g_key_down, 0, sizeof g_key_down);
    memset(g_key_hit, 0, sizeof g_key_hit);
    memset(g_key_toggle, 0, sizeof g_key_toggle);
    g_msg_head = g_msg_tail = 0U;
    g_timer_ids = 0ULL;
    g_quit_posted = 0;
    g_quit_code = 0ULL;
    g_z_next = g_cascade = g_key_state = 0U;
    ++g_stamp;
    g_focus = g_active = g_capture = g_cursor = g_click_window = 0ULL;
    g_capture_auto = g_cursor_count = g_caption_button = g_caption_inside = 0;
    g_mouse_x = g_mouse_y = 0;
    g_caption_press = g_drag = g_click_msg = 0U;
    gdi_reset();
}

static const win32_export_entry_t g_exports[] = {
    { "user32.dll", "AdjustWindowRect",     0U,  3U, u_AdjustWindowRect },
    { "user32.dll", "AdjustWindowRectEx",   0U,  4U, u_AdjustWindowRectEx },
    { "user32.dll", "BeginPaint",           0U,  2U, u32_begin_paint },
    { "user32.dll", "BringWindowToTop",     0U,  1U, u_BringWindowToTop },
    { "user32.dll", "CallWindowProcA",      0U,  5U, u_CallWindowProcA },
    { "user32.dll", "CallWindowProcW",      0U,  5U, u_CallWindowProcW },
    { "user32.dll", "CheckDlgButton",       0U,  3U, u_CheckDlgButton },
    { "user32.dll", "CheckRadioButton",     0U,  4U, u_CheckRadioButton },
    { "user32.dll", "ClientToScreen",       0U,  2U, u_ClientToScreen },
    { "user32.dll", "CopyRect",             0U,  2U, u_CopyRect },
    { "user32.dll", "CreateWindowExA",      0U, 12U, u_CreateWindowExA },
    { "user32.dll", "CreateWindowExW",      0U, 12U, u_CreateWindowExW },
    { "user32.dll", "DefWindowProcA",       0U,  4U, u_DefWindowProcA },
    { "user32.dll", "DefWindowProcW",       0U,  4U, u_DefWindowProcW },
    { "user32.dll", "DestroyWindow",        0U,  1U, u_DestroyWindow },
    { "user32.dll", "DispatchMessageA",     0U,  1U, u_DispatchMessageA },
    { "user32.dll", "DispatchMessageW",     0U,  1U, u_DispatchMessageW },
    { "user32.dll", "EnableWindow",         0U,  2U, u_EnableWindow },
    { "user32.dll", "EndPaint",             0U,  2U, u32_end_paint },
    { "user32.dll", "GetActiveWindow",      0U,  0U, u_GetActiveWindow },
    { "user32.dll", "GetAsyncKeyState",     0U,  1U, u_GetAsyncKeyState },
    { "user32.dll", "GetCapture",           0U,  0U, u_GetCapture },
    { "user32.dll", "GetClientRect",        0U,  2U, u_GetClientRect },
    { "user32.dll", "GetCursorPos",         0U,  1U, u_GetCursorPos },
    { "user32.dll", "GetDC",                0U,  1U, u_GetDC },
    { "user32.dll", "GetDlgCtrlID",         0U,  1U, u_GetDlgCtrlID },
    { "user32.dll", "GetDlgItem",           0U,  2U, u_GetDlgItem },
    { "user32.dll", "GetDlgItemInt",        0U,  4U, u_GetDlgItemInt },
    { "user32.dll", "GetDlgItemTextA",      0U,  4U, u_GetDlgItemTextA },
    { "user32.dll", "GetDlgItemTextW",      0U,  4U, u_GetDlgItemTextW },
    { "user32.dll", "GetFocus",             0U,  0U, u_GetFocus },
    { "user32.dll", "GetForegroundWindow",  0U,  0U, u_GetActiveWindow },
    { "user32.dll", "GetKeyState",          0U,  1U, u_GetKeyState },
    { "user32.dll", "GetMessageA",          0U,  4U, get_message_guest },
    { "user32.dll", "GetMessageW",          0U,  4U, get_message_guest },
    { "user32.dll", "GetParent",            0U,  1U, u_GetParent },
    { "user32.dll", "GetSystemMetrics",     0U,  1U, u_GetSystemMetrics },
    { "user32.dll", "GetWindowLongA",       0U,  2U, u_GetWindowLong },
    { "user32.dll", "GetWindowLongPtrA",    0U,  2U, u_GetWindowLongPtr },
    { "user32.dll", "GetWindowLongPtrW",    0U,  2U, u_GetWindowLongPtr },
    { "user32.dll", "GetWindowLongW",       0U,  2U, u_GetWindowLong },
    { "user32.dll", "GetWindowRect",        0U,  2U, u_GetWindowRect },
    { "user32.dll", "GetWindowTextA",       0U,  3U, u_GetWindowTextA },
    { "user32.dll", "GetWindowTextLengthA", 0U,  1U, u_GetWindowTextLengthA },
    { "user32.dll", "GetWindowTextLengthW", 0U,  1U, u_GetWindowTextLengthW },
    { "user32.dll", "GetWindowTextW",       0U,  3U, u_GetWindowTextW },
    { "user32.dll", "InflateRect",          0U,  3U, u_InflateRect },
    { "user32.dll", "IntersectRect",        0U,  3U, u_IntersectRect },
    { "user32.dll", "InvalidateRect",       0U,  3U, u_InvalidateRect },
    { "user32.dll", "IsChild",              0U,  2U, u_IsChild },
    { "user32.dll", "IsDialogMessageA",     0U,  2U, u_IsDialogMessageA },
    { "user32.dll", "IsDialogMessageW",     0U,  2U, u_IsDialogMessageW },
    { "user32.dll", "IsDlgButtonChecked",   0U,  2U, u_IsDlgButtonChecked },
    { "user32.dll", "IsRectEmpty",          0U,  1U, u_IsRectEmpty },
    { "user32.dll", "IsWindow",             0U,  1U, u_IsWindow },
    { "user32.dll", "IsWindowEnabled",      0U,  1U, u_IsWindowEnabled },
    { "user32.dll", "IsWindowVisible",      0U,  1U, u_IsWindowVisible },
    { "user32.dll", "IsZoomed",             0U,  1U, u_IsZoomed },
    { "user32.dll", "KillTimer",            0U,  2U, u_KillTimer },
    { "user32.dll", "LoadCursorA",          0U,  2U, u_LoadCursor },
    { "user32.dll", "LoadCursorW",          0U,  2U, u_LoadCursor },
    { "user32.dll", "LoadIconA",            0U,  2U, u_LoadIcon },
    { "user32.dll", "LoadIconW",            0U,  2U, u_LoadIcon },
    { "user32.dll", "MessageBoxA",          0U,  4U, u_MessageBoxA },
    { "user32.dll", "MessageBoxW",          0U,  4U, u_MessageBoxW },
    { "user32.dll", "MoveWindow",           0U,  6U, u_MoveWindow },
    { "user32.dll", "OffsetRect",           0U,  3U, u_OffsetRect },
    { "user32.dll", "PeekMessageA",         0U,  5U, peek_guest },
    { "user32.dll", "PeekMessageW",         0U,  5U, peek_guest },
    { "user32.dll", "PostMessageA",         0U,  4U, u_PostMessage },
    { "user32.dll", "PostMessageW",         0U,  4U, u_PostMessage },
    { "user32.dll", "PostQuitMessage",      0U,  1U, u_PostQuitMessage },
    { "user32.dll", "PtInRect",             0U,  2U, u_PtInRect },
    { "user32.dll", "RegisterClassA",       0U,  1U, u_RegisterClassA },
    { "user32.dll", "RegisterClassExA",     0U,  1U, u_RegisterClassExA },
    { "user32.dll", "RegisterClassExW",     0U,  1U, u_RegisterClassExW },
    { "user32.dll", "RegisterClassW",       0U,  1U, u_RegisterClassW },
    { "user32.dll", "ReleaseCapture",       0U,  0U, u_ReleaseCapture },
    { "user32.dll", "ReleaseDC",            0U,  2U, u_ReleaseDC },
    { "user32.dll", "ScreenToClient",       0U,  2U, u_ScreenToClient },
    { "user32.dll", "SendDlgItemMessageA",  0U,  5U, u_SendDlgItemMessageA },
    { "user32.dll", "SendDlgItemMessageW",  0U,  5U, u_SendDlgItemMessageW },
    { "user32.dll", "SendMessageA",         0U,  4U, u_SendMessageA },
    { "user32.dll", "SendMessageW",         0U,  4U, u_SendMessageW },
    { "user32.dll", "SetActiveWindow",      0U,  1U, u_SetActiveWindow },
    { "user32.dll", "SetCapture",           0U,  1U, u_SetCapture },
    { "user32.dll", "SetCursor",            0U,  1U, u_SetCursor },
    { "user32.dll", "SetDlgItemInt",        0U,  4U, u_SetDlgItemInt },
    { "user32.dll", "SetDlgItemTextA",      0U,  3U, u_SetDlgItemTextA },
    { "user32.dll", "SetDlgItemTextW",      0U,  3U, u_SetDlgItemTextW },
    { "user32.dll", "SetFocus",             0U,  1U, u_SetFocus },
    { "user32.dll", "SetForegroundWindow",  0U,  1U, u_SetForegroundWindow },
    { "user32.dll", "SetRect",              0U,  5U, u_SetRect },
    { "user32.dll", "SetTimer",             0U,  4U, u_SetTimer },
    { "user32.dll", "SetWindowLongA",       0U,  3U, u_SetWindowLong },
    { "user32.dll", "SetWindowLongPtrA",    0U,  3U, u_SetWindowLongPtr },
    { "user32.dll", "SetWindowLongPtrW",    0U,  3U, u_SetWindowLongPtr },
    { "user32.dll", "SetWindowLongW",       0U,  3U, u_SetWindowLong },
    { "user32.dll", "SetWindowPos",         0U,  7U, u_SetWindowPos },
    { "user32.dll", "SetWindowTextA",       0U,  2U, u_SetWindowTextA },
    { "user32.dll", "SetWindowTextW",       0U,  2U, u_SetWindowTextW },
    { "user32.dll", "ShowCursor",           0U,  1U, u_ShowCursor },
    { "user32.dll", "ShowWindow",           0U,  2U, u_ShowWindow },
    { "user32.dll", "TranslateMessage",     0U,  1U, u_TranslateMessage },
    { "user32.dll", "UnregisterClassA",     0U,  2U, u_UnregisterClassA },
    { "user32.dll", "UnregisterClassW",     0U,  2U, u_UnregisterClassW },
    { "user32.dll", "UpdateWindow",         0U,  1U, u_UpdateWindow },
    { "user32.dll", "ValidateRect",         0U,  2U, u_ValidateRect },
    { "user32.dll", "WaitMessage",          0U,  0U, u_WaitMessage },
};

const win32_export_entry_t *win32_user32_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_exports / sizeof g_exports[0];
    return g_exports;
}
