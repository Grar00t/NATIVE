/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"

#define U32_MAX_CLASSES   8U
#define U32_MAX_WINDOWS   8U
#define U32_MAX_MSGS      64U
#define GDI_MAX_DCS       16U
#define GDI_MAX_OBJECTS   32U

typedef struct {
    char     name[64];
    uint64_t wndproc;
    uint64_t hbr_bg;
    uint8_t  used;
} u32_class_t;

typedef struct {
    uint64_t wndproc;
    uint64_t hbr_bg;
    int      x;
    int      y;
    int      w;
    int      h;
    uint8_t  used;
    uint8_t  visible;
    uint8_t  dirty;
    uint8_t  destroyed;
} u32_window_t;

typedef struct {
    WIN32_MSG msg;
} u32_msg_slot_t;

typedef enum {
    GDI_OBJ_NONE = 0,
    GDI_OBJ_BRUSH,
    GDI_OBJ_BITMAP
} gdi_obj_kind_t;

typedef struct {
    gdi_obj_kind_t kind;
    uint32_t       gen;
    uint32_t       color_abgr;
    int            bmp_w;
    int            bmp_h;
    int            bmp_is_bgra;
    uint32_t      *bmp_pixels;
} gdi_obj_t;

typedef enum {
    DC_KIND_NONE = 0,
    DC_KIND_SCREEN,
    DC_KIND_MEMORY
} gdi_dc_kind_t;

typedef struct {
    gdi_dc_kind_t kind;
    uint32_t      gen;
    win32_hwnd_t  hwnd;
    uint32_t      fg_abgr;
    uint32_t      bg_abgr;
    int           bk_mode;
    win32_hgdiobj_t selected_brush;
    win32_hgdiobj_t selected_bmp;
} gdi_dc_t;

static u32_class_t    g_classes[U32_MAX_CLASSES];
static u32_window_t   g_windows[U32_MAX_WINDOWS];
static u32_msg_slot_t g_msg_q[U32_MAX_MSGS];
static uint32_t       g_msg_head = 0U;
static uint32_t       g_msg_tail = 0U;
static int            g_quit_posted = 0;
static int32_t        g_quit_code = 0;

static gdi_obj_t      g_gdi_objs[GDI_MAX_OBJECTS];
static gdi_dc_t       g_dcs[GDI_MAX_DCS];

static uint32_t colorref_to_abgr(uint32_t cref) {
    /* Win32 COLORREF is 0x00BBGGRR; Olive ABGR opaque is 0xFFBBGGRR. */
    return (cref & 0x00FFFFFFU) | 0xFF000000U;
}

static uint32_t abgr_to_colorref(uint32_t abgr) {
    return abgr & 0x00FFFFFFU;
}

static uint64_t encode_gdi_handle(uint32_t idx, uint32_t gen, uint32_t tag) {
    return ((uint64_t)gen << 16U) | (uint64_t)(tag + idx);
}

static u32_window_t *resolve_hwnd(win32_hwnd_t hwnd) {
    if (hwnd < 0x2000ULL || hwnd >= (0x2000ULL + U32_MAX_WINDOWS)) {
        return NULL;
    }
    const uint32_t idx = (uint32_t)(hwnd - 0x2000ULL);
    if (!g_windows[idx].used || g_windows[idx].destroyed) {
        return NULL;
    }
    return &g_windows[idx];
}

static gdi_obj_t *resolve_gdi_obj(win32_hgdiobj_t h) {
    if (h == 0ULL) {
        return NULL;
    }
    const uint64_t low = h & 0xFFFFULL;
    const uint64_t gen = h >> 16U;
    if (low < 0x3000ULL || low >= (0x3000ULL + GDI_MAX_OBJECTS)) {
        return NULL;
    }
    const uint32_t idx = (uint32_t)(low - 0x3000ULL);
    if (g_gdi_objs[idx].kind == GDI_OBJ_NONE || (uint64_t)g_gdi_objs[idx].gen != gen) {
        return NULL;
    }
    return &g_gdi_objs[idx];
}

static gdi_dc_t *resolve_dc(win32_hdc_t hdc) {
    if (hdc == 0ULL) {
        return NULL;
    }
    const uint64_t low = hdc & 0xFFFFULL;
    const uint64_t gen = hdc >> 16U;
    if (low < 0x4000ULL || low >= (0x4000ULL + GDI_MAX_DCS)) {
        return NULL;
    }
    const uint32_t idx = (uint32_t)(low - 0x4000ULL);
    if (g_dcs[idx].kind == DC_KIND_NONE || (uint64_t)g_dcs[idx].gen != gen) {
        return NULL;
    }
    return &g_dcs[idx];
}

static int queue_push_msg(win32_hwnd_t hwnd, uint32_t message, uint64_t wp, int64_t lp) {
    const uint32_t next = (g_msg_tail + 1U) % U32_MAX_MSGS;
    if (next == g_msg_head) {
        return 0;
    }
    memset(&g_msg_q[g_msg_tail].msg, 0, sizeof(WIN32_MSG));
    g_msg_q[g_msg_tail].msg.hwnd = hwnd;
    g_msg_q[g_msg_tail].msg.message = message;
    g_msg_q[g_msg_tail].msg.wParam = wp;
    g_msg_q[g_msg_tail].msg.lParam = lp;
    g_msg_tail = next;
    return 1;
}

static win32_hdc_t alloc_dc(gdi_dc_kind_t kind, win32_hwnd_t hwnd) {
    for (uint32_t i = 0U; i < GDI_MAX_DCS; ++i) {
        if (g_dcs[i].kind == DC_KIND_NONE) {
            g_dcs[i].kind = kind;
            g_dcs[i].hwnd = hwnd;
            g_dcs[i].fg_abgr = 0xFF000000U;
            g_dcs[i].bg_abgr = 0xFFFFFFFFU;
            g_dcs[i].bk_mode = WIN32_OPAQUE;
            g_dcs[i].selected_brush = 0ULL;
            g_dcs[i].selected_bmp = 0ULL;
            return encode_gdi_handle(i, g_dcs[i].gen, 0x4000U);
        }
    }
    return 0ULL;
}

static void release_dc_handle(win32_hdc_t hdc) {
    gdi_dc_t *dc = resolve_dc(hdc);
    if (dc != NULL) {
        dc->kind = DC_KIND_NONE;
        ++dc->gen;
    }
}

static void dc_bounds(const win32_runtime_t *rt, const gdi_dc_t *dc,
                      int *out_ox, int *out_oy, int *out_cx0, int *out_cy0,
                      int *out_cx1, int *out_cy1) {
    int fb_w = 1024;
    int fb_h = 768;
    if (rt != NULL && rt->hooks != NULL) {
        if (rt->hooks->fb_width != NULL) {
            fb_w = rt->hooks->fb_width(rt->hooks->ctx);
        }
        if (rt->hooks->fb_height != NULL) {
            fb_h = rt->hooks->fb_height(rt->hooks->ctx);
        }
    }
    const u32_window_t *w = resolve_hwnd(dc->hwnd);
    if (w != NULL) {
        const int ox = w->x;
        const int oy = w->y;
        int x0 = ox < 0 ? 0 : ox;
        int y0 = oy < 0 ? 0 : oy;
        int x1 = ox + w->w;
        int y1 = oy + w->h;
        if (x1 > fb_w) x1 = fb_w;
        if (y1 > fb_h) y1 = fb_h;
        *out_ox = ox;
        *out_oy = oy;
        *out_cx0 = x0;
        *out_cy0 = y0;
        *out_cx1 = x1;
        *out_cy1 = y1;
    } else {
        *out_ox = 0;
        *out_oy = 0;
        *out_cx0 = 0;
        *out_cy0 = 0;
        *out_cx1 = fb_w;
        *out_cy1 = fb_h;
    }
}

void win32_user32_gdi_reset(win32_runtime_t *rt) {
    (void)rt;
    memset(g_classes, 0, sizeof(g_classes));
    memset(g_windows, 0, sizeof(g_windows));
    memset(g_msg_q, 0, sizeof(g_msg_q));
    g_msg_head = 0U;
    g_msg_tail = 0U;
    g_quit_posted = 0;
    g_quit_code = 0;
    memset(g_gdi_objs, 0, sizeof(g_gdi_objs));
    memset(g_dcs, 0, sizeof(g_dcs));
    for (uint32_t i = 0U; i < GDI_MAX_OBJECTS; ++i) {
        g_gdi_objs[i].gen = 1U;
    }
    for (uint32_t i = 0U; i < GDI_MAX_DCS; ++i) {
        g_dcs[i].gen = 1U;
    }
}

/* --- user32.dll --- */

static uint64_t u32_RegisterClassA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const WIN32_WNDCLASSA *wc = (const WIN32_WNDCLASSA *)(uintptr_t)args[0];

    if (wc == NULL || wc->lpfnWndProc == 0ULL || wc->lpszClassName == NULL ||
        wc->lpszClassName[0] == '\0') {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    for (uint32_t i = 0U; i < U32_MAX_CLASSES; ++i) {
        if (g_classes[i].used && w32_strieq(g_classes[i].name, wc->lpszClassName)) {
            win32_set_last_error(rt, WIN32_ERROR_CLASS_EXISTS);
            return 0ULL;
        }
    }
    for (uint32_t i = 0U; i < U32_MAX_CLASSES; ++i) {
        if (!g_classes[i].used) {
            g_classes[i].used = 1U;
            w32_strlcpy(g_classes[i].name, wc->lpszClassName, sizeof(g_classes[i].name));
            g_classes[i].wndproc = wc->lpfnWndProc;
            g_classes[i].hbr_bg = wc->hbrBackground;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return (uint64_t)(i + 1U);
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    return 0ULL;
}

static uint64_t u32_CreateWindowExA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    (void)args[0]; /* dwExStyle */
    const uintptr_t cls_arg = (uintptr_t)args[1];
    (void)args[2]; /* lpWindowName */
    const uint32_t style = (uint32_t)args[3];
    int x = (int)(int32_t)args[4];
    int y = (int)(int32_t)args[5];
    int w = (int)(int32_t)args[6];
    int h = (int)(int32_t)args[7];

    const u32_class_t *cls = NULL;
    if ((cls_arg >> 16U) == 0U) {
        const uint32_t atom = (uint32_t)cls_arg;
        if (atom >= 1U && atom <= U32_MAX_CLASSES && g_classes[atom - 1U].used) {
            cls = &g_classes[atom - 1U];
        }
    } else {
        const char *cls_name = (const char *)cls_arg;
        for (uint32_t i = 0U; i < U32_MAX_CLASSES; ++i) {
            if (g_classes[i].used && w32_strieq(g_classes[i].name, cls_name)) {
                cls = &g_classes[i];
                break;
            }
        }
    }
    if (cls == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_CLASS_NOT_FOUND);
        return 0ULL;
    }

    if (x == (int)0x80000000U) x = 40;
    if (y == (int)0x80000000U) y = 40;
    if (w <= 0 || w == (int)0x80000000U) w = 480;
    if (h <= 0 || h == (int)0x80000000U) h = 320;

    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        if (!g_windows[i].used) {
            g_windows[i].used = 1U;
            g_windows[i].wndproc = cls->wndproc;
            g_windows[i].hbr_bg = cls->hbr_bg;
            g_windows[i].x = x;
            g_windows[i].y = y;
            g_windows[i].w = w;
            g_windows[i].h = h;
            g_windows[i].visible = ((style & WIN32_WS_VISIBLE) != 0U) ? 1U : 0U;
            g_windows[i].dirty = g_windows[i].visible;
            g_windows[i].destroyed = 0U;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return (uint64_t)(0x2000U + i);
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    return 0ULL;
}

static uint64_t u32_ShowWindow(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    u32_window_t *w = resolve_hwnd(args[0]);
    const int cmd = (int)(int32_t)args[1];
    if (w == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    const uint64_t prev = w->visible ? WIN32_TRUE : WIN32_FALSE;
    w->visible = (cmd != WIN32_SW_HIDE) ? 1U : 0U;
    if (w->visible) {
        w->dirty = 1U;
    }
    return prev;
}

static uint64_t u32_UpdateWindow(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_hwnd_t hwnd = args[0];
    u32_window_t *w = resolve_hwnd(hwnd);
    if (w == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (w->dirty && w->wndproc != 0ULL) {
        w->dirty = 0U;
        (void)win32_call_guest((const void *)(uintptr_t)w->wndproc,
                               hwnd, WIN32_WM_PAINT, 0ULL, 0ULL);
    }
    return WIN32_TRUE;
}

/* LoadCursorA/W. Only the stock cursors (IDC_ARROW and the rest, an integer
 * resource id with no module) are known; each comes back as a stable handle.
 * Cursor resources inside a module and cursors loaded by name are not
 * supported, so they fail with ERROR_NOT_SUPPORTED instead of returning a
 * handle that stands for nothing. */
#define U32_CURSOR_HANDLE_BASE 0x00070000ULL

static int u32_stock_cursor(uint64_t id) {
    switch (id) {
        case 32512U: /* IDC_ARROW */
        case 32513U: /* IDC_IBEAM */
        case 32514U: /* IDC_WAIT */
        case 32515U: /* IDC_CROSS */
        case 32516U: /* IDC_UPARROW */
        case 32640U: /* IDC_SIZE */
        case 32641U: /* IDC_ICON */
        case 32642U: /* IDC_SIZENWSE */
        case 32643U: /* IDC_SIZENESW */
        case 32644U: /* IDC_SIZEWE */
        case 32645U: /* IDC_SIZENS */
        case 32646U: /* IDC_SIZEALL */
        case 32648U: /* IDC_NO */
        case 32649U: /* IDC_HAND */
        case 32650U: /* IDC_APPSTARTING */
        case 32651U: /* IDC_HELP */
            return 1;
        default:
            return 0;
    }
}

static uint64_t u32_LoadCursor(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    if (args[0] != 0ULL || args[1] > 0xFFFFULL || !u32_stock_cursor(args[1])) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return U32_CURSOR_HANDLE_BASE + args[1];
}

static uint64_t u32_DefWindowProcA(const uint64_t *args) {
    const win32_hwnd_t hwnd = args[0];
    const uint32_t msg = (uint32_t)args[1];
    u32_window_t *w = resolve_hwnd(hwnd);
    if (w != NULL && msg == WIN32_WM_CLOSE) {
        w->destroyed = 1U;
        if (w->wndproc != 0ULL) {
            (void)win32_call_guest((const void *)(uintptr_t)w->wndproc,
                                   hwnd, WIN32_WM_DESTROY, 0ULL, 0ULL);
        }
    }
    return 0ULL;
}

static void drain_platform_input(const win32_runtime_t *rt) {
    if (rt == NULL || rt->hooks == NULL || rt->hooks->poll_input == NULL) {
        return;
    }
    win32_hwnd_t focus = 0ULL;
    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].visible && !g_windows[i].destroyed) {
            focus = (uint64_t)(0x2000U + i);
            break;
        }
    }
    uint32_t msg = 0U;
    uint64_t wp = 0ULL;
    int64_t lp = 0LL;
    while (rt->hooks->poll_input(rt->hooks->ctx, &msg, &wp, &lp)) {
        if (!queue_push_msg(focus, msg, wp, lp)) {
            break;
        }
    }
}

static int msg_matches(const WIN32_MSG *m, win32_hwnd_t filter_hwnd,
                       uint32_t min_msg, uint32_t max_msg) {
    if (filter_hwnd != 0ULL && m->hwnd != filter_hwnd) {
        return 0;
    }
    if ((min_msg != 0U || max_msg != 0U) &&
        (m->message < min_msg || m->message > max_msg)) {
        return 0;
    }
    return 1;
}

static uint64_t u32_PeekMessageA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_MSG *out_msg = (WIN32_MSG *)(uintptr_t)args[0];
    const win32_hwnd_t hwnd = args[1];
    const uint32_t min_m = (uint32_t)args[2];
    const uint32_t max_m = (uint32_t)args[3];
    const uint32_t remove_flag = (uint32_t)args[4];

    if (out_msg == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }

    drain_platform_input(rt);

    if (g_msg_head != g_msg_tail) {
        const uint32_t idx = g_msg_head;
        if (msg_matches(&g_msg_q[idx].msg, hwnd, min_m, max_m)) {
            *out_msg = g_msg_q[idx].msg;
            if ((remove_flag & 1U) != 0U) {
                g_msg_head = (g_msg_head + 1U) % U32_MAX_MSGS;
            }
            return WIN32_TRUE;
        }
    }

    for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].visible && !g_windows[i].destroyed &&
            g_windows[i].dirty) {
            const win32_hwnd_t wh = (uint64_t)(0x2000U + i);
            WIN32_MSG m;
            memset(&m, 0, sizeof(m));
            m.hwnd = wh;
            m.message = WIN32_WM_PAINT;
            if (msg_matches(&m, hwnd, min_m, max_m)) {
                *out_msg = m;
                if ((remove_flag & 1U) != 0U) {
                    g_windows[i].dirty = 0U;
                }
                return WIN32_TRUE;
            }
        }
    }

    if (g_quit_posted) {
        WIN32_MSG m;
        memset(&m, 0, sizeof(m));
        m.message = WIN32_WM_QUIT;
        m.wParam = (uint64_t)(uint32_t)g_quit_code;
        if (msg_matches(&m, hwnd, min_m, max_m)) {
            *out_msg = m;
            if ((remove_flag & 1U) != 0U) {
                g_quit_posted = 0;
            }
            return WIN32_TRUE;
        }
    }

    return WIN32_FALSE;
}

static uint64_t u32_GetMessageA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_MSG *out_msg = (WIN32_MSG *)(uintptr_t)args[0];
    if (out_msg == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return (uint64_t)(int64_t)-1;
    }
    const uint64_t peek_args[5] = { args[0], args[1], args[2], args[3], 1ULL };
    if (!u32_PeekMessageA(peek_args)) {
        return 0ULL;
    }
    return (out_msg->message == WIN32_WM_QUIT) ? 0ULL : 1ULL;
}

static uint64_t u32_TranslateMessage(const uint64_t *args) {
    const WIN32_MSG *m = (const WIN32_MSG *)(uintptr_t)args[0];
    if (m != NULL && m->message == WIN32_WM_KEYDOWN &&
        m->wParam >= 0x20ULL && m->wParam <= 0x7EULL) {
        (void)queue_push_msg(m->hwnd, WIN32_WM_CHAR, m->wParam, m->lParam);
        return WIN32_TRUE;
    }
    return WIN32_FALSE;
}

static uint64_t u32_DispatchMessageA(const uint64_t *args) {
    const WIN32_MSG *m = (const WIN32_MSG *)(uintptr_t)args[0];
    if (m == NULL) {
        return 0ULL;
    }
    const u32_window_t *w = resolve_hwnd(m->hwnd);
    if (w == NULL || w->wndproc == 0ULL) {
        return 0ULL;
    }
    return win32_call_guest((const void *)(uintptr_t)w->wndproc,
                            m->hwnd, (uint64_t)m->message, m->wParam, (uint64_t)m->lParam);
}

static uint64_t u32_PostQuitMessage(const uint64_t *args) {
    g_quit_posted = 1;
    g_quit_code = (int32_t)args[0];
    return 0ULL;
}

static uint64_t u32_BeginPaint(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_hwnd_t hwnd = args[0];
    WIN32_PAINTSTRUCT *ps = (WIN32_PAINTSTRUCT *)(uintptr_t)args[1];
    u32_window_t *w = resolve_hwnd(hwnd);

    if (w == NULL || ps == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    memset(ps, 0, sizeof(*ps));
    const win32_hdc_t hdc = alloc_dc(DC_KIND_SCREEN, hwnd);
    if (hdc == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    w->dirty = 0U;
    ps->hdc = hdc;
    ps->fErase = WIN32_TRUE;
    ps->rcPaint.left = 0;
    ps->rcPaint.top = 0;
    ps->rcPaint.right = w->w;
    ps->rcPaint.bottom = w->h;
    return hdc;
}

static uint64_t u32_EndPaint(const uint64_t *args) {
    const u32_window_t *w = resolve_hwnd(args[0]);
    const WIN32_PAINTSTRUCT *ps = (const WIN32_PAINTSTRUCT *)(uintptr_t)args[1];
    if (w == NULL || ps == NULL) {
        return WIN32_FALSE;
    }
    release_dc_handle(ps->hdc);
    return WIN32_TRUE;
}

static uint64_t u32_InvalidateRect(const uint64_t *args) {
    const win32_hwnd_t hwnd = args[0];
    if (hwnd == 0ULL) {
        for (uint32_t i = 0U; i < U32_MAX_WINDOWS; ++i) {
            if (g_windows[i].used && g_windows[i].visible) {
                g_windows[i].dirty = 1U;
            }
        }
        return WIN32_TRUE;
    }
    u32_window_t *w = resolve_hwnd(hwnd);
    if (w == NULL) {
        return WIN32_FALSE;
    }
    w->dirty = 1U;
    return WIN32_TRUE;
}

static uint64_t u32_GetClientRect(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const u32_window_t *w = resolve_hwnd(args[0]);
    WIN32_RECT *rc = (WIN32_RECT *)(uintptr_t)args[1];
    if (w == NULL || rc == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    rc->left = 0;
    rc->top = 0;
    rc->right = w->w;
    rc->bottom = w->h;
    return WIN32_TRUE;
}

static uint64_t u32_GetDC(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_hwnd_t hwnd = args[0];
    if (hwnd != 0ULL && resolve_hwnd(hwnd) == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    const win32_hdc_t hdc = alloc_dc(DC_KIND_SCREEN, hwnd);
    if (hdc == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    }
    return hdc;
}

static uint64_t u32_ReleaseDC(const uint64_t *args) {
    (void)args[0];
    const gdi_dc_t *dc = resolve_dc(args[1]);
    if (dc == NULL || dc->kind != DC_KIND_SCREEN) {
        return 0ULL;
    }
    release_dc_handle(args[1]);
    return 1ULL;
}

static uint64_t gdi_CreateSolidBrush(const uint64_t *args);

static uint64_t u32_FillRect(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    gdi_dc_t *dc = resolve_dc(args[0]);
    const WIN32_RECT *rc = (const WIN32_RECT *)(uintptr_t)args[1];
    const win32_hbrush_t hbr = args[2];
    const gdi_obj_t *br = resolve_gdi_obj(hbr);

    if (dc == NULL || rc == NULL || br == NULL || br->kind != GDI_OBJ_BRUSH) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (rc->right <= rc->left || rc->bottom <= rc->top) {
        return 1ULL;
    }

    if (dc->kind == DC_KIND_MEMORY) {
        gdi_obj_t *bmp = resolve_gdi_obj(dc->selected_bmp);
        if (bmp == NULL || bmp->kind != GDI_OBJ_BITMAP || bmp->bmp_pixels == NULL) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
            return 0ULL;
        }
        const int x0 = rc->left < 0 ? 0 : rc->left;
        const int y0 = rc->top < 0 ? 0 : rc->top;
        const int x1 = rc->right > bmp->bmp_w ? bmp->bmp_w : rc->right;
        const int y1 = rc->bottom > bmp->bmp_h ? bmp->bmp_h : rc->bottom;
        const uint32_t col = br->color_abgr;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                bmp->bmp_pixels[(size_t)y * (size_t)bmp->bmp_w + (size_t)x] = col;
            }
        }
        return 1ULL;
    }

    int ox = 0, oy = 0, cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    dc_bounds(rt, dc, &ox, &oy, &cx0, &cy0, &cx1, &cy1);
    int x0 = ox + rc->left;
    int y0 = oy + rc->top;
    int x1 = ox + rc->right;
    int y1 = oy + rc->bottom;
    if (x0 < cx0) x0 = cx0;
    if (y0 < cy0) y0 = cy0;
    if (x1 > cx1) x1 = cx1;
    if (y1 > cy1) y1 = cy1;
    if (x0 < x1 && y0 < y1 && rt != NULL && rt->hooks != NULL &&
        rt->hooks->fb_fill_rect != NULL) {
        rt->hooks->fb_fill_rect(rt->hooks->ctx, x0, y0, x1 - x0, y1 - y0, br->color_abgr);
    }
    return 1ULL;
}

/* --- gdi32.dll --- */

static uint64_t gdi_CreateCompatibleDC(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    (void)args[0]; /* NULL = compatible with screen */
    const win32_hdc_t hdc = alloc_dc(DC_KIND_MEMORY, 0ULL);
    if (hdc == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    }
    return hdc;
}

static uint64_t gdi_DeleteDC(const uint64_t *args) {
    const gdi_dc_t *dc = resolve_dc(args[0]);
    if (dc == NULL || dc->kind != DC_KIND_MEMORY) {
        return WIN32_FALSE;
    }
    release_dc_handle(args[0]);
    return WIN32_TRUE;
}

static uint64_t gdi_CreateSolidBrush(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t cref = (uint32_t)args[0];
    for (uint32_t i = 0U; i < GDI_MAX_OBJECTS; ++i) {
        if (g_gdi_objs[i].kind == GDI_OBJ_NONE) {
            g_gdi_objs[i].kind = GDI_OBJ_BRUSH;
            g_gdi_objs[i].color_abgr = colorref_to_abgr(cref);
            return encode_gdi_handle(i, g_gdi_objs[i].gen, 0x3000U);
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    return 0ULL;
}

static uint64_t gdi_CreateBitmap(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const int w = (int)(int32_t)args[0];
    const int h = (int)(int32_t)args[1];
    const uint32_t planes = (uint32_t)args[2];
    const uint32_t bpp = (uint32_t)args[3];
    const void *bits = (const void *)(uintptr_t)args[4];

    if (rt == NULL || rt->pool == NULL || w <= 0 || h <= 0 ||
        w > 2048 || h > 2048 || planes != 1U || bpp != 32U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }

    uint32_t slot = GDI_MAX_OBJECTS;
    for (uint32_t i = 0U; i < GDI_MAX_OBJECTS; ++i) {
        if (g_gdi_objs[i].kind == GDI_OBJ_NONE) {
            slot = i;
            break;
        }
    }
    if (slot == GDI_MAX_OBJECTS) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }

    const size_t bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
    void *buf = NULL;
    if (mem_pool_alloc(rt->pool, bytes, 16U, &buf) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    if (bits != NULL) {
        memcpy(buf, bits, bytes);
    } else {
        scrub_avx512(buf, bytes, 0U);
    }

    g_gdi_objs[slot].kind = GDI_OBJ_BITMAP;
    g_gdi_objs[slot].bmp_w = w;
    g_gdi_objs[slot].bmp_h = h;
    g_gdi_objs[slot].bmp_is_bgra = 1;
    g_gdi_objs[slot].bmp_pixels = (uint32_t *)buf;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return encode_gdi_handle(slot, g_gdi_objs[slot].gen, 0x3000U);
}

static uint64_t gdi_SelectObject(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    gdi_dc_t *dc = resolve_dc(args[0]);
    const win32_hgdiobj_t ho = args[1];
    const gdi_obj_t *obj = resolve_gdi_obj(ho);

    if (dc == NULL || obj == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if (obj->kind == GDI_OBJ_BRUSH) {
        const win32_hgdiobj_t prev = dc->selected_brush;
        dc->selected_brush = ho;
        return prev;
    }
    if (obj->kind == GDI_OBJ_BITMAP) {
        if (dc->kind != DC_KIND_MEMORY) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
            return 0ULL;
        }
        const win32_hgdiobj_t prev = dc->selected_bmp;
        dc->selected_bmp = ho;
        return prev;
    }
    return 0ULL;
}

static uint64_t gdi_DeleteObject(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    gdi_obj_t *obj = resolve_gdi_obj(args[0]);
    if (obj == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    obj->kind = GDI_OBJ_NONE;
    obj->bmp_pixels = NULL;
    obj->bmp_w = 0;
    obj->bmp_h = 0;
    ++obj->gen;
    return WIN32_TRUE;
}

static uint64_t gdi_SetBkColor(const uint64_t *args) {
    gdi_dc_t *dc = resolve_dc(args[0]);
    if (dc == NULL) {
        return 0xFFFFFFFFULL;
    }
    const uint32_t prev = abgr_to_colorref(dc->bg_abgr);
    dc->bg_abgr = colorref_to_abgr((uint32_t)args[1]);
    return (uint64_t)prev;
}

static uint64_t gdi_SetTextColor(const uint64_t *args) {
    gdi_dc_t *dc = resolve_dc(args[0]);
    if (dc == NULL) {
        return 0xFFFFFFFFULL;
    }
    const uint32_t prev = abgr_to_colorref(dc->fg_abgr);
    dc->fg_abgr = colorref_to_abgr((uint32_t)args[1]);
    return (uint64_t)prev;
}

static uint64_t gdi_SetBkMode(const uint64_t *args) {
    gdi_dc_t *dc = resolve_dc(args[0]);
    const int mode = (int)(int32_t)args[1];
    if (dc == NULL || (mode != WIN32_TRANSPARENT && mode != WIN32_OPAQUE)) {
        return 0ULL;
    }
    const int prev = dc->bk_mode;
    dc->bk_mode = mode;
    return (uint64_t)prev;
}

static uint64_t gdi_BitBlt(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const gdi_dc_t *dst_dc = resolve_dc(args[0]);
    const int dst_x = (int)(int32_t)args[1];
    const int dst_y = (int)(int32_t)args[2];
    int cx = (int)(int32_t)args[3];
    int cy = (int)(int32_t)args[4];
    const gdi_dc_t *src_dc = resolve_dc(args[5]);
    int src_x = (int)(int32_t)args[6];
    int src_y = (int)(int32_t)args[7];
    const uint32_t rop = (uint32_t)args[8];

    if (rop != WIN32_SRCCOPY) {
        w32_log(rt, "WIN32_GDI_ERROR unsupported BitBlt ROP\n");
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    if (dst_dc == NULL || src_dc == NULL || src_dc->kind != DC_KIND_MEMORY) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    const gdi_obj_t *bmp = resolve_gdi_obj(src_dc->selected_bmp);
    if (bmp == NULL || bmp->kind != GDI_OBJ_BITMAP || bmp->bmp_pixels == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (cx <= 0 || cy <= 0) {
        return WIN32_TRUE;
    }

    int ox = 0, oy = 0, cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    dc_bounds(rt, dst_dc, &ox, &oy, &cx0, &cy0, &cx1, &cy1);

    int x0 = ox + dst_x;
    int y0 = oy + dst_y;
    if (x0 < cx0) {
        const int skip = cx0 - x0;
        src_x += skip;
        cx -= skip;
        x0 = cx0;
    }
    if (y0 < cy0) {
        const int skip = cy0 - y0;
        src_y += skip;
        cy -= skip;
        y0 = cy0;
    }
    if (src_x < 0) {
        const int skip = -src_x;
        x0 += skip;
        cx -= skip;
        src_x = 0;
    }
    if (src_y < 0) {
        const int skip = -src_y;
        y0 += skip;
        cy -= skip;
        src_y = 0;
    }
    if (x0 + cx > cx1) cx = cx1 - x0;
    if (y0 + cy > cy1) cy = cy1 - y0;
    if (src_x + cx > bmp->bmp_w) cx = bmp->bmp_w - src_x;
    if (src_y + cy > bmp->bmp_h) cy = bmp->bmp_h - src_y;

    if (cx > 0 && cy > 0 && rt != NULL && rt->hooks != NULL &&
        rt->hooks->fb_blit_pixels != NULL) {
        rt->hooks->fb_blit_pixels(rt->hooks->ctx, x0, y0, cx, cy,
                                  bmp->bmp_pixels, src_x, src_y,
                                  bmp->bmp_w, bmp->bmp_is_bgra);
    }
    return WIN32_TRUE;
}

static uint64_t gdi_TextOutA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const gdi_dc_t *dc = resolve_dc(args[0]);
    const int x = (int)(int32_t)args[1];
    const int y = (int)(int32_t)args[2];
    const char *str = (const char *)(uintptr_t)args[3];
    const int count = (int)(int32_t)args[4];

    if (dc == NULL || dc->kind != DC_KIND_SCREEN) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (str == NULL || count < 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (count == 0) {
        return WIN32_TRUE;
    }

    char utf8[256];
    const size_t n = ((size_t)count < (sizeof(utf8) - 1U)) ? (size_t)count : (sizeof(utf8) - 1U);
    memcpy(utf8, str, n);
    utf8[n] = '\0';

    int ox = 0, oy = 0, cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    dc_bounds(rt, dc, &ox, &oy, &cx0, &cy0, &cx1, &cy1);

    if (rt != NULL && rt->hooks != NULL && rt->hooks->fb_text_out != NULL &&
        cx1 > cx0 && cy1 > cy0) {
        const int rc = rt->hooks->fb_text_out(
            rt->hooks->ctx, ox + x, oy + y, cx0, cy0, cx1 - cx0, cy1 - cy0,
            utf8, dc->fg_abgr, dc->bg_abgr, dc->bk_mode == WIN32_OPAQUE);
        if (rc != 0) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
            return WIN32_FALSE;
        }
    }
    return WIN32_TRUE;
}

static const win32_export_entry_t g_user32_exports[] = {
    { "user32.dll", "RegisterClassA",   0U,  1U, u32_RegisterClassA },
    { "user32.dll", "CreateWindowExA",  0U, 12U, u32_CreateWindowExA },
    { "user32.dll", "ShowWindow",       0U,  2U, u32_ShowWindow },
    { "user32.dll", "UpdateWindow",     0U,  1U, u32_UpdateWindow },
    { "user32.dll", "DefWindowProcA",   0U,  4U, u32_DefWindowProcA },
    { "user32.dll", "GetMessageA",      0U,  4U, u32_GetMessageA },
    { "user32.dll", "PeekMessageA",     0U,  5U, u32_PeekMessageA },
    { "user32.dll", "TranslateMessage", 0U,  1U, u32_TranslateMessage },
    { "user32.dll", "DispatchMessageA", 0U,  1U, u32_DispatchMessageA },
    { "user32.dll", "PostQuitMessage",  0U,  1U, u32_PostQuitMessage },
    { "user32.dll", "BeginPaint",       0U,  2U, u32_BeginPaint },
    { "user32.dll", "EndPaint",         0U,  2U, u32_EndPaint },
    { "user32.dll", "InvalidateRect",   0U,  3U, u32_InvalidateRect },
    { "user32.dll", "GetClientRect",    0U,  2U, u32_GetClientRect },
    { "user32.dll", "GetDC",            0U,  1U, u32_GetDC },
    { "user32.dll", "ReleaseDC",        0U,  2U, u32_ReleaseDC },
    { "user32.dll", "FillRect",         0U,  3U, u32_FillRect },
    { "user32.dll", "LoadCursorA",      0U,  2U, u32_LoadCursor },
    { "user32.dll", "LoadCursorW",      0U,  2U, u32_LoadCursor }
};

static const win32_export_entry_t g_gdi32_exports[] = {
    { "gdi32.dll", "CreateCompatibleDC", 0U, 1U, gdi_CreateCompatibleDC },
    { "gdi32.dll", "DeleteDC",           0U, 1U, gdi_DeleteDC },
    { "gdi32.dll", "CreateSolidBrush",   0U, 1U, gdi_CreateSolidBrush },
    { "gdi32.dll", "CreateBitmap",       0U, 5U, gdi_CreateBitmap },
    { "gdi32.dll", "SelectObject",       0U, 2U, gdi_SelectObject },
    { "gdi32.dll", "DeleteObject",       0U, 1U, gdi_DeleteObject },
    { "gdi32.dll", "SetBkColor",         0U, 2U, gdi_SetBkColor },
    { "gdi32.dll", "SetTextColor",       0U, 2U, gdi_SetTextColor },
    { "gdi32.dll", "SetBkMode",          0U, 2U, gdi_SetBkMode },
    { "gdi32.dll", "BitBlt",             0U, 9U, gdi_BitBlt },
    { "gdi32.dll", "TextOutA",           0U, 5U, gdi_TextOutA }
};

const win32_export_entry_t *win32_user32_exports(size_t *out_count) {
    if (out_count != NULL) {
        *out_count = sizeof(g_user32_exports) / sizeof(g_user32_exports[0]);
    }
    return g_user32_exports;
}

const win32_export_entry_t *win32_gdi32_exports(size_t *out_count) {
    if (out_count != NULL) {
        *out_count = sizeof(g_gdi32_exports) / sizeof(g_gdi32_exports[0]);
    }
    return g_gdi32_exports;
}
