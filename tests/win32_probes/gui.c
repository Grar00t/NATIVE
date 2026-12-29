/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * GUI probe: RegisterClassA, a GetMessage loop, WM_PAINT with TextOutA. The
 * runner has no input source, so GetMessage ends the loop with WM_QUIT once
 * the window is painted. */
#include "probe_win32.h"

static LRESULT proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        TextOutA(dc, 10, 10, "hello gui", 9);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

int WinMain(HINSTANCE i, HINSTANCE p, LPSTR c, int s)
{
    WNDCLASSA wc = {0};
    MSG msg;
    (void)p; (void)c;
    wc.lpfnWndProc = proc;
    wc.hInstance = i;
    wc.lpszClassName = "probe";
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "probe", "Probe", WS_OVERLAPPEDWINDOW, 10, 10, 300, 200, NULL, NULL, i, NULL);
    ShowWindow(h, s);
    UpdateWindow(h);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}
