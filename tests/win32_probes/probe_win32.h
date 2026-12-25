/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * The Win32 and C runtime declarations the probes use, so they build with
 * clang and lld-link alone: no MinGW or Windows SDK headers or libraries.
 * The import libraries come from the .def files beside this header. */
#ifndef WIN32_PROBE_H
#define WIN32_PROBE_H

#define IMPORT __declspec(dllimport)
#define NULL ((void *)0)
#define CALLBACK
#define WINAPI

typedef unsigned long long size_t;
typedef unsigned long DWORD;
typedef unsigned int UINT;
typedef int BOOL;
typedef unsigned short ATOM;
typedef unsigned long long WPARAM;
typedef long long LPARAM;
typedef long long LRESULT;
typedef void *HANDLE;
typedef void *HWND;
typedef void *HDC;
typedef void *HINSTANCE;
typedef void *HICON;
typedef void *HCURSOR;
typedef void *HBRUSH;
typedef char *LPSTR;
typedef void FILE;
typedef char *va_list;

#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap) __builtin_va_end(ap)

typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);

typedef struct { long left, top, right, bottom; } RECT;
typedef struct { long x, y; } POINT;
typedef struct {
    HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; DWORD time; POINT pt; DWORD lPrivate;
} MSG;
typedef struct {
    UINT style; WNDPROC lpfnWndProc; int cbClsExtra; int cbWndExtra; HINSTANCE hInstance;
    HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground; const char *lpszMenuName;
    const char *lpszClassName;
} WNDCLASSA;
typedef struct {
    UINT cbSize; UINT style; WNDPROC lpfnWndProc; int cbClsExtra; int cbWndExtra;
    HINSTANCE hInstance; HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground;
    const char *lpszMenuName; const char *lpszClassName; HICON hIconSm;
} WNDCLASSEXA;
typedef struct {
    HDC hdc; BOOL fErase; RECT rcPaint; BOOL fRestore; BOOL fIncUpdate; unsigned char rgbReserved[32];
} PAINTSTRUCT;

_Static_assert(sizeof(MSG) == 48, "MSG x64 size");
_Static_assert(sizeof(WNDCLASSA) == 72, "WNDCLASSA x64 size");
_Static_assert(sizeof(WNDCLASSEXA) == 80, "WNDCLASSEXA x64 size");
_Static_assert(sizeof(PAINTSTRUCT) == 72, "PAINTSTRUCT x64 size");

#define INVALID_HANDLE_VALUE ((HANDLE)-1LL)
#define GENERIC_READ 0x80000000UL
#define GENERIC_WRITE 0x40000000UL
#define FILE_APPEND_DATA 4
#define FILE_SHARE_ALL 7
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define OPEN_ALWAYS 4
#define TRUNCATE_EXISTING 5
#define STD_ERROR_HANDLE ((DWORD)-12)
#define WM_DESTROY 0x0002
#define WM_TIMER 0x0113
#define WM_COMMAND 0x0111
#define BM_CLICK 0x00F5
#define WS_CHILD 0x40000000
#define SRCCOPY 0x00CC0020
#define WM_PAINT 0x000F
#define WM_QUIT 0x0012
#define WS_OVERLAPPEDWINDOW 0x00CF0000
#define WS_VISIBLE 0x10000000
#define SW_SHOWDEFAULT 10
#define PM_REMOVE 1
#define IDC_ARROW ((const char *)32512)
#define IDI_APPLICATION ((const char *)32512)

/* msvcrt.dll */
typedef struct { int newmode; } _startupinfo;
IMPORT int __getmainargs(int *argc, char ***argv, char ***envp, int expand, _startupinfo *si);
IMPORT FILE *__iob_func(void);
IMPORT void exit(int code);
IMPORT int printf(const char *fmt, ...);
IMPORT int fprintf(FILE *f, const char *fmt, ...);
IMPORT int vfprintf(FILE *f, const char *fmt, va_list ap);
IMPORT int snprintf(char *buf, size_t n, const char *fmt, ...);
IMPORT int puts(const char *s);
IMPORT int fputs(const char *s, FILE *f);
IMPORT int fputc(int c, FILE *f);
IMPORT size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
IMPORT char *fgets(char *buf, int n, FILE *f);
IMPORT FILE *fopen(const char *name, const char *mode);
IMPORT int fclose(FILE *f);
IMPORT int remove(const char *name);
IMPORT int scanf(const char *fmt, ...);
IMPORT int sscanf(const char *s, const char *fmt, ...);
IMPORT void *malloc(size_t n);
IMPORT void free(void *p);
IMPORT int atoi(const char *s);

#define stdin  ((FILE *)((char *)__iob_func() + 0))
#define stdout ((FILE *)((char *)__iob_func() + 48))
#define stderr ((FILE *)((char *)__iob_func() + 96))

/* kernel32.dll */
IMPORT DWORD GetTickCount(void);
IMPORT HANDLE GetStdHandle(DWORD id);
IMPORT BOOL WriteFile(HANDLE h, const void *buf, DWORD n, DWORD *written, void *overlapped);
IMPORT BOOL ReadFile(HANDLE h, void *buf, DWORD n, DWORD *read, void *overlapped);
IMPORT DWORD GetFileSize(HANDLE h, DWORD *high);
IMPORT HINSTANCE GetModuleHandleA(const char *name);
IMPORT char *GetCommandLineA(void);
IMPORT HANDLE CreateFileA(const char *name, DWORD access, DWORD share, void *security, DWORD creation,
                          DWORD flags, HANDLE template_file);
IMPORT BOOL CloseHandle(HANDLE h);
IMPORT BOOL FlushFileBuffers(HANDLE h);
IMPORT BOOL DeleteFileA(const char *name);
IMPORT DWORD GetLastError(void);

/* user32.dll */
IMPORT ATOM RegisterClassA(const WNDCLASSA *wc);
IMPORT ATOM RegisterClassExA(const WNDCLASSEXA *wc);
IMPORT HWND CreateWindowExA(DWORD ex, const char *cls, const char *title, DWORD style, int x, int y,
                            int w, int h, HWND parent, void *menu, HINSTANCE inst, void *param);
IMPORT BOOL ShowWindow(HWND h, int cmd);
IMPORT BOOL UpdateWindow(HWND h);
IMPORT LRESULT DefWindowProcA(HWND h, UINT m, WPARAM w, LPARAM l);
IMPORT BOOL GetMessageA(MSG *m, HWND h, UINT lo, UINT hi);
IMPORT BOOL PeekMessageA(MSG *m, HWND h, UINT lo, UINT hi, UINT remove);
IMPORT BOOL TranslateMessage(const MSG *m);
IMPORT LRESULT DispatchMessageA(const MSG *m);
IMPORT void PostQuitMessage(int code);
IMPORT HDC BeginPaint(HWND h, PAINTSTRUCT *ps);
IMPORT BOOL EndPaint(HWND h, const PAINTSTRUCT *ps);
IMPORT HCURSOR LoadCursorA(HINSTANCE inst, const char *name);
IMPORT HICON LoadIconA(HINSTANCE inst, const char *name);
IMPORT LRESULT SendMessageA(HWND h, UINT m, WPARAM w, LPARAM l);
IMPORT BOOL SetWindowTextA(HWND h, const char *s);
IMPORT int GetWindowTextA(HWND h, char *buf, int cap);
IMPORT BOOL GetClientRect(HWND h, RECT *r);
IMPORT size_t SetTimer(HWND h, size_t id, UINT ms, void *proc);
IMPORT BOOL KillTimer(HWND h, size_t id);
IMPORT BOOL DestroyWindow(HWND h);
IMPORT BOOL IsWindow(HWND h);
IMPORT HDC GetDC(HWND h);
IMPORT int ReleaseDC(HWND h, HDC dc);
IMPORT int FillRect(HDC dc, const RECT *r, HBRUSH b);

/* gdi32.dll */
IMPORT BOOL TextOutA(HDC dc, int x, int y, const char *s, int n);
IMPORT HDC CreateCompatibleDC(HDC dc);
IMPORT void *CreateCompatibleBitmap(HDC dc, int w, int h);
IMPORT HBRUSH CreateSolidBrush(DWORD color);
IMPORT void *SelectObject(HDC dc, void *object);
IMPORT BOOL DeleteObject(void *object);
IMPORT BOOL DeleteDC(HDC dc);
IMPORT BOOL BitBlt(HDC to, int x, int y, int w, int h, HDC from, int fx, int fy, DWORD rop);
IMPORT DWORD GetPixel(HDC dc, int x, int y);

#endif
