/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 * GUI probe: RegisterClassExA with LoadIconA, a PeekMessage loop, and an exit
 * code carried by WM_QUIT from PostQuitMessage in the paint handler. */
#include "probe_win32.h"

static int g_paints;

static LRESULT proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        TextOutA(dc, 4, 4, "ex", 2);
        EndPaint(h, &ps);
        ++g_paints;
        PostQuitMessage(40 + g_paints);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

int WinMain(HINSTANCE i, HINSTANCE p, LPSTR c, int s)
{
    WNDCLASSEXA wc = {0};
    MSG msg;
    (void)p; (void)c; (void)s;
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.hInstance = i;
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "probe-ex";
    if (wc.hIcon == NULL || RegisterClassExA(&wc) == 0) return 1;
    HWND h = CreateWindowExA(0, "probe-ex", "ProbeEx", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             40, 40, 200, 120, NULL, NULL, i, NULL);
    if (h == NULL) return 2;
    for (;;) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return (int)msg.wParam;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
}
