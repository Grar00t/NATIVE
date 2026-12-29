/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host test of user32, gdi32 and the added C library calls: windows,
 * controls, the message box, timers and drawing, driven by scripted mouse and
 * keyboard events and checked in a framebuffer and in what the guest is told. */
#include <stdio.h>
#include <string.h>

#include "user32_internal.h"

#define W 640
#define H 480
#define DESK 0xFF123456U
#define CHECK(...) do { if (!(__VA_ARGS__)) { fprintf(stderr, "USER32_TEST=FAIL line=%d\n", __LINE__); return 1; } } while (0)
#define P(...) ((uint64_t)(uintptr_t)(__VA_ARGS__))
#define MS __attribute__((ms_abi))

static uint32_t fb[W * H];
static char text_seen[8192];
static uint64_t clock_ms = 1000U;

static void h_log(void *c, const char *s) { (void)c; (void)s; }
static void h_fill(void *c, int x, int y, int w, int h, uint32_t abgr)
{
    (void)c;
    for (int j = y; j < y + h; ++j) for (int i = x; i < x + w; ++i) {
        if (i < 0 || j < 0 || i >= W || j >= H) { fprintf(stderr, "drawn outside the screen\n"); __builtin_trap(); }
        fb[j * W + i] = abgr;
    }
}
static uint32_t swap(uint32_t p) { return (p & 0xFF00FF00U) | ((p >> 16) & 0xFFU) | ((p & 0xFFU) << 16); }
static void h_blit(void *c, int x, int y, int w, int h, const uint32_t *s, int sx, int sy, int stride, int bgra)
{
    (void)c;
    for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i)
        fb[(y + j) * W + x + i] = (bgra ? swap(s[(sy + j) * stride + sx + i]) : s[(sy + j) * stride + sx + i]) | 0xFF000000U;
}
static int h_text(void *c, int x, int y, int cx, int cy, int cw, int ch, const char *s, uint32_t fg, uint32_t bg, int opaque)
{
    (void)c; (void)x; (void)y; (void)cx; (void)cy; (void)cw; (void)ch; (void)fg; (void)bg; (void)opaque;
    if (strlen(text_seen) + strlen(s) + 2U < sizeof text_seen) { strcat(text_seen, s); strcat(text_seen, "\n"); }
    return 0;
}
static int h_w(void *c) { (void)c; return W; }
static int h_h(void *c) { (void)c; return H; }
static uint64_t h_tick(void *c) { (void)c; return clock_ms; }
static uint64_t h_unix(void *c) { (void)c; return 1797905700250ULL; }     /* 2026-12-22 02:15:00.250 UTC */
static void h_sleep(void *c, uint32_t ms) { (void)c; clock_ms += ms; }
static int h_zone(void *c) { (void)c; return 180; }
static void h_restore(void *c, int x, int y, int w, int h)
{
    (void)c;
    for (int j = y < 0 ? 0 : y; j < y + h && j < H; ++j) for (int i = x < 0 ? 0 : x; i < x + w && i < W; ++i) fb[j * W + i] = DESK;
}
static void h_read(void *c, int x, int y, int w, uint32_t *out) { (void)c; for (int i = 0; i < w; ++i) out[i] = swap(fb[y * W + x + i]); }

static struct { uint32_t msg; uint64_t wp; int64_t lp; } script[64];
static unsigned script_n, script_at;
static void put(uint32_t m, uint64_t wp, int64_t lp) { script[script_n].msg = m; script[script_n].wp = wp; script[script_n++].lp = lp; }
static int64_t at(int x, int y) { return (int64_t)(((uint32_t)(uint16_t)y << 16) | (uint16_t)x); }
static void click(int x, int y) { put(0x201U, 1U, at(x, y)); put(0x202U, 0U, at(x, y)); }
static void key(unsigned vk) { put(0x100U, vk, 1); put(0x101U, vk, 1); }
static int h_poll(void *c, uint32_t *m, uint64_t *wp, int64_t *lp)
{
    (void)c;
    if (script_at == script_n) { script_at = script_n = 0U; return 0; }
    *m = script[script_at].msg; *wp = script[script_at].wp; *lp = script[script_at++].lp;
    return 1;
}
static unsigned idle_key;   /* pressed once everything is painted */
static int h_wait(void *c)
{
    (void)c;
    if (script_at == script_n && idle_key != 0U) { key(idle_key); idle_key = 0U; }
    return script_at < script_n;
}
static int h_wait_for(void *c, uint32_t ms) { (void)c; if (script_at == script_n) clock_ms += ms; return 1; }
static char con[4096];
static size_t con_n;
static void h_con(void *c, int e, const char *d, size_t n) { (void)c; (void)e; for (size_t i = 0; i < n && con_n + 1 < sizeof con; ++i) con[con_n++] = d[i]; con[con_n] = 0; }

static const win32_platform_hooks_t hooks = {
    .log_text = h_log, .console_write = h_con, .fb_fill_rect = h_fill, .fb_blit_pixels = h_blit, .fb_text_out = h_text, .fb_width = h_w,
    .fb_height = h_h, .poll_input = h_poll, .tick_ms = h_tick, .unix_ms = h_unix, .sleep_ms = h_sleep, .wait_input = h_wait,
    .fb_restore = h_restore, .fb_read_row = h_read, .wait_input_for = h_wait_for, .zone_minutes = h_zone,
};

static uint64_t api_args(const char *name, const uint64_t *a)
{
    const win32_export_entry_t *(*const tables[])(size_t *) = { win32_user32_exports, win32_user32_text_exports, win32_gdi32_exports,
                                                               win32_msvcrt_exports, win32_more_exports };
    for (size_t t = 0; t < sizeof tables / sizeof tables[0]; ++t) {
        size_t n = 0U;
        const win32_export_entry_t *e = tables[t](&n);
        for (size_t i = 0U; i < n; ++i) if (strcmp(e[i].proc_name, name) == 0) return e[i].fn(a);
    }
    fprintf(stderr, "no %s\n", name);
    __builtin_trap();
}
#define API(name, ...) api_args(name, (uint64_t[WIN32_MAX_TRAMP_ARGS]){ __VA_ARGS__ })

/* What the guest window saw. */
static unsigned seen_command, seen_close, seen_size, seen_timer, seen_char, seen_key, seen_dbl;
static uint64_t last_command, last_size;
static int close_allowed = 1;
MS static uint64_t proc(uint64_t h, uint64_t m, uint64_t wp, uint64_t lp)
{
    switch (m) {
    case 0x111U: ++seen_command; last_command = wp; return 0U;
    case 0x05U: ++seen_size; last_size = lp; return 0U;
    case 0x113U: ++seen_timer; return 0U;
    case 0x102U: seen_char = (unsigned)wp; return 0U;
    case 0x100U: seen_key = (unsigned)wp; return 0U;
    case 0x203U: ++seen_dbl; return 0U;
    case 0x10U: ++seen_close; if (!close_allowed) return 0U; break;
    case 0x02U: (void)API("PostQuitMessage", 5U); return 0U;
    default: break;
    }
    return API("DefWindowProcW", h, m, wp, lp);
}

static void pump(void)
{
    WIN32_MSG m;
    while (API("PeekMessageW", P(&m), 0U, 0U, 0U, 1U) != 0U) {
        if (m.message == 0x12U) { (void)API("PostQuitMessage", m.wParam); break; }
        (void)API("TranslateMessage", P(&m));
        (void)API("DispatchMessageW", P(&m));
    }
}
static uint32_t px(int x, int y) { return fb[y * W + x]; }

static int test_format(void)
{
    char a[256];
    uint16_t w[64];
    CHECK(API("wsprintfA", P(a), P("%d|%5d|%-4d|%04X|%s|%c|%%|%lu|%I64d"), (uint64_t)-3, 42U, 7U, 0xABU, P("text"), 'z', 9U, 1ULL << 40) == 43U);
    CHECK(strcmp(a, "-3|   42|7   |00AB|text|z|%|9|1099511627776") == 0);
    CHECK(API("wsprintfW", P(w), P(u"\u0646%s-%d"), P(u"\u0635"), 5U) == 4U);
    CHECK(w[0] == 0x646U && w[1] == 0x635U && w[2] == '-' && w[3] == '5' && w[4] == 0U);
    CHECK(API("sprintf", P(a), P("[%5d][%-5d][%05d][%+d][%.3d][%#x][%8.3s][%ls]"), 42U, 42U, (uint64_t)-42, 42U, 7U, 255U, P("abcdef"), P(u"\u0646"), 0U) > 0U);
    CHECK(strcmp(a, "[   42][42   ][-0042][+42][007][0xff][     abc][\xd9\x86]") == 0);
    const double v[] = { 2.5, 1.0 / 3, 1e22, 123456.789 };
    uint64_t b[4];
    memcpy(b, v, sizeof b);
    (void)API("sprintf", P(a), P("%.0f %.3f %g %e %10.2f|%-9.1f|"), b[0], b[1], b[2], b[3], b[3], b[0]);
    CHECK(strcmp(a, "3 0.333 1e+022 1.234568e+005  123456.79|2.5      |") == 0);
    return 0;
}

static int test_crt(void)
{
    char a[64] = "abc", d[64];
    CHECK(API("strcat", P(a), P("DEF")) == P(a) && strcmp(a, "abcDEF") == 0);
    CHECK((int)API("_stricmp", P("AbC"), P("aBc")) == 0 && (int)API("_stricmp", P("a"), P("b")) < 0 && (int)API("_strnicmp", P("abX"), P("ABy"), 2U) == 0);
    memset(d, 'x', sizeof d);
    CHECK(API("strncpy", P(d), P("hi"), 5U) == P(d) && memcmp(d, "hi\0\0\0x", 6U) == 0);
    CHECK(API("_itoa", (uint64_t)-255, P(d), 10U) == P(d) && strcmp(d, "-255") == 0);
    CHECK(API("_itoa", 255U, P(d), 2U) == P(d) && strcmp(d, "11111111") == 0);
    int64_t t = (int64_t)API("_time64", 0U);
    CHECK(t == 1797905700LL);
    const int32_t *tm = (const int32_t *)(uintptr_t)API("_localtime64", P(&t));
    CHECK(tm != NULL && tm[5] == 126 && tm[4] == 11 && tm[3] == 22 && tm[2] == 5 && tm[1] == 15 && tm[6] == 2 && tm[7] == 355);
    int32_t copy[9];
    memcpy(copy, tm, sizeof copy);
    CHECK((int64_t)API("_mktime64", P(copy)) == t);
    CHECK(API("strftime", P(d), sizeof d, P("%Y-%m-%d %H:%M:%S %a %b %j %p"), P(copy)) != 0U && strcmp(d, "2026-12-22 05:15:00 Tue Dec 356 AM") == 0);
    CHECK(API("strftime", P(d), 4U, P("%Y-%m"), P(copy)) == 0U);
    /* Every day from 1970 to 2100 splits and joins back. */
    for (int64_t day = 0; day < 47482; ++day) {
        int64_t s = day * 86400 + 3600 * 5;
        const int32_t *q = (const int32_t *)(uintptr_t)API("_gmtime64", P(&s));
        memcpy(copy, q, sizeof copy);
        copy[2] += 3;                                        /* the zone is UTC+3 */
        CHECK((int64_t)API("_mktime64", P(copy)) == s);
    }
    uint16_t st[8];
    (void)API("GetLocalTime", P(st));
    CHECK(st[0] == 2026U && st[1] == 12U && st[2] == 2U && st[3] == 22U && st[4] == 5U && st[5] == 15U && st[7] == 250U);
    CHECK((int32_t)API("MulDiv", 7U, 3U, 2U) == 11 && (int32_t)API("MulDiv", (uint64_t)-7, 3U, 2U) == -11 && (int32_t)API("MulDiv", 1U, 1U, 0U) == -1);
    return 0;
}

static int test_windows(void)
{
    WIN32_WNDCLASSA wc;
    WIN32_RECT r;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = P(proc);
    wc.lpszClassName = (const char *)u"Test";
    wc.hbrBackground = 6U;                                   /* COLOR_WINDOW + 1 */
    wc.style = 8U;                                           /* CS_DBLCLKS */
    wc.cbWndExtra = 8;
    CHECK(API("RegisterClassW", P(&wc)) != 0U);
    CHECK(API("RegisterClassA", P(&(WIN32_WNDCLASSA){ .lpfnWndProc = 1U, .lpszClassName = "button" })) == 0U);
    const uint64_t h = API("CreateWindowExW", 0U, P(u"Test"), P(u"\u0646\u0627\u0641\u0630\u0629"), 0x00CF0000U, 50U, 40U, 300U, 200U, 0U, 0U, 0U, 0U);
    CHECK(h != 0U && !API("IsWindowVisible", h));
    CHECK(seen_size == 0U);
    (void)API("ShowWindow", h, 10U);
    (void)API("UpdateWindow", h);
    CHECK(API("GetClientRect", h, P(&r)) && r.right == 298 && r.bottom == 168);
    CHECK(seen_size == 1U && last_size == (uint64_t)at(298, 168));
    CHECK(strstr(text_seen, "\xd9\x86\xd8\xa7\xd9\x81\xd8\xb0\xd8\xa9") != NULL);           /* the Arabic title */
    CHECK(px(49, 100) == DESK && px(50, 100) != DESK && px(60, 100) == 0xFFFFFFFFU && px(350, 100) == DESK);
    CHECK(API("GetForegroundWindow", 0U) == h && API("GetFocus", 0U) == h);
    char name[64];
    CHECK(API("GetWindowTextA", h, P(name), sizeof name) == 10U && API("GetWindowTextLengthW", h) == 5U);
    CHECK(API("SetWindowTextA", h, P("plain")) && API("GetWindowTextW", h, P(name), 32U) == 5U && ((uint16_t *)name)[4] == 'n');
    CHECK(API("SetWindowLongPtrW", h, (uint64_t)-21, 77U) == 0U && API("GetWindowLongPtrW", h, (uint64_t)-21) == 77U);
    CHECK(API("SetWindowLongPtrW", h, 0U, 1ULL << 40) == 0U && API("GetWindowLongPtrW", h, 0U) == 1ULL << 40);
    CHECK(API("GetWindowLongPtrW", h, 1U) == 0U && win32_get_last_error(win32_runtime_active()) == 1413U);

    /* Keys reach the window as messages and, translated, as characters. */
    key('Q');
    pump();
    CHECK(seen_key == 'Q' && seen_char == 'q');
    put(0x100U, 0x25U, 1);
    pump();
    CHECK((API("GetAsyncKeyState", 0x25U) & 0x8000U) != 0U && (API("GetKeyState", 0x25U) & 0x8000U) != 0U);
    put(0x101U, 0x25U, 1);
    pump();
    CHECK((API("GetAsyncKeyState", 0x25U) & 0x8000U) == 0U);
    click(100, 150);
    click(101, 150);
    pump();
    CHECK(seen_dbl == 1U);

    /* The title bar drags; the desktop comes back where the window was. */
    put(0x201U, 1U, at(100, 50));
    pump();
    put(0x200U, 1U, at(180, 110));
    pump();
    put(0x202U, 0U, at(200, 120));
    pump();
    CHECK(API("GetWindowRect", h, P(&r)) && r.left == 150 && r.top == 110 && r.right == 450 && r.bottom == 310);
    CHECK(px(60, 60) == DESK && px(149, 200) == DESK && px(160, 200) == 0xFFFFFFFFU);

    /* Maximize and back with its button. */
    click(450 - 1 - 60, 125);
    pump();
    CHECK(API("IsZoomed", h) && API("GetWindowRect", h, P(&r)) && r.left == 0 && r.right == W && r.bottom == H);
    click(W - 1 - 60, 15);
    pump();
    CHECK(!API("IsZoomed", h) && API("GetWindowRect", h, P(&r)) && r.left == 150 && r.right == 450);
    CHECK(px(10, 10) == DESK);

    /* A window on top is never drawn over by one below. */
    const uint64_t top = API("CreateWindowExA", 0U, P("Test"), P("top"), 0x90000000U, 200U, 180U, 60U, 40U, 0U, 0U, 0U, 0U);   /* WS_POPUP */
    CHECK(top != 0U);
    pump();
    const uint64_t dc = API("GetDC", h);
    const uint64_t red = API("CreateSolidBrush", 0x0000FFU);
    CHECK(API("FillRect", dc, P(&(WIN32_RECT){ 0, 0, 298, 168 }), red) != 0U);
    CHECK(px(199, 200) == 0xFF0000FFU && px(200, 180) == 0xFFFFFFFFU && px(259, 219) == 0xFFFFFFFFU && px(260, 200) == 0xFF0000FFU);
    CHECK(px(150, 200) != 0xFF0000FFU && px(200, 111) != 0xFF0000FFU);                      /* nor the frame */
    (void)API("ReleaseDC", h, dc);
    CHECK(API("SetPixel", dc, 1U, 1U, 0U) == 0xFFFFFFFFU);                                 /* a released DC is dead */
    CHECK(API("DestroyWindow", top) && !API("IsWindow", top));
    WIN32_MSG quit;
    CHECK(API("PeekMessageA", P(&quit), 0U, 0x12U, 0x12U, 1U) == 1U && quit.wParam == 5U);   /* WM_DESTROY posted it */
    pump();
    CHECK(px(210, 200) == 0xFFFFFFFFU);                                                   /* repainted below it */

    /* InvalidateRect paints and erases only the part asked for. */
    const uint64_t dc2 = API("GetDC", h);
    (void)API("FillRect", dc2, P(&(WIN32_RECT){ 0, 0, 298, 168 }), red);
    (void)API("ReleaseDC", h, dc2);
    (void)API("InvalidateRect", h, P(&(WIN32_RECT){ 10, 10, 20, 20 }), 1U);
    pump();
    CHECK(px(151 + 10, 141 + 10) == 0xFFFFFFFFU && px(151 + 9, 141 + 10) == 0xFF0000FFU && px(151 + 20, 141 + 10) == 0xFF0000FFU);
    (void)API("DeleteObject", red);

    /* Timers. */
    CHECK(API("SetTimer", h, 3U, 50U, 0U) == 3U);
    WIN32_MSG m;
    for (int i = 0; i < 3; ++i) { CHECK(API("GetMessageW", P(&m), 0U, 0U, 0U) == 1U && m.message == 0x113U && m.wParam == 3U); (void)API("DispatchMessageW", P(&m)); }
    CHECK(seen_timer == 3U && API("KillTimer", h, 3U) && !API("KillTimer", h, 3U));

    /* The close button asks the window; refusing keeps it. */
    close_allowed = 0;
    click(450 - 1 - 20, 125);
    pump();
    CHECK(seen_close == 1U && API("IsWindow", h));
    close_allowed = 1;
    put(0x104U, 0x73U, 1);                                   /* Alt+F4 */
    pump();
    CHECK(seen_close == 2U && !API("IsWindow", h));
    CHECK(px(200, 200) == DESK);
    CHECK(API("GetMessageW", P(&m), 0U, 0U, 0U) == 0U && m.wParam == 5U);
    return 0;
}

static int test_controls(void)
{
    char t[128];
    const uint64_t h = API("CreateWindowExA", 0U, P("Test"), P("form"), 0x90000000U, 0U, 0U, 400U, 300U, 0U, 0U, 0U, 0U);
    CHECK(h != 0U);
    CHECK(API("CreateWindowExA", 0U, P("BUTTON"), P("x"), 0x50000000U, 0U, 0U, 9U, 9U, 0U, 1U, 0U, 0U) == 0U);     /* a child needs a parent */
    const uint64_t push = API("CreateWindowExA", 0U, P("BUTTON"), P("&Go"), 0x50010000U, 10U, 10U, 80U, 30U, h, 1U, 0U, 0U);
    const uint64_t check = API("CreateWindowExA", 0U, P("button"), P("check"), 0x50010003U, 10U, 50U, 80U, 20U, h, 2U, 0U, 0U);
    const uint64_t r1 = API("CreateWindowExA", 0U, P("BUTTON"), P("one"), 0x50030009U, 10U, 80U, 80U, 20U, h, 3U, 0U, 0U);
    const uint64_t r2 = API("CreateWindowExA", 0U, P("BUTTON"), P("two"), 0x50000009U, 10U, 110U, 80U, 20U, h, 4U, 0U, 0U);
    const uint64_t edit = API("CreateWindowExA", 0U, P("EDIT"), P("abc"), 0x50810000U, 120U, 10U, 200U, 30U, h, 5U, 0U, 0U);
    const uint64_t multi = API("CreateWindowExA", 0U, P("EDIT"), P(""), 0x50810004U, 120U, 50U, 200U, 90U, h, 6U, 0U, 0U);
    const uint64_t list = API("CreateWindowExA", 0U, P("LISTBOX"), 0U, 0x50810003U, 120U, 150U, 200U, 90U, h, 7U, 0U, 0U);
    CHECK(push && check && r1 && r2 && edit && multi && list);
    CHECK(API("GetDlgItem", h, 5U) == edit && API("GetParent", edit) == h && API("IsChild", h, edit));
    pump();

    seen_command = 0U;
    click(20, 20);
    pump();
    CHECK(seen_command == 1U && last_command == 1U && API("GetFocus", 0U) == push);
    put(0x201U, 1U, at(20, 20));                             /* let go outside: no click */
    put(0x202U, 0U, at(300, 280));
    pump();
    CHECK(seen_command == 1U);
    (void)API("EnableWindow", push, 0U);
    click(20, 20);
    pump();
    CHECK(seen_command == 1U);
    (void)API("EnableWindow", push, 1U);
    click(20, 60);
    click(20, 90);
    pump();
    CHECK(API("IsDlgButtonChecked", h, 2U) == 1U && API("IsDlgButtonChecked", h, 3U) == 1U);
    click(20, 120);
    pump();
    CHECK(API("IsDlgButtonChecked", h, 3U) == 0U && API("IsDlgButtonChecked", h, 4U) == 1U && API("IsDlgButtonChecked", h, 2U) == 1U);

    /* EDIT: typing at the click, moving, erasing, selecting, copying. */
    (void)API("SetFocus", edit);
    key(0x23U);                                              /* End */
    key('D'); key('E');
    pump();
    CHECK(API("GetWindowTextA", edit, P(t), sizeof t) == 5U && strcmp(t, "abcde") == 0 && (last_command >> 16) == 0x300U);
    key(0x24U); key(0x2EU); key(0x27U); key(0x08U);          /* Home, Delete, Right, Backspace */
    pump();
    CHECK(API("GetWindowTextA", edit, P(t), sizeof t) == 3U && strcmp(t, "cde") == 0);
    (void)API("SendMessageA", edit, 0xB1U, 0U, 2U);          /* EM_SETSEL */
    (void)API("SendMessageA", edit, 0x301U, 0U, 0U);         /* WM_COPY */
    (void)API("SendMessageA", edit, 0xB1U, 3U, 3U);
    (void)API("SendMessageA", edit, 0x302U, 0U, 0U);         /* WM_PASTE */
    CHECK(API("GetWindowTextA", edit, P(t), sizeof t) == 5U && strcmp(t, "cdecd") == 0);
    (void)API("SendMessageA", edit, 0xC5U, 6U, 0U);          /* EM_LIMITTEXT */
    (void)API("SendMessageA", edit, 0xC2U, 0U, P("12345"));  /* EM_REPLACESEL */
    CHECK(API("GetWindowTextA", edit, P(t), sizeof t) == 6U && strcmp(t, "cdecd1") == 0);
    (void)API("SetWindowTextW", edit, P(u"\u0646\u0635"));
    CHECK(API("GetWindowTextLengthW", edit) == 2U && API("GetWindowTextA", edit, P(t), 4U) == 2U && strcmp(t, "\xd9\x86") == 0);  /* never half a letter */
    CHECK(API("SetDlgItemInt", h, 5U, (uint64_t)-12, 1U));
    int32_t ok = 0;
    CHECK((int32_t)API("GetDlgItemInt", h, 5U, P(&ok), 1U) == -12 && ok == 1);

    (void)API("SetFocus", multi);
    key('A'); key(0x0DU); key('B'); key('C'); key(0x26U); key('X');   /* a Enter bc Up x */
    pump();
    CHECK(API("GetWindowTextA", multi, P(t), sizeof t) == 6U && strcmp(t, "ax\r\nbc") == 0);
    CHECK(API("SendMessageA", multi, 0xBAU, 0U, 0U) == 2U);
    /* The clipboard holds 4095 bytes and never half a letter; an EDIT holds what its buffer does. */
    static char big[40001];
    for (size_t i = 0U; i + 1U < sizeof big; i += 2U) memcpy(big + i, "\xd9\x86", 2U);
    CHECK(API("SetWindowTextA", multi, P(big)) && API("GetWindowTextLengthA", multi) == 32766U);
    (void)API("SendMessageA", multi, 0xB1U, 0U, (uint64_t)-1);
    (void)API("SendMessageA", multi, 0x301U, 0U, 0U);
    (void)API("SetWindowTextA", multi, P(""));
    (void)API("SendMessageA", multi, 0x302U, 0U, 0U);
    CHECK(API("GetWindowTextLengthA", multi) == 4094U && API("GetWindowTextLengthW", multi) == 2047U);

    CHECK(API("SendMessageA", list, 0x180U, 0U, P("pear")) == 0U && API("SendMessageW", list, 0x180U, 0U, P(u"apple")) == 0U &&
          API("SendMessageA", list, 0x180U, 0U, P("zoo")) == 2U);                           /* LBS_SORT */
    (void)API("SetFocus", list);
    seen_command = 0U;
    key(0x28U); key(0x28U);
    pump();
    CHECK(API("SendMessageA", list, 0x188U, 0U, 0U) == 1U && seen_command == 2U && last_command == (1U << 16 | 7U));
    CHECK(API("SendMessageA", list, 0x189U, 1U, P(t)) == 4U && strcmp(t, "pear") == 0);
    CHECK(API("SendMessageA", list, 0x182U, 0U, 0U) == 2U && API("SendMessageA", list, 0x188U, 0U, 0U) == 0U);
    CHECK((int64_t)API("SendMessageA", list, 0x182U, 9U, 0U) == -1);

    /* Tab walks the controls that take it. */
    (void)API("SetFocus", push);
    WIN32_MSG m = { .hwnd = push, .message = 0x100U, .wParam = 9U };
    CHECK(API("IsDialogMessageA", h, P(&m)) && API("GetFocus", 0U) == check);
    CHECK(API("DestroyWindow", h) && !API("IsWindow", edit) && API("GetFocus", 0U) == 0U);
    WIN32_MSG q;
    CHECK(API("GetMessageA", P(&q), 0U, 0U, 0U) == 0U);

    /* The next control in a used slot starts empty. */
    const uint64_t h2 = API("CreateWindowExA", 0U, P("Test"), P("again"), 0x90000000U, 0U, 0U, 400U, 300U, 0U, 0U, 0U, 0U);
    for (int i = 0; i < 9; ++i) {
        const uint64_t e = API("CreateWindowExA", 0U, P("EDIT"), 0U, 0x50000004U, 0U, 0U, 50U, 20U, h2, 5U, 0U, 0U);
        CHECK(e != 0U && API("GetWindowTextLengthA", e) == 0U && API("SetWindowTextA", e, P("left over")));
    }
    CHECK(API("DestroyWindow", h2));
    (void)API("GetMessageA", P(&q), 0U, 0U, 0U);
    return 0;
}

static int test_message_box(void)
{
    const uint64_t h = API("CreateWindowExA", 0U, P("Test"), P("owner"), 0x90000000U, 0U, 0U, W, H, 0U, 0U, 0U, 0U);
    pump();
    text_seen[0] = '\0';
    idle_key = 0x0DU;
    CHECK(API("MessageBoxW", h, P(u"Save?"), P(u"Title"), 0x3U) == 6U);                     /* Yes is the default */
    CHECK(strstr(text_seen, "Save?") && strstr(text_seen, "Title") && strstr(text_seen, "Cancel"));
    CHECK(API("IsWindowEnabled", h) && API("GetForegroundWindow", 0U) == h);
    key(0x09U); key(0x0DU);                                  /* Tab, Enter: No */
    CHECK(API("MessageBoxA", h, P("Save?"), P("Title"), 0x3U) == 7U);
    key(0x1BU);
    CHECK(API("MessageBoxA", h, P("Save?"), P("Title"), 0x3U) == 2U);
    key(0x0DU);
    CHECK(API("MessageBoxA", h, P("Save?"), P("Title"), 0x101U) == 2U);                     /* MB_DEFBUTTON2 */
    key(0x1BU);
    CHECK(API("MessageBoxA", h, P("Done"), 0U, 0U) == 1U);                                  /* only OK: Escape is OK */
    seen_command = 0U;
    click(5, 5);                                             /* the owner is asleep while it is open */
    key(0x0DU);
    CHECK(API("MessageBoxA", h, P("x"), P("y"), 0U) == 1U);
    CHECK(API("MessageBoxA", h, P("x"), P("y"), 9U) == 0U);  /* no such set of buttons */
    WIN32_MSG q;
    CHECK(API("DestroyWindow", h));
    (void)API("GetMessageA", P(&q), 0U, 0U, 0U);
    return 0;
}

static int test_drawing(void)
{
    const uint64_t dc = API("CreateCompatibleDC", 0U), bmp = API("CreateCompatibleBitmap", dc, 40U, 40U);
    CHECK(dc && bmp);
    const uint64_t old = API("SelectObject", dc, bmp);
    CHECK(old != 0U);
#define PIX(x, y) ((uint32_t)API("GetPixel", dc, (uint64_t)(x), (uint64_t)(y)))
    const uint64_t red = API("CreateSolidBrush", 0x0000FFU), pen = API("CreatePen", 0U, 1U, 0x00FF00U);
    CHECK(API("FillRect", dc, P(&(WIN32_RECT){ 0, 0, 40, 40 }), API("GetStockObject", 0U)) && PIX(39, 39) == 0xFFFFFFU && PIX(40, 0) == 0xFFFFFFFFU);
    CHECK(API("SelectObject", dc, red) != 0U && API("SelectObject", dc, pen) != 0U);
    (void)API("Rectangle", dc, 5U, 5U, 15U, 12U);
    CHECK(PIX(5, 5) == 0x00FF00U && PIX(14, 11) == 0x00FF00U && PIX(6, 6) == 0x0000FFU && PIX(15, 11) == 0xFFFFFFU && PIX(14, 12) == 0xFFFFFFU);
    (void)API("Ellipse", dc, 20U, 5U, 35U, 20U);
    CHECK(PIX(27, 5) == 0x00FF00U && PIX(27, 19) == 0x00FF00U && PIX(20, 12) == 0x00FF00U && PIX(34, 12) == 0x00FF00U);
    CHECK(PIX(27, 12) == 0x0000FFU && PIX(20, 5) == 0xFFFFFFU && PIX(34, 19) == 0xFFFFFFU);
    for (int y = 5; y < 20; ++y) for (int x = 20; x < 35; ++x) CHECK(PIX(x, y) == PIX(54 - x, y) && PIX(x, y) == PIX(x, 24 - y));
    (void)API("MoveToEx", dc, 0U, 25U, 0U);
    (void)API("LineTo", dc, 10U, 35U);
    CHECK(PIX(0, 25) == 0x00FF00U && PIX(5, 30) == 0x00FF00U && PIX(9, 34) == 0x00FF00U && PIX(10, 35) == 0xFFFFFFU);
    WIN32_POINT tri[3] = { { 20, 38 }, { 28, 24 }, { 36, 38 } };
    CHECK(API("Polygon", dc, P(tri), 3U) && PIX(28, 32) == 0x0000FFU && PIX(20, 25) == 0xFFFFFFU && PIX(20, 38) == 0x00FF00U);
    CHECK(API("PatBlt", dc, 0U, 0U, 40U, 40U, 0xFF0062U) && PIX(28, 32) == 0xFFFFFFU);

    /* A bottom-up DIB section: its first word in memory is the lowest row. */
    struct { uint32_t size; int32_t w, h; uint16_t planes, bpp; uint32_t rest[6]; } bi = { 40U, 4, 3, 1U, 32U, { 0 } };
    uint32_t *bits = NULL;
    const uint64_t dib = API("CreateDIBSection", 0U, P(&bi), 0U, P(&bits), 0U, 0U), dc2 = API("CreateCompatibleDC", 0U);
    CHECK(dib && bits);
    for (int i = 0; i < 12; ++i) bits[i] = (uint32_t)(i + 1) << 16;                         /* red in BGRA */
    (void)API("SelectObject", dc2, dib);
    CHECK(API("GetPixel", dc2, 0U, 2U) == 1U && API("GetPixel", dc2, 3U, 0U) == 12U);
    CHECK(API("BitBlt", dc, 1U, 1U, 4U, 3U, dc2, 0U, 0U, 0xCC0020U) && PIX(1, 3) == 1U && PIX(4, 1) == 12U && PIX(5, 1) == 0xFFFFFFU);
    CHECK(API("StretchBlt", dc, 10U, 10U, 8U, 6U, dc2, 0U, 0U, 4U, 3U, 0xCC0020U) && PIX(10, 15) == 1U && PIX(11, 14) == 1U && PIX(17, 10) == 12U);
    CHECK(API("StretchDIBits", dc, 20U, 20U, 4U, 3U, 0U, 0U, 4U, 3U, P(bits), P(&bi), 0U, 0xCC0020U) == 3U && PIX(20, 22) == 1U && PIX(23, 20) == 12U);
    bi.h = -3;
    CHECK(API("StretchDIBits", dc, 20U, 20U, 4U, 3U, 0U, 0U, 4U, 3U, P(bits), P(&bi), 0U, 0xCC0020U) == 3U && PIX(20, 20) == 1U && PIX(23, 22) == 12U);
    CHECK(API("BitBlt", dc, 1U, 1U, 4U, 3U, dc2, 0U, 0U, 0x660046U) && PIX(1, 3) == 0U);    /* XOR with itself */
    CHECK(!API("BitBlt", dc, 1U, 1U, 4U, 3U, dc2, 0U, 0U, 0x550009U));

    /* Within one bitmap, overlapping. */
    for (int x = 0; x < 10; ++x) (void)API("SetPixel", dc, (uint64_t)x, 0U, (uint64_t)x + 1U);
    CHECK(API("BitBlt", dc, 2U, 0U, 8U, 1U, dc, 0U, 0U, 0xCC0020U) && PIX(2, 0) == 1U && PIX(9, 0) == 8U);

    /* Paint handlers make and drop a bitmap each time: the pool must not shrink. */
    const mem_pool_t *pool = win32_runtime_active()->pool;
    (void)API("DeleteObject", API("CreateCompatibleBitmap", dc, 200U, 200U));
    const size_t used = pool->offset;
    for (int i = 0; i < 100; ++i) CHECK(API("DeleteObject", API("CreateCompatibleBitmap", dc, 200U, 200U)));
    CHECK(pool->offset == used);
    CHECK(API("SaveDC", dc) == 1U && API("SetTextColor", dc, 0x123456U) == 0U && API("RestoreDC", dc, (uint64_t)-1) && API("GetTextColor", dc) == 0U);
    int32_t size[2];
    CHECK(API("GetTextExtentPoint32W", dc, P(u"abc"), 3U, P(size)) && size[0] == 24 && size[1] == 16);
    WIN32_RECT rc = { 0, 0, 60, 0 };
    CHECK(API("DrawTextA", dc, P("aa bb cc dd"), (uint64_t)-1, P(&rc), 0x410U) == 32U && rc.bottom == 32);   /* wraps after "aa bb" */
    (void)API("SelectObject", dc, old);
    CHECK(API("DeleteObject", bmp) && API("DeleteDC", dc) && API("DeleteDC", dc2) && !API("DeleteDC", dc));
    return 0;
}

static uint8_t pool_mem[4U << 20] __attribute__((aligned(4096)));
int main(void)
{
    mem_pool_t pool;
    win32_runtime_t rt;
    for (int i = 0; i < W * H; ++i) fb[i] = DESK;
    CHECK(mem_pool_init(&pool, pool_mem, sizeof pool_mem) == ERR_OK);
    CHECK(win32_runtime_init(&rt, &pool, &hooks, "t.exe", "t.exe", 1) == ERR_OK);
    if (test_format() || test_crt() || test_windows() || test_controls() || test_message_box() || test_drawing()) return 1;
    puts("USER32_TEST=PASS");
    return 0;
}
