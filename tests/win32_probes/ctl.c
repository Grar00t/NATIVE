/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * Window probe: a window with a button and an edit field, a bitmap drawn off
 * screen and copied into the window, and a timer that closes it. Every step is
 * read back; the exit code is the number of the first step that failed. */
#include "probe_win32.h"

#define BUTTON_ID 7
#define TICKS 3
#define RED 0x000000FFUL
#define BLUE 0x00FF0000UL

static int g_clicks, g_ticks, g_failed;

static void step(int number, int ok)
{
    if (!ok && g_failed == 0) g_failed = number;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static LRESULT proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_COMMAND && (w & 0xFFFF) == BUTTON_ID) { ++g_clicks; return 0; }
    if (m == WM_TIMER && ++g_ticks == TICKS) { KillTimer(h, w); DestroyWindow(h); return 0; }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

static void draw_off_screen(HWND h)
{
    const RECT all = {0, 0, 16, 16}, corner = {4, 4, 8, 8};
    HDC dc = GetDC(h), mem = CreateCompatibleDC(dc);
    void *bitmap = CreateCompatibleBitmap(dc, 16, 16), *old = SelectObject(mem, bitmap);
    HBRUSH red = CreateSolidBrush(RED), blue = CreateSolidBrush(BLUE);
    FillRect(mem, &all, red);
    FillRect(mem, &corner, blue);
    step(6, GetPixel(mem, 0, 0) == RED && GetPixel(mem, 5, 5) == BLUE);
    step(7, BitBlt(dc, 100, 100, 16, 16, mem, 0, 0, SRCCOPY));
    step(8, GetPixel(dc, 100, 100) == RED && GetPixel(dc, 105, 105) == BLUE);
    step(9, GetPixel(dc, 99, 100) != RED && GetPixel(dc, 116, 100) != RED);
    SelectObject(mem, old);
    step(10, DeleteObject(bitmap) && DeleteObject(red) && DeleteObject(blue) && DeleteDC(mem));
    ReleaseDC(h, dc);
}

int WinMain(HINSTANCE i, HINSTANCE p, LPSTR c, int s)
{
    WNDCLASSA wc = {0};
    MSG msg;
    RECT r;
    char text[32];
    (void)p; (void)c;
    wc.lpfnWndProc = proc;
    wc.hInstance = i;
    wc.lpszClassName = "probe-ctl";
    step(1, RegisterClassA(&wc) != 0);
    HWND h = CreateWindowExA(0, "probe-ctl", "Controls", WS_OVERLAPPEDWINDOW, 20, 20, 320, 240, NULL, NULL, i, NULL);
    HWND button = CreateWindowExA(0, "BUTTON", "Go", WS_CHILD | WS_VISIBLE, 10, 10, 80, 28, h, (void *)BUTTON_ID, i, NULL);
    HWND edit = CreateWindowExA(0, "EDIT", "before", WS_CHILD | WS_VISIBLE, 10, 50, 120, 28, h, NULL, i, NULL);
    step(2, h != NULL && button != NULL && edit != NULL);
    ShowWindow(h, s);
    UpdateWindow(h);
    step(3, GetClientRect(h, &r) && r.left == 0 && r.top == 0 && r.right > 200 && r.right < 321 && r.bottom < 240);
    SendMessageA(button, BM_CLICK, 0, 0);
    SendMessageA(button, BM_CLICK, 0, 0);
    step(4, g_clicks == 2);
    step(5, SetWindowTextA(edit, "after") && GetWindowTextA(edit, text, (int)sizeof text) == 5 && same(text, "after"));
    draw_off_screen(h);
    step(11, SetTimer(h, 1, 20, NULL) != 0);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    step(12, g_ticks == TICKS && !IsWindow(h) && !IsWindow(button));
    printf("CTL_PROBE=%s step=%d\n", g_failed ? "FAIL" : "PASS", g_failed);
    return g_failed;
}
