/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"
#include "kernel32_extra.h"

#define K32X_PROCESS_ID 4242U
#define K32X_THREAD_ID  4243U
#define K32X_TLS_SLOTS  64U
#define K32X_CMDLINE_W_CAP 1024U

static uint64_t g_tls_used_mask;
static uint64_t g_tls_values[K32X_TLS_SLOTS];
static uint16_t g_cmdline_w[K32X_CMDLINE_W_CAP];
static uint64_t g_tick_ms;
static uint64_t g_qpc_ticks;

static win32_api_fn_t g_heap_alloc_fn;
static win32_api_fn_t g_heap_realloc_fn;
static win32_api_fn_t g_heap_free_fn;

/* Provided by the linker wrap of the original kernel32 export table/reset. */
extern const win32_export_entry_t *__real_win32_kernel32_exports(size_t *out_count);
extern void __real_win32_kernel32_reset(win32_runtime_t *rt);

static win32_api_fn_t k32x_base_export(const char *name)
{
    size_t count = 0U;
    const win32_export_entry_t *tbl = __real_win32_kernel32_exports(&count);

    for (size_t i = 0U; i < count; ++i) {
        if (w32_streq(tbl[i].proc_name, name)) {
            return tbl[i].fn;
        }
    }
    return NULL;
}

static void k32x_resolve_heap_exports(void)
{
    if (g_heap_alloc_fn == NULL) {
        g_heap_alloc_fn = k32x_base_export("HeapAlloc");
    }
    if (g_heap_realloc_fn == NULL) {
        g_heap_realloc_fn = k32x_base_export("HeapReAlloc");
    }
    if (g_heap_free_fn == NULL) {
        g_heap_free_fn = k32x_base_export("HeapFree");
    }
}

static int k32x_valid_module(const win32_runtime_t *rt, uint64_t module)
{
    if (rt == NULL || rt->peb == NULL) {
        return 0;
    }
    return module == 0ULL || module == rt->peb->ImageBaseAddress;
}

static uint64_t k32x_copy_ansi(win32_runtime_t *rt, const char *src, char *dst, uint32_t cap)
{
    if (dst == NULL || cap == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t len = w32_strlen(src);
    if (len >= (size_t)cap) {
        memcpy(dst, src, (size_t)cap - 1U);
        dst[cap - 1U] = '\0';
        win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
        return (uint64_t)cap;
    }
    memcpy(dst, src, len + 1U);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)len;
}

static uint64_t k32x_copy_wide_from_ansi(win32_runtime_t *rt, const char *src,
                                         uint16_t *dst, uint32_t cap)
{
    if (dst == NULL || cap == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t len = w32_strlen(src);
    const int truncated = len >= (size_t)cap;
    const size_t copy_len = truncated ? ((size_t)cap - 1U) : len;
    for (size_t i = 0U; i < copy_len; ++i) {
        dst[i] = (uint16_t)(uint8_t)src[i];
    }
    dst[copy_len] = 0U;
    win32_set_last_error(rt, truncated ? WIN32_ERROR_INSUFFICIENT_BUFFER : WIN32_ERROR_SUCCESS);
    return truncated ? (uint64_t)cap : (uint64_t)len;
}

static uint64_t k32x_GetCurrentProcessId(const uint64_t *args)
{
    (void)args;
    return (uint64_t)K32X_PROCESS_ID;
}

static uint64_t k32x_GetCurrentThreadId(const uint64_t *args)
{
    (void)args;
    return (uint64_t)K32X_THREAD_ID;
}

static uint64_t k32x_GetCurrentProcess(const uint64_t *args)
{
    (void)args;
    return ~(uint64_t)0ULL;
}

static uint64_t k32x_GetCurrentThread(const uint64_t *args)
{
    (void)args;
    return ~(uint64_t)1ULL;
}

static uint64_t k32x_GetProcessId(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (args[0] != ~(uint64_t)0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)K32X_PROCESS_ID;
}

static uint64_t k32x_GetThreadId(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (args[0] != ~(uint64_t)1ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)K32X_THREAD_ID;
}

static void k32x_fill_system_info(WIN32_SYSTEM_INFO *info)
{
    memset(info, 0, sizeof(*info));
    info->u.s.wProcessorArchitecture = (uint16_t)WIN32_PROCESSOR_ARCHITECTURE_AMD64;
    info->dwPageSize = 4096U;
    info->lpMinimumApplicationAddress = 0x0000000000010000ULL;
    info->lpMaximumApplicationAddress = 0x00007FFFFFFEFFFFULL;
    info->dwActiveProcessorMask = 1ULL;
    info->dwNumberOfProcessors = 1U;
    info->dwProcessorType = 8664U;
    info->dwAllocationGranularity = 65536U;
    info->wProcessorLevel = 6U;
    info->wProcessorRevision = 0U;
}

static uint64_t k32x_GetSystemInfo(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_SYSTEM_INFO *info = (WIN32_SYSTEM_INFO *)(uintptr_t)args[0];
    if (info == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    k32x_fill_system_info(info);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return 0ULL;
}

static uint64_t k32x_GetNativeSystemInfo(const uint64_t *args)
{
    return k32x_GetSystemInfo(args);
}

static uint64_t k32x_GetVersionExA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_OSVERSIONINFOA *info = (WIN32_OSVERSIONINFOA *)(uintptr_t)args[0];
    if (info == NULL || info->dwOSVersionInfoSize < sizeof(*info)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    info->dwOSVersionInfoSize = (uint32_t)sizeof(*info);
    info->dwMajorVersion = 10U;
    info->dwMinorVersion = 0U;
    info->dwBuildNumber = 19045U;
    info->dwPlatformId = WIN32_VER_PLATFORM_WIN32_NT;
    info->szCSDVersion[0] = '\0';
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_GetModuleFileNameA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t module = args[0];
    char *dst = (char *)(uintptr_t)args[1];
    const uint32_t cap = (uint32_t)args[2];

    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (!k32x_valid_module(rt, module)) {
        win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
        return 0ULL;
    }
    return k32x_copy_ansi(rt, rt->module_name, dst, cap);
}

static uint64_t k32x_GetModuleFileNameW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t module = args[0];
    uint16_t *dst = (uint16_t *)(uintptr_t)args[1];
    const uint32_t cap = (uint32_t)args[2];

    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (!k32x_valid_module(rt, module)) {
        win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
        return 0ULL;
    }
    return k32x_copy_wide_from_ansi(rt, rt->module_name, dst, cap);
}

static uint64_t k32x_GetCommandLineW(const uint64_t *args)
{
    (void)args;
    const win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->cmdline_ptr == NULL) {
        return 0ULL;
    }
    size_t i = 0U;
    while (rt->cmdline_ptr[i] != '\0' && (i + 1U) < K32X_CMDLINE_W_CAP) {
        g_cmdline_w[i] = (uint16_t)(uint8_t)rt->cmdline_ptr[i];
        ++i;
    }
    g_cmdline_w[i] = 0U;
    return (uint64_t)(uintptr_t)g_cmdline_w;
}

static void k32x_fill_startup_info(WIN32_STARTUPINFOA *info)
{
    memset(info, 0, sizeof(*info));
    info->cb = (uint32_t)sizeof(*info);
    info->dwFlags = WIN32_STARTF_USESTDHANDLES;
    info->wShowWindow = (uint16_t)WIN32_SW_SHOWDEFAULT;
    info->hStdInput = (1ULL << 16U) | 0x100ULL;
    info->hStdOutput = (1ULL << 16U) | 0x101ULL;
    info->hStdError = (1ULL << 16U) | 0x102ULL;
}

static uint64_t k32x_GetStartupInfoA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_STARTUPINFOA *info = (WIN32_STARTUPINFOA *)(uintptr_t)args[0];
    if (info == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    k32x_fill_startup_info(info);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return 0ULL;
}

static uint64_t k32x_GetStartupInfoW(const uint64_t *args)
{
    return k32x_GetStartupInfoA(args);
}

static uint64_t k32x_GetTickCount(const uint64_t *args)
{
    (void)args;
    ++g_tick_ms;
    return (uint64_t)(uint32_t)g_tick_ms;
}

static uint64_t k32x_GetTickCount64(const uint64_t *args)
{
    (void)args;
    ++g_tick_ms;
    return g_tick_ms;
}

static uint64_t k32x_GetSystemTimeAsFileTime(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_FILETIME *ft = (WIN32_FILETIME *)(uintptr_t)args[0];
    if (ft == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    ++g_tick_ms;
    /* 100 ns intervals from 1601-01-01 to the Unix epoch plus our tick base. */
    const uint64_t value = 116444736000000000ULL + (g_tick_ms * 10000ULL);
    ft->dwLowDateTime = (uint32_t)(value & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (uint32_t)(value >> 32U);
    return 0ULL;
}

static uint64_t k32x_QueryPerformanceCounter(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint64_t *out_value = (uint64_t *)(uintptr_t)args[0];
    if (out_value == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    g_qpc_ticks += 1000U;
    *out_value = g_qpc_ticks;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_QueryPerformanceFrequency(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint64_t *out_value = (uint64_t *)(uintptr_t)args[0];
    if (out_value == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    *out_value = 10000000ULL;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_GetACP(const uint64_t *args)
{
    (void)args;
    return 1252ULL;
}

static uint64_t k32x_GetOEMCP(const uint64_t *args)
{
    (void)args;
    return 437ULL;
}

static uint64_t k32x_GetConsoleCP(const uint64_t *args)
{
    (void)args;
    return 437ULL;
}

static uint64_t k32x_GetConsoleOutputCP(const uint64_t *args)
{
    (void)args;
    return 437ULL;
}

static uint64_t k32x_IsDebuggerPresent(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t k32x_GlobalAlloc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t flags = (uint32_t)args[0];
    const uint64_t bytes = args[1];

    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    k32x_resolve_heap_exports();
    if (g_heap_alloc_fn == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        return 0ULL;
    }
    const uint64_t heap_args[3] = {
        rt->peb->ProcessHeap,
        (flags & WIN32_GMEM_ZEROINIT) != 0U ? (uint64_t)WIN32_HEAP_ZERO_MEMORY : 0ULL,
        bytes
    };
    return g_heap_alloc_fn(heap_args);
}

static uint64_t k32x_GlobalReAlloc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint8_t *ptr = (uint8_t *)(uintptr_t)args[0];
    const uint64_t bytes = args[1];
    const uint32_t flags = (uint32_t)args[2];

    if (rt == NULL || rt->peb == NULL || ptr == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    k32x_resolve_heap_exports();
    if (g_heap_realloc_fn == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        return 0ULL;
    }
    const uint64_t heap_args[4] = {
        rt->peb->ProcessHeap,
        (flags & WIN32_GMEM_ZEROINIT) != 0U ? (uint64_t)WIN32_HEAP_ZERO_MEMORY : 0ULL,
        (uint64_t)(uintptr_t)ptr,
        bytes
    };
    return g_heap_realloc_fn(heap_args);
}

static uint64_t k32x_GlobalFree(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *ptr = (void *)(uintptr_t)args[0];

    if (ptr == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return 0ULL;
    }
    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return (uint64_t)(uintptr_t)ptr;
    }
    k32x_resolve_heap_exports();
    if (g_heap_free_fn == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        return (uint64_t)(uintptr_t)ptr;
    }
    const uint64_t heap_args[3] = { rt->peb->ProcessHeap, 0ULL, (uint64_t)(uintptr_t)ptr };
    return g_heap_free_fn(heap_args) == WIN32_TRUE ? 0ULL : (uint64_t)(uintptr_t)ptr;
}

static uint64_t k32x_GlobalLock(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *ptr = (void *)(uintptr_t)args[0];
    if (ptr == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(uintptr_t)ptr;
}

static uint64_t k32x_GlobalUnlock(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (args[0] == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_LocalAlloc(const uint64_t *args)
{
    return k32x_GlobalAlloc(args);
}

static uint64_t k32x_LocalReAlloc(const uint64_t *args)
{
    return k32x_GlobalReAlloc(args);
}

static uint64_t k32x_LocalFree(const uint64_t *args)
{
    return k32x_GlobalFree(args);
}

static uint64_t k32x_LocalLock(const uint64_t *args)
{
    return k32x_GlobalLock(args);
}

static uint64_t k32x_LocalUnlock(const uint64_t *args)
{
    return k32x_GlobalUnlock(args);
}

static uint64_t k32x_InitializeCriticalSection(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t k32x_InitializeCriticalSectionAndSpinCount(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (args[0] == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_InitializeCriticalSectionEx(const uint64_t *args)
{
    return k32x_InitializeCriticalSectionAndSpinCount(args);
}

static uint64_t k32x_EnterCriticalSection(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t k32x_LeaveCriticalSection(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t k32x_DeleteCriticalSection(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t k32x_TryEnterCriticalSection(const uint64_t *args)
{
    (void)args;
    return WIN32_TRUE;
}

static uint64_t k32x_SetCriticalSectionSpinCount(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t k32x_EncodePointer(const uint64_t *args)
{
    return args[0];
}

static uint64_t k32x_DecodePointer(const uint64_t *args)
{
    return args[0];
}

static uint64_t k32x_TlsAlloc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    (void)args;
    for (uint32_t i = 0U; i < K32X_TLS_SLOTS; ++i) {
        const uint64_t bit = 1ULL << i;
        if ((g_tls_used_mask & bit) == 0ULL) {
            g_tls_used_mask |= bit;
            g_tls_values[i] = 0ULL;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return (uint64_t)i;
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    return (uint64_t)WIN32_TLS_OUT_OF_INDEXES;
}

static uint64_t k32x_TlsFree(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t idx = (uint32_t)args[0];
    if (idx >= K32X_TLS_SLOTS || (g_tls_used_mask & (1ULL << idx)) == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    g_tls_used_mask &= ~(1ULL << idx);
    g_tls_values[idx] = 0ULL;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_TlsGetValue(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t idx = (uint32_t)args[0];
    if (idx >= K32X_TLS_SLOTS || (g_tls_used_mask & (1ULL << idx)) == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return g_tls_values[idx];
}

static uint64_t k32x_TlsSetValue(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t idx = (uint32_t)args[0];
    if (idx >= K32X_TLS_SLOTS || (g_tls_used_mask & (1ULL << idx)) == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    g_tls_values[idx] = args[1];
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static const win32_export_entry_t g_kernel32_extra_exports[] = {
    { "kernel32.dll", "GetCurrentProcessId", 0U, 0U, k32x_GetCurrentProcessId },
    { "kernel32.dll", "GetCurrentThreadId", 0U, 0U, k32x_GetCurrentThreadId },
    { "kernel32.dll", "GetCurrentProcess", 0U, 0U, k32x_GetCurrentProcess },
    { "kernel32.dll", "GetCurrentThread", 0U, 0U, k32x_GetCurrentThread },
    { "kernel32.dll", "GetProcessId", 0U, 1U, k32x_GetProcessId },
    { "kernel32.dll", "GetThreadId", 0U, 1U, k32x_GetThreadId },
    { "kernel32.dll", "GetSystemInfo", 0U, 1U, k32x_GetSystemInfo },
    { "kernel32.dll", "GetNativeSystemInfo", 0U, 1U, k32x_GetNativeSystemInfo },
    { "kernel32.dll", "GetVersionExA", 0U, 1U, k32x_GetVersionExA },
    { "kernel32.dll", "GetModuleFileNameA", 0U, 3U, k32x_GetModuleFileNameA },
    { "kernel32.dll", "GetModuleFileNameW", 0U, 3U, k32x_GetModuleFileNameW },
    { "kernel32.dll", "GetCommandLineW", 0U, 0U, k32x_GetCommandLineW },
    { "kernel32.dll", "GetStartupInfoA", 0U, 1U, k32x_GetStartupInfoA },
    { "kernel32.dll", "GetStartupInfoW", 0U, 1U, k32x_GetStartupInfoW },
    { "kernel32.dll", "GetTickCount", 0U, 0U, k32x_GetTickCount },
    { "kernel32.dll", "GetTickCount64", 0U, 0U, k32x_GetTickCount64 },
    { "kernel32.dll", "GetSystemTimeAsFileTime", 0U, 1U, k32x_GetSystemTimeAsFileTime },
    { "kernel32.dll", "QueryPerformanceCounter", 0U, 1U, k32x_QueryPerformanceCounter },
    { "kernel32.dll", "QueryPerformanceFrequency", 0U, 1U, k32x_QueryPerformanceFrequency },
    { "kernel32.dll", "GetACP", 0U, 0U, k32x_GetACP },
    { "kernel32.dll", "GetOEMCP", 0U, 0U, k32x_GetOEMCP },
    { "kernel32.dll", "GetConsoleCP", 0U, 0U, k32x_GetConsoleCP },
    { "kernel32.dll", "GetConsoleOutputCP", 0U, 0U, k32x_GetConsoleOutputCP },
    { "kernel32.dll", "IsDebuggerPresent", 0U, 0U, k32x_IsDebuggerPresent },
    { "kernel32.dll", "GlobalAlloc", 0U, 2U, k32x_GlobalAlloc },
    { "kernel32.dll", "GlobalReAlloc", 0U, 3U, k32x_GlobalReAlloc },
    { "kernel32.dll", "GlobalFree", 0U, 1U, k32x_GlobalFree },
    { "kernel32.dll", "GlobalLock", 0U, 1U, k32x_GlobalLock },
    { "kernel32.dll", "GlobalUnlock", 0U, 1U, k32x_GlobalUnlock },
    { "kernel32.dll", "LocalAlloc", 0U, 2U, k32x_LocalAlloc },
    { "kernel32.dll", "LocalReAlloc", 0U, 3U, k32x_LocalReAlloc },
    { "kernel32.dll", "LocalFree", 0U, 1U, k32x_LocalFree },
    { "kernel32.dll", "LocalLock", 0U, 1U, k32x_LocalLock },
    { "kernel32.dll", "LocalUnlock", 0U, 1U, k32x_LocalUnlock },
    { "kernel32.dll", "InitializeCriticalSection", 0U, 1U, k32x_InitializeCriticalSection },
    { "kernel32.dll", "InitializeCriticalSectionAndSpinCount", 0U, 2U, k32x_InitializeCriticalSectionAndSpinCount },
    { "kernel32.dll", "InitializeCriticalSectionEx", 0U, 3U, k32x_InitializeCriticalSectionEx },
    { "kernel32.dll", "EnterCriticalSection", 0U, 1U, k32x_EnterCriticalSection },
    { "kernel32.dll", "LeaveCriticalSection", 0U, 1U, k32x_LeaveCriticalSection },
    { "kernel32.dll", "DeleteCriticalSection", 0U, 1U, k32x_DeleteCriticalSection },
    { "kernel32.dll", "TryEnterCriticalSection", 0U, 1U, k32x_TryEnterCriticalSection },
    { "kernel32.dll", "SetCriticalSectionSpinCount", 0U, 2U, k32x_SetCriticalSectionSpinCount },
    { "kernel32.dll", "EncodePointer", 0U, 1U, k32x_EncodePointer },
    { "kernel32.dll", "DecodePointer", 0U, 1U, k32x_DecodePointer },
    { "kernel32.dll", "TlsAlloc", 0U, 0U, k32x_TlsAlloc },
    { "kernel32.dll", "TlsFree", 0U, 1U, k32x_TlsFree },
    { "kernel32.dll", "TlsGetValue", 0U, 1U, k32x_TlsGetValue },
    { "kernel32.dll", "TlsSetValue", 0U, 2U, k32x_TlsSetValue }
};

const win32_export_entry_t *win32_kernel32_extra_exports(size_t *out_count)
{
    if (out_count != NULL) {
        *out_count = sizeof(g_kernel32_extra_exports) / sizeof(g_kernel32_extra_exports[0]);
    }
    return g_kernel32_extra_exports;
}

void win32_kernel32_extra_reset(void)
{
    g_tls_used_mask = 0ULL;
    memset(g_tls_values, 0, sizeof(g_tls_values));
}

static win32_export_entry_t g_merged_exports[96];
static size_t g_merged_count;

const win32_export_entry_t *__wrap_win32_kernel32_exports(size_t *out_count)
{
    if (g_merged_count == 0U) {
        size_t base_count = 0U;
        size_t extra_count = 0U;
        const win32_export_entry_t *base = __real_win32_kernel32_exports(&base_count);
        const win32_export_entry_t *extra = win32_kernel32_extra_exports(&extra_count);

        if (base_count > (sizeof(g_merged_exports) / sizeof(g_merged_exports[0]))) {
            base_count = sizeof(g_merged_exports) / sizeof(g_merged_exports[0]);
        }
        if (extra_count > (sizeof(g_merged_exports) / sizeof(g_merged_exports[0])) - base_count) {
            extra_count = (sizeof(g_merged_exports) / sizeof(g_merged_exports[0])) - base_count;
        }
        for (size_t i = 0U; i < base_count; ++i) {
            g_merged_exports[i] = base[i];
        }
        for (size_t i = 0U; i < extra_count; ++i) {
            g_merged_exports[base_count + i] = extra[i];
        }
        g_merged_count = base_count + extra_count;
    }
    if (out_count != NULL) {
        *out_count = g_merged_count;
    }
    return g_merged_exports;
}

void __wrap_win32_kernel32_reset(win32_runtime_t *rt)
{
    __real_win32_kernel32_reset(rt);
    win32_kernel32_extra_reset();
}