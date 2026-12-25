/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_WIN32_ABI_H
#define HADEED_WIN32_ABI_H

#include <stddef.h>
#include <stdint.h>

/* Minimal PE32+ / Microsoft x64 ABI primitives (no libc or host Windows header dependency). */
typedef int32_t  win32_bool_t;
typedef uint32_t win32_dword_t;
typedef uint16_t win32_word_t;
typedef uint8_t  win32_byte_t;
typedef int32_t  win32_long_t;
typedef uint32_t win32_ulong_t;
typedef uint32_t win32_uint_t;
typedef int32_t  win32_int_t;
typedef uint16_t win32_atom_t;

typedef uint64_t win32_handle_t;
typedef uint64_t win32_hwnd_t;
typedef uint64_t win32_hdc_t;
typedef uint64_t win32_hinstance_t;
typedef uint64_t win32_hmodule_t;
typedef uint64_t win32_hgdiobj_t;
typedef uint64_t win32_hbrush_t;
typedef uint64_t win32_hicon_t;
typedef uint64_t win32_hcursor_t;
typedef uint32_t win32_colorref_t;

typedef const char *win32_lpcstr_t;
typedef char       *win32_lpstr_t;
typedef const void *win32_lpcvoid_t;
typedef void       *win32_lpvoid_t;

typedef uint64_t win32_size_t;
typedef uint64_t win32_ulong_ptr_t;
typedef uint64_t win32_uint_ptr_t;
typedef int64_t  win32_long_ptr_t;
typedef uint64_t win32_wparam_t;
typedef int64_t  win32_lparam_t;
typedef int64_t  win32_lresult_t;

typedef win32_lresult_t (*win32_wndproc_addr_t)(void);

#define WIN32_FALSE ((win32_bool_t)0)
#define WIN32_TRUE  ((win32_bool_t)1)

#define WIN32_INVALID_HANDLE_VALUE ((win32_handle_t)0xFFFFFFFFFFFFFFFFULL)

#define WIN32_STD_INPUT_HANDLE  ((win32_dword_t)0xFFFFFFF6U) /* (DWORD)-10 */
#define WIN32_STD_OUTPUT_HANDLE ((win32_dword_t)0xFFFFFFF5U) /* (DWORD)-11 */
#define WIN32_STD_ERROR_HANDLE  ((win32_dword_t)0xFFFFFFF4U) /* (DWORD)-12 */

/* VirtualAlloc / VirtualFree */
#define WIN32_MEM_COMMIT             0x00001000U
#define WIN32_MEM_RESERVE            0x00002000U
#define WIN32_MEM_DECOMMIT           0x00004000U
#define WIN32_MEM_RELEASE            0x00008000U
#define WIN32_PAGE_READONLY          0x02U
#define WIN32_PAGE_READWRITE         0x04U
#define WIN32_PAGE_EXECUTE_READ      0x20U
#define WIN32_PAGE_EXECUTE_READWRITE 0x40U

/* HeapAlloc / HeapReAlloc / HeapFree */
#define WIN32_HEAP_NO_SERIALIZE         0x00000001U
#define WIN32_HEAP_GENERATE_EXCEPTIONS  0x00000004U
#define WIN32_HEAP_ZERO_MEMORY          0x00000008U
#define WIN32_HEAP_REALLOC_IN_PLACE_ONLY 0x00000010U

/* CreateFileA */
#define WIN32_GENERIC_READ          0x80000000U
#define WIN32_GENERIC_WRITE         0x40000000U
#define WIN32_GENERIC_EXECUTE       0x20000000U
#define WIN32_GENERIC_ALL           0x10000000U
#define WIN32_MAXIMUM_ALLOWED       0x02000000U
#define WIN32_ACCESS_SYSTEM_SECURITY 0x01000000U
#define WIN32_DELETE                0x00010000U
#define WIN32_READ_CONTROL          0x00020000U
#define WIN32_WRITE_DAC             0x00040000U
#define WIN32_WRITE_OWNER           0x00080000U
#define WIN32_SYNCHRONIZE           0x00100000U
#define WIN32_MUTEX_MODIFY_STATE    0x0001U
#define WIN32_EVENT_MODIFY_STATE    0x0002U
#define WIN32_MUTEX_ALL_ACCESS      0x001F0001U
#define WIN32_EVENT_ALL_ACCESS      0x001F0003U
#define WIN32_FILE_READ_DATA        0x0001U
#define WIN32_FILE_WRITE_DATA       0x0002U
#define WIN32_FILE_APPEND_DATA      0x0004U
#define WIN32_FILE_READ_EA          0x0008U
#define WIN32_FILE_WRITE_EA         0x0010U
#define WIN32_FILE_EXECUTE          0x0020U
#define WIN32_FILE_READ_ATTRIBUTES  0x0080U
#define WIN32_FILE_WRITE_ATTRIBUTES 0x0100U
#define WIN32_FILE_SHARE_READ       0x00000001U
#define WIN32_FILE_SHARE_WRITE      0x00000002U
#define WIN32_FILE_SHARE_DELETE     0x00000004U
#define WIN32_FILE_FLAG_WRITE_THROUGH 0x80000000U
#define WIN32_FILE_FLAG_OVERLAPPED  0x40000000U
#define WIN32_FILE_FLAG_NO_BUFFERING 0x20000000U
#define WIN32_FILE_FLAG_RANDOM_ACCESS 0x10000000U
#define WIN32_FILE_FLAG_SEQUENTIAL_SCAN 0x08000000U
#define WIN32_FILE_FLAG_DELETE_ON_CLOSE 0x04000000U
#define WIN32_FILE_FLAG_BACKUP_SEMANTICS 0x02000000U
#define WIN32_FILE_FLAG_POSIX_SEMANTICS 0x01000000U
#define WIN32_FILE_FLAG_OPEN_REPARSE_POINT 0x00200000U
#define WIN32_FILE_FLAG_OPEN_NO_RECALL 0x00100000U
#define WIN32_FILE_FLAG_FIRST_PIPE_INSTANCE 0x00080000U
#define WIN32_CREATE_NEW            1U
#define WIN32_CREATE_ALWAYS         2U
#define WIN32_OPEN_EXISTING         3U
#define WIN32_OPEN_ALWAYS           4U
#define WIN32_TRUNCATE_EXISTING     5U
#define WIN32_FILE_ATTRIBUTE_NORMAL 0x00000080U

/* Win32 error codes */
#define WIN32_ERROR_SUCCESS           0U
#define WIN32_ERROR_INVALID_FUNCTION  1U
#define WIN32_ERROR_FILE_NOT_FOUND    2U
#define WIN32_ERROR_PATH_NOT_FOUND    3U
#define WIN32_ERROR_TOO_MANY_OPEN_FILES 4U
#define WIN32_ERROR_ACCESS_DENIED     5U
#define WIN32_ERROR_INVALID_HANDLE    6U
#define WIN32_ERROR_NOT_ENOUGH_MEMORY 8U
#define WIN32_ERROR_NOT_READY         21U
#define WIN32_ERROR_SHARING_VIOLATION 32U
#define WIN32_ERROR_NOT_SUPPORTED     50U
#define WIN32_ERROR_FILE_EXISTS       80U
#define WIN32_ERROR_INVALID_PARAMETER 87U
#define WIN32_ERROR_DISK_FULL         112U
#define WIN32_ERROR_INVALID_NAME      123U
#define WIN32_ERROR_MOD_NOT_FOUND     126U
#define WIN32_ERROR_PROC_NOT_FOUND    127U
#define WIN32_ERROR_NOT_LOCKED        158U
#define WIN32_ERROR_ALREADY_EXISTS    183U
#define WIN32_ERROR_FILENAME_EXCED_RANGE 206U
#define WIN32_ERROR_NOT_OWNER         288U
#define WIN32_ERROR_INVALID_ADDRESS   487U
#define WIN32_ERROR_CLASS_NOT_FOUND   1407U
#define WIN32_ERROR_CLASS_EXISTS      1410U

/* WaitForSingleObject results and the infinite timeout */
#define WIN32_WAIT_OBJECT_0   0U
#define WIN32_WAIT_ABANDONED  128U
#define WIN32_WAIT_TIMEOUT    258U
#define WIN32_WAIT_FAILED     0xFFFFFFFFU
#define WIN32_INFINITE        0xFFFFFFFFU

/* Window messages & styles */
#define WIN32_WM_DESTROY     0x0002U
#define WIN32_WM_PAINT       0x000FU
#define WIN32_WM_CLOSE       0x0010U
#define WIN32_WM_QUIT        0x0012U
#define WIN32_WM_KEYDOWN     0x0100U
#define WIN32_WM_KEYUP       0x0101U
#define WIN32_WM_SYSKEYDOWN  0x0104U
#define WIN32_WM_SYSKEYUP    0x0105U
#define WIN32_WM_CHAR        0x0102U
#define WIN32_WM_MOUSEMOVE   0x0200U
#define WIN32_WM_LBUTTONDOWN 0x0201U
#define WIN32_WM_LBUTTONUP   0x0202U
#define WIN32_WM_RBUTTONDOWN 0x0204U
#define WIN32_WM_RBUTTONUP   0x0205U
#define WIN32_WM_MOUSEFIRST  0x0200U
#define WIN32_WM_MOUSELAST   0x020EU
#define WIN32_WM_KEYFIRST    0x0100U
#define WIN32_WM_KEYLAST     0x0109U

#define WIN32_SW_HIDE 0
#define WIN32_SW_SHOW 5

#define WIN32_WS_OVERLAPPEDWINDOW 0x00CF0000U
#define WIN32_WS_VISIBLE          0x10000000U

#define WIN32_SRCCOPY     0x00CC0020U
#define WIN32_TRANSPARENT 1
#define WIN32_OPAQUE      2

typedef struct {
    win32_long_t x;
    win32_long_t y;
} WIN32_POINT;

typedef struct {
    win32_long_t left;
    win32_long_t top;
    win32_long_t right;
    win32_long_t bottom;
} WIN32_RECT;

typedef struct {
    win32_hwnd_t   hwnd;
    win32_uint_t   message;
    uint32_t       pad0;
    win32_wparam_t wParam;
    win32_lparam_t lParam;
    win32_dword_t  time;
    WIN32_POINT    pt;
    uint32_t       pad1;
} WIN32_MSG;

typedef struct {
    win32_uint_t    style;
    uint32_t        pad0;
    uint64_t        lpfnWndProc;
    win32_int_t     cbClsExtra;
    win32_int_t     cbWndExtra;
    win32_hinstance_t hInstance;
    win32_hicon_t   hIcon;
    win32_hcursor_t hCursor;
    win32_hbrush_t  hbrBackground;
    win32_lpcstr_t  lpszMenuName;
    win32_lpcstr_t  lpszClassName;
} WIN32_WNDCLASSA;

typedef struct {
    uint32_t    cbSize;
    uint32_t    style;
    uint64_t    lpfnWndProc;
    int32_t     cbClsExtra;
    int32_t     cbWndExtra;
    uint64_t    hInstance;
    uint64_t    hIcon;
    uint64_t    hCursor;
    uint64_t    hbrBackground;
    const char *lpszMenuName;
    const char *lpszClassName;
    uint64_t    hIconSm;
} WIN32_WNDCLASSEXA;

typedef struct {
    win32_hdc_t  hdc;
    win32_bool_t fErase;
    WIN32_RECT   rcPaint;
    win32_bool_t fRestore;
    win32_bool_t fIncUpdate;
    win32_byte_t rgbReserved[32];
    uint32_t     pad0;
} WIN32_PAINTSTRUCT;

/* Minimal x64 PEB / TEB layouts verified against MS x64 ABI offsets. */
typedef struct {
    uint8_t  reserved0[0x10];
    uint64_t ImageBaseAddress; /* offset 0x10 */
    uint8_t  reserved1[0x18];
    uint64_t ProcessHeap;      /* offset 0x30 */
    uint8_t  reserved2[0x48];
} WIN32_PEB;

typedef struct {
    uint8_t  reserved0[0x30];
    uint64_t Self;                      /* offset 0x30 (GS:[0x30]) */
    uint8_t  reserved1[0x20];           /* offsets 0x38..0x57 */
    uint64_t ThreadLocalStoragePointer; /* offset 0x58 (GS:[0x58]) */
    uint64_t ProcessEnvironmentBlock;   /* offset 0x60 (GS:[0x60]) */
    uint32_t LastErrorValue;            /* offset 0x68 (GS:[0x68]) */
    uint32_t reserved2;
} WIN32_TEB;

_Static_assert(sizeof(WIN32_POINT) == 8U, "WIN32_POINT x64 size");
_Static_assert(sizeof(WIN32_RECT) == 16U, "WIN32_RECT x64 size");
_Static_assert(sizeof(WIN32_MSG) == 48U, "WIN32_MSG x64 size");
_Static_assert(offsetof(WIN32_MSG, wParam) == 16U, "WIN32_MSG.wParam x64 offset");
_Static_assert(offsetof(WIN32_MSG, lParam) == 24U, "WIN32_MSG.lParam x64 offset");
_Static_assert(sizeof(WIN32_WNDCLASSA) == 72U, "WIN32_WNDCLASSA x64 size");
_Static_assert(sizeof(WIN32_WNDCLASSEXA) == 80U, "WIN32_WNDCLASSEXA x64 size");
_Static_assert(offsetof(WIN32_WNDCLASSEXA, lpfnWndProc) == 8U, "WIN32_WNDCLASSEXA.lpfnWndProc x64 offset");
_Static_assert(offsetof(WIN32_WNDCLASSEXA, hbrBackground) == 48U, "WIN32_WNDCLASSEXA.hbrBackground x64 offset");
_Static_assert(offsetof(WIN32_WNDCLASSEXA, lpszClassName) == 64U, "WIN32_WNDCLASSEXA.lpszClassName x64 offset");
_Static_assert(offsetof(WIN32_WNDCLASSA, lpfnWndProc) == 8U, "WIN32_WNDCLASSA.lpfnWndProc x64 offset");
_Static_assert(offsetof(WIN32_WNDCLASSA, lpszClassName) == 64U, "WIN32_WNDCLASSA.lpszClassName x64 offset");
_Static_assert(sizeof(WIN32_PAINTSTRUCT) == 72U, "WIN32_PAINTSTRUCT x64 size");
_Static_assert(offsetof(WIN32_PAINTSTRUCT, rcPaint) == 12U, "WIN32_PAINTSTRUCT.rcPaint x64 offset");

_Static_assert(offsetof(WIN32_PEB, ImageBaseAddress) == 0x10U, "WIN32_PEB.ImageBaseAddress offset");
_Static_assert(offsetof(WIN32_PEB, ProcessHeap) == 0x30U, "WIN32_PEB.ProcessHeap offset");
_Static_assert(offsetof(WIN32_TEB, Self) == 0x30U, "WIN32_TEB.Self offset");
_Static_assert(offsetof(WIN32_TEB, ThreadLocalStoragePointer) == 0x58U, "WIN32_TEB.ThreadLocalStoragePointer offset");
_Static_assert(offsetof(WIN32_TEB, ProcessEnvironmentBlock) == 0x60U, "WIN32_TEB.PEB offset");
_Static_assert(offsetof(WIN32_TEB, LastErrorValue) == 0x68U, "WIN32_TEB.LastErrorValue offset");

/* Assembly bridge (win32_trampoline.asm) */
#define WIN32_MAX_IMPORT_SLOTS     768U
#define WIN32_MAX_UNRESOLVED_SLOTS 256U
#define WIN32_MAX_TRAMP_ARGS       16U

extern uint32_t win32_trampoline_sse;
/* Top of the stack a guest program runs on; 0 keeps the caller's. */
extern uint64_t win32_guest_stack_top;

uint64_t win32_call_guest(
    const void *entry,
    uint64_t    rcx,
    uint64_t    rdx,
    uint64_t    r8,
    uint64_t    r9
);

__attribute__((noreturn)) void win32_guest_exit(uint32_t exit_code);

void *win32_get_thunk_ptr(uint32_t slot);
void *win32_get_unresolved_ptr(uint32_t slot);

/* C dispatch entry points called from win32_trampoline.asm */
uint64_t win32_dispatch_invoke(uint32_t slot, const uint64_t *args);
void     win32_unresolved_trap(uint32_t slot);


/* Memory query & file type constants */
#define WIN32_MEM_PRIVATE 0x00020000U
#define WIN32_MEM_IMAGE   0x01000000U

#define WIN32_FILE_TYPE_UNKNOWN 0x0000U
#define WIN32_FILE_TYPE_DISK    0x0001U
#define WIN32_FILE_TYPE_CHAR    0x0002U

typedef struct {
    uint64_t BaseAddress;       /* offset 0x00 */
    uint64_t AllocationBase;    /* offset 0x08 */
    uint32_t AllocationProtect; /* offset 0x10 */
    uint16_t PartitionId;       /* offset 0x14 */
    uint16_t pad0;              /* offset 0x16 */
    uint64_t RegionSize;        /* offset 0x18 */
    uint32_t State;             /* offset 0x20 */
    uint32_t Protect;           /* offset 0x24 */
    uint32_t Type;              /* offset 0x28 */
    uint32_t pad1;              /* offset 0x2C */
} WIN32_MEMORY_BASIC_INFORMATION;

_Static_assert(sizeof(WIN32_MEMORY_BASIC_INFORMATION) == 48U,
               "WIN32_MEMORY_BASIC_INFORMATION x64 size");

#endif /* HADEED_WIN32_ABI_H */
