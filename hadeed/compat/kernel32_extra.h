/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_KERNEL32_EXTRA_H
#define HADEED_KERNEL32_EXTRA_H

#include "win32_dispatch.h"

/* Additional kernel32 bootstrap surface implemented in kernel32_extra.c.
 * Kept in a separate header so the original compat ABI header stays untouched. */

#define WIN32_ERROR_INSUFFICIENT_BUFFER 122U
#define WIN32_ERROR_ENVVAR_NOT_FOUND    203U
#define WIN32_ERROR_DIRECTORY           267U

#define WIN32_FILE_ATTRIBUTE_DIRECTORY  0x00000010U

#define WIN32_GMEM_FIXED       0x0000U
#define WIN32_GMEM_MOVEABLE    0x0002U
#define WIN32_GMEM_NOCOMPACT   0x0010U
#define WIN32_GMEM_NODISCARD   0x0020U
#define WIN32_GMEM_ZEROINIT    0x0040U
#define WIN32_GMEM_MODIFY      0x0080U
#define WIN32_GMEM_DISCARDABLE 0x0100U
#define WIN32_GMEM_NOT_BANKED  0x1000U
#define WIN32_GMEM_DDESHARE    0x2000U
#define WIN32_LMEM_FIXED       0x0000U
#define WIN32_LMEM_MOVEABLE    0x0002U
#define WIN32_LMEM_NOCOMPACT   0x0010U
#define WIN32_LMEM_NODISCARD   0x0020U
#define WIN32_LMEM_ZEROINIT    0x0040U
#define WIN32_LMEM_MODIFY      0x0080U
#define WIN32_LMEM_DISCARDABLE 0x0F00U
#define WIN32_LMEM_DDESHARE    0x2000U

#define WIN32_PROCESSOR_ARCHITECTURE_AMD64 9U
#define WIN32_VER_PLATFORM_WIN32_NT        2U
#define WIN32_TLS_OUT_OF_INDEXES           0xFFFFFFFFU
#define WIN32_STARTF_USESTDHANDLES         0x00000100U
#define WIN32_SW_SHOWDEFAULT               10

/* Console modes accepted by SetConsoleMode in the compat layer. */
#define WIN32_ENABLE_PROCESSED_OUTPUT            0x0001U
#define WIN32_ENABLE_WRAP_AT_EOL_OUTPUT          0x0002U
#define WIN32_ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004U
#define WIN32_DISABLE_NEWLINE_AUTO_RETURN        0x0008U
#define WIN32_ENABLE_PROCESSED_INPUT             0x0001U
#define WIN32_ENABLE_LINE_INPUT                  0x0002U
#define WIN32_ENABLE_ECHO_INPUT                  0x0004U
#define WIN32_ENABLE_WINDOW_INPUT                0x0008U
#define WIN32_ENABLE_MOUSE_INPUT                 0x0010U
#define WIN32_ENABLE_INSERT_MODE                 0x0020U
#define WIN32_ENABLE_QUICK_EDIT_MODE             0x0040U
#define WIN32_ENABLE_EXTENDED_FLAGS              0x0080U
#define WIN32_ENABLE_VIRTUAL_TERMINAL_INPUT      0x0200U

typedef struct {
    uint32_t dwLowDateTime;
    uint32_t dwHighDateTime;
} WIN32_FILETIME;

typedef struct {
    union {
        uint32_t dwOemId;
        struct {
            uint16_t wProcessorArchitecture;
            uint16_t wReserved;
        } s;
    } u;
    uint32_t dwPageSize;
    uint64_t lpMinimumApplicationAddress;
    uint64_t lpMaximumApplicationAddress;
    uint64_t dwActiveProcessorMask;
    uint32_t dwNumberOfProcessors;
    uint32_t dwProcessorType;
    uint32_t dwAllocationGranularity;
    uint16_t wProcessorLevel;
    uint16_t wProcessorRevision;
} WIN32_SYSTEM_INFO;

typedef struct {
    uint32_t dwOSVersionInfoSize;
    uint32_t dwMajorVersion;
    uint32_t dwMinorVersion;
    uint32_t dwBuildNumber;
    uint32_t dwPlatformId;
    char     szCSDVersion[128];
} WIN32_OSVERSIONINFOA;

typedef struct {
    uint32_t cb;
    uint32_t pad0;
    uint64_t lpReserved;
    uint64_t lpDesktop;
    uint64_t lpTitle;
    uint32_t dwX;
    uint32_t dwY;
    uint32_t dwXSize;
    uint32_t dwYSize;
    uint32_t dwXCountChars;
    uint32_t dwYCountChars;
    uint32_t dwFillAttribute;
    uint32_t dwFlags;
    uint16_t wShowWindow;
    uint16_t cbReserved2;
    uint32_t pad1;
    uint64_t lpReserved2;
    uint64_t hStdInput;
    uint64_t hStdOutput;
    uint64_t hStdError;
} WIN32_STARTUPINFOA;

typedef WIN32_STARTUPINFOA WIN32_STARTUPINFOW;

_Static_assert(sizeof(WIN32_FILETIME) == 8U, "WIN32_FILETIME size");
_Static_assert(sizeof(WIN32_SYSTEM_INFO) == 48U, "WIN32_SYSTEM_INFO x64 size");
_Static_assert(offsetof(WIN32_SYSTEM_INFO, dwPageSize) == 4U,
               "WIN32_SYSTEM_INFO.dwPageSize offset");
_Static_assert(offsetof(WIN32_SYSTEM_INFO, dwNumberOfProcessors) == 32U,
               "WIN32_SYSTEM_INFO.dwNumberOfProcessors offset");
_Static_assert(sizeof(WIN32_OSVERSIONINFOA) == 148U, "WIN32_OSVERSIONINFOA size");
_Static_assert(sizeof(WIN32_STARTUPINFOA) == 104U, "WIN32_STARTUPINFOA x64 size");
_Static_assert(offsetof(WIN32_STARTUPINFOA, hStdInput) == 80U,
               "WIN32_STARTUPINFOA.hStdInput x64 offset");

const win32_export_entry_t *win32_kernel32_extra_exports(size_t *out_count);
const win32_export_entry_t *win32_kernel32_all_exports(size_t *out_count);
void win32_kernel32_extra_reset(void);

/* Resolve an already-registered export and bind a callable Win64 thunk for it.
 * Implemented in win32_dispatch.c; used by GetProcAddress. */
void *win32_resolve_import(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint64_t    ordinal,
    int        *error
);

#endif /* HADEED_KERNEL32_EXTRA_H */