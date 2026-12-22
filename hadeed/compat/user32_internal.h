/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Shared by the user32 and gdi32 files. Strings are kept as UTF-8 inside:
 * an A function takes and returns UTF-8, a W function UTF-16. */
#ifndef HADEED_USER32_INTERNAL_H
#define HADEED_USER32_INTERNAL_H

#include "win32_internal.h"

#define U32_MAX_CLASSES  32U
#define U32_MAX_WINDOWS  96U
#define U32_MAX_MSGS     128U
#define U32_MAX_TIMERS   16U
#define U32_TITLE_BYTES  256U
#define U32_EXTRA_BYTES  64U

/* Window frame, in Hadeed's proportions. */
#define U32_CAPTION_H    30
#define U32_BORDER_W     1
#define U32_CAPTION_BTN  40

#define WS_CHILD_        0x40000000U
#define WS_POPUP_        0x80000000U
#define WS_DISABLED_     0x08000000U
#define WS_BORDER_       0x00800000U
#define WS_CAPTION_      0x00C00000U
#define WS_SYSMENU_      0x00080000U
#define WS_TABSTOP_      0x00010000U
#define WS_MAXIMIZEBOX_  0x00010000U
#define WS_EX_CLIENTEDGE_ 0x00000200U

#define WM_CREATE_       0x0001U
#define WM_MOVE_         0x0003U
#define WM_SIZE_         0x0005U
#define WM_ACTIVATE_     0x0006U
#define WM_SETFOCUS_     0x0007U
#define WM_KILLFOCUS_    0x0008U
#define WM_ENABLE_       0x000AU
#define WM_SETTEXT_      0x000CU
#define WM_GETTEXT_      0x000DU
#define WM_GETTEXTLENGTH_ 0x000EU
#define WM_ERASEBKGND_   0x0014U
#define WM_SHOWWINDOW_   0x0018U
#define WM_SETFONT_      0x0030U
#define WM_GETFONT_      0x0031U
#define WM_NCCREATE_     0x0081U
#define WM_NCDESTROY_    0x0082U
#define WM_GETDLGCODE_   0x0087U
#define WM_INITDIALOG_   0x0110U
#define WM_COMMAND_      0x0111U
#define WM_SYSCOMMAND_   0x0112U
#define WM_TIMER_        0x0113U
#define WM_CTLCOLOREDIT_ 0x0133U
#define WM_CTLCOLORLISTBOX_ 0x0134U
#define WM_CTLCOLORBTN_  0x0135U
#define WM_CTLCOLORSTATIC_ 0x0138U
#define WM_LBUTTONDBLCLK_ 0x0203U
#define WM_RBUTTONDBLCLK_ 0x0206U
#define WM_CUT_          0x0300U
#define WM_COPY_         0x0301U
#define WM_PASTE_        0x0302U
#define WM_CLEAR_        0x0303U

/* Same values as winuser.h. */
enum {
    COLOR_BACKGROUND_ = 1, COLOR_WINDOW_ = 5, COLOR_WINDOWFRAME_ = 6, COLOR_WINDOWTEXT_ = 8,
    COLOR_HIGHLIGHT_ = 13, COLOR_HIGHLIGHTTEXT_ = 14, COLOR_BTNFACE_ = 15, COLOR_BTNSHADOW_ = 16,
    COLOR_GRAYTEXT_ = 17, U32_SYS_COLORS = 31
};
enum { DEFAULT_GUI_FONT_ = 17 };

/* Window classes user32 itself provides. */
enum u32_builtin { U32_GUEST = 0, U32_BUTTON, U32_EDIT, U32_STATIC, U32_LISTBOX, U32_DIALOG };

typedef struct { int x0, y0, x1, y1; } u32_box_t;

typedef struct {
    uint64_t wndproc;
    uint64_t hbr_bg;
    uint64_t hinstance;
    uint64_t id;             /* control identifier, or the menu handle */
    uint64_t userdata;
    uint64_t font;
    win32_hwnd_t parent;     /* child: parent; else the owner */
    win32_hwnd_t last_focus; /* focus inside this top-level window when it was last active */
    uint8_t  extra[U32_EXTRA_BYTES];
    uint32_t extra_bytes;
    uint32_t style;
    uint32_t exstyle;
    uint32_t class_style;
    uint32_t class_index;    /* 0 for a built-in class */
    uint32_t gen;
    uint32_t z;              /* stacking order: higher is nearer the user */
    int      x, y, w, h;     /* whole window; a child's x, y are in its parent's client area */
    int      nx, ny, nw, nh; /* rectangle to restore from maximized */
    u32_box_t update;        /* client area waiting to be painted */
    uint8_t  used, visible, enabled, wide, destroying, builtin, maximized, shown_once;
    uint8_t  paint_pending;  /* WM_PAINT still to be generated */
    uint8_t  erase;          /* BeginPaint must send WM_ERASEBKGND */
    char     title[U32_TITLE_BYTES];
    /* Controls (user32_controls.c). */
    char    *buf;            /* EDIT text, LISTBOX items; kept for the slot's next owner */
    uint32_t cap, len;
    uint32_t caret, anchor, limit;
    int      top, state, count, scroll_x;
    uint8_t  pressed, readonly, password;
} u32_window_t;

typedef struct {
    int       screen;        /* 0: pixels is the target */
    int       ox, oy;        /* where the DC's (0, 0) is on the screen */
    int       w, h;          /* memory target size */
    int       flip;          /* memory target whose rows run upwards */
    uint32_t *pixels;        /* BGRA, one word a pixel */
    u32_box_t own;           /* the one clip rectangle of a memory target */
    const u32_box_t *clip;   /* target rectangles that may be drawn, in target coordinates */
    unsigned  clips;
} gfx_t;

/* --- user32_gdi_bridge.c: windows and messages --- */
u32_window_t *u32_window(win32_hwnd_t hwnd);
u32_window_t *u32_slot(uint32_t index);
win32_hwnd_t  u32_handle(const u32_window_t *w);
u32_box_t     u32_outer_box(const u32_window_t *w);   /* on the screen */
u32_box_t     u32_client_box(const u32_window_t *w);  /* on the screen */
int           u32_shown(const u32_window_t *w);       /* visible, and all its parents too */
/* The parts of a window (client area, or frame included) nothing covers. */
const u32_box_t *u32_visible_region(const u32_window_t *w, int frame, unsigned *count);
uint32_t      u32_layout_stamp(void);                 /* changes when any region may have */
uint64_t      u32_send(win32_hwnd_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, int wide);
uint64_t      u32_def_proc(win32_hwnd_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, int wide);
int           u32_post(win32_hwnd_t hwnd, uint32_t msg, uint64_t wp, int64_t lp);
void          u32_invalidate(u32_window_t *w, const u32_box_t *client_part, int erase);
void          u32_set_focus(win32_hwnd_t hwnd);
win32_hwnd_t  u32_focus(void);
win32_hwnd_t  u32_active(void);
uint32_t      u32_key_state(void);
win32_hwnd_t  u32_create(uint32_t exstyle, const char *cls, uint64_t atom, const char *title, uint32_t style,
                         int x, int y, int w, int h, win32_hwnd_t parent, uint64_t id, uint64_t hinst,
                         uint64_t param, uint64_t raw_title, uint64_t raw_class, int wide);
void          u32_destroy(win32_hwnd_t hwnd);
int           u32_get_message(WIN32_MSG *m, win32_hwnd_t hwnd, uint32_t min_msg, uint32_t max_msg);
uint64_t      u32_dispatch(const WIN32_MSG *m, int wide);
int           u32_translate(const WIN32_MSG *m);
int           u32_dialog_message(win32_hwnd_t dialog, const WIN32_MSG *m, int wide);
void          u32_repost_quit(uint64_t code);
uint64_t      u32_show(win32_hwnd_t hwnd, int cmd);
uint64_t      u32_begin_paint(const uint64_t *args);   /* BeginPaint(hwnd, ps) */
uint64_t      u32_end_paint(const uint64_t *args);
#define U32_KS_SHIFT 0x1U
#define U32_KS_CAPS  0x2U
#define U32_KS_CTRL  0x4U
#define U32_KS_ALT   0x8U

/* --- gdi32_draw.c --- */
win32_hdc_t gdi_window_dc(win32_hwnd_t hwnd, const u32_box_t *clip);
void        gdi_free_dc(win32_hdc_t hdc);
void        gdi_reset(void);
uint32_t    gdi_sys_color(unsigned index);            /* COLORREF */
uint64_t    gdi_sys_brush(unsigned index);
int         gdi_open(win32_hdc_t hdc, gfx_t *g);
void        gfx_fill(const gfx_t *g, int x0, int y0, int x1, int y1, uint32_t abgr);
void        gfx_frame(const gfx_t *g, int x0, int y0, int x1, int y1, uint32_t abgr);
/* Text with its top left at x, y, kept inside clip (DC coordinates) if given. */
void        gfx_text(const gfx_t *g, int x, int y, const u32_box_t *clip, const char *utf8, uint32_t fg);
void        gdi_measure(const char *utf8, int caret, int *w, int *h, int *ascent, int *caret_x);
int         gdi_fill_with_brush(const gfx_t *g, int x0, int y0, int x1, int y1, uint64_t brush, int sys_ok);
uint32_t    gdi_text_color(win32_hdc_t hdc);
uint32_t    gdi_abgr(uint32_t colorref);
void        gdi_transparent(win32_hdc_t hdc);         /* text without a background */
void        gdi_set_colors(win32_hdc_t hdc, uint32_t text_ref, uint32_t back_ref);
/* DrawText over UTF-8; returns the height and, with DT_CALCRECT, sets rc. */
int         gdi_draw_text(win32_hdc_t hdc, const char *utf8, WIN32_RECT *rc, uint32_t flags);
#define DT_CENTER_ 0x1U
#define DT_RIGHT_ 0x2U
#define DT_VCENTER_ 0x4U
#define DT_BOTTOM_ 0x8U
#define DT_WORDBREAK_ 0x10U
#define DT_SINGLELINE_ 0x20U
#define DT_NOCLIP_ 0x100U
#define DT_CALCRECT_ 0x400U
#define DT_NOPREFIX_ 0x800U

/* --- user32_controls.c --- */
uint64_t u32_control_proc(u32_window_t *w, uint32_t msg, uint64_t wp, uint64_t lp, int wide);
enum u32_builtin u32_builtin_class(const char *name);
uint64_t u32_message_box(win32_hwnd_t owner, const char *text, const char *title, uint32_t type);
int      u32_is_group_box(const u32_window_t *w);
void     u32_button_click(u32_window_t *w);

/* --- user32_text.c --- */
/* Reads a guest string into UTF-8, whole characters only; count < 0 means up
 * to the terminator. Returns the bytes written before the terminator. */
size_t u32_text_in(uint64_t src, int wide, int64_t count, char *dst, size_t cap);
/* Writes UTF-8 to a guest buffer of cap units, terminated. Returns the units
 * before the terminator. */
size_t u32_text_out(uint64_t dst, int wide, size_t cap, const char *utf8);
size_t u32_text_units(const char *utf8, int wide);
size_t u32_utf8_next(const char *s);                  /* bytes in the character at s; 0 at the end */
int64_t u32_format(char *dst, size_t cap, uint64_t fmt, int wide, const uint64_t *args, size_t nargs);

#endif
