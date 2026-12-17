/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../LICENSE. */
#include <stdio.h>
#include <string.h>

#include "win32_internal.h"
#include "kernel32_extra.h"

#define EXTRA_POOL_BYTES (1024U * 1024U)
#define CHECK(cond, code) do { if (!(cond)) { \
    fprintf(stderr, "KERNEL32_EXTRA_TEST=FAIL line=%d code=%d\n", __LINE__, (code)); \
    return (code); \
} } while (0)

static uint8_t g_pool_mem[EXTRA_POOL_BYTES] __attribute__((aligned(4096)));

static win32_api_fn_t find_api(const win32_export_entry_t *tbl, size_t count, const char *name)
{
    for (size_t i = 0U; i < count; ++i) {
        if (w32_streq(tbl[i].proc_name, name)) {
            return tbl[i].fn;
        }
    }
    return NULL;
}

static int wide_equals_ascii(const uint16_t *w, const char *s)
{
    size_t i = 0U;
    for (;;) {
        if (w[i] != (uint16_t)(uint8_t)s[i]) {
            return 0;
        }
        if (s[i] == '\0') {
            return 1;
        }
        ++i;
    }
}

int main(void)
{
    static const char *const required[] = {
        "GetCurrentProcessId", "GetCurrentThreadId", "GetCurrentProcess", "GetCurrentThread",
        "GetProcessId", "GetThreadId", "GetSystemInfo", "GetNativeSystemInfo", "GetVersionExA",
        "GetModuleFileNameA", "GetModuleFileNameW", "GetCommandLineW", "GetStartupInfoA",
        "GetStartupInfoW", "GetTickCount", "GetTickCount64", "GetSystemTimeAsFileTime",
        "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetACP", "GetOEMCP",
        "GetConsoleCP", "GetConsoleOutputCP", "IsDebuggerPresent", "GlobalAlloc",
        "GlobalReAlloc", "GlobalFree", "GlobalLock", "GlobalUnlock", "LocalAlloc",
        "LocalReAlloc", "LocalFree", "LocalLock", "LocalUnlock", "InitializeCriticalSection",
        "InitializeCriticalSectionAndSpinCount", "InitializeCriticalSectionEx",
        "EnterCriticalSection", "LeaveCriticalSection", "DeleteCriticalSection",
        "TryEnterCriticalSection", "SetCriticalSectionSpinCount", "EncodePointer",
        "DecodePointer", "TlsAlloc", "TlsFree", "TlsGetValue", "TlsSetValue"
    };
    mem_pool_t pool;
    win32_runtime_t rt;
    size_t count = 0U;

    CHECK(mem_pool_init(&pool, g_pool_mem, sizeof(g_pool_mem)) == ERR_OK, 1);
    CHECK(win32_runtime_init(&rt, &pool, NULL, "extra.exe", "extra.exe arg", 1) == ERR_OK, 2);

    const win32_export_entry_t *tbl = win32_kernel32_exports(&count);
    CHECK(tbl != NULL && count >= 16U + (sizeof(required) / sizeof(required[0])), 3);
    for (size_t i = 0U; i < sizeof(required) / sizeof(required[0]); ++i) {
        CHECK(find_api(tbl, count, required[i]) != NULL, 4);
    }

    const win32_api_fn_t fn_pid = find_api(tbl, count, "GetCurrentProcessId");
    const win32_api_fn_t fn_tid = find_api(tbl, count, "GetCurrentThreadId");
    const win32_api_fn_t fn_proc = find_api(tbl, count, "GetCurrentProcess");
    const win32_api_fn_t fn_thread = find_api(tbl, count, "GetCurrentThread");
    const win32_api_fn_t fn_get_pid = find_api(tbl, count, "GetProcessId");
    const win32_api_fn_t fn_get_tid = find_api(tbl, count, "GetThreadId");
    CHECK(fn_pid(NULL) == 4242ULL && fn_tid(NULL) == 4243ULL, 5);
    CHECK(fn_proc(NULL) == ~(uint64_t)0ULL && fn_thread(NULL) == ~(uint64_t)1ULL, 6);
    uint64_t h_args[1] = { ~(uint64_t)0ULL };
    CHECK(fn_get_pid(h_args) == 4242ULL, 7);
    h_args[0] = 0ULL;
    CHECK(fn_get_pid(h_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 8);
    h_args[0] = ~(uint64_t)1ULL;
    CHECK(fn_get_tid(h_args) == 4243ULL, 9);

    WIN32_SYSTEM_INFO si;
    memset(&si, 0xA5, sizeof(si));
    uint64_t si_args[1] = { (uint64_t)(uintptr_t)&si };
    CHECK(find_api(tbl, count, "GetSystemInfo")(si_args) == 0ULL, 10);
    CHECK(si.u.s.wProcessorArchitecture == WIN32_PROCESSOR_ARCHITECTURE_AMD64 &&
          si.dwPageSize == 4096U && si.dwNumberOfProcessors == 1U &&
          si.dwAllocationGranularity == 65536U, 11);
    memset(&si, 0, sizeof(si));
    CHECK(find_api(tbl, count, "GetNativeSystemInfo")(si_args) == 0ULL, 12);
    CHECK(si.dwPageSize == 4096U, 13);

    WIN32_OSVERSIONINFOA os;
    memset(&os, 0, sizeof(os));
    os.dwOSVersionInfoSize = (uint32_t)sizeof(os);
    uint64_t os_args[1] = { (uint64_t)(uintptr_t)&os };
    CHECK(find_api(tbl, count, "GetVersionExA")(os_args) == WIN32_TRUE, 14);
    CHECK(os.dwMajorVersion == 10U && os.dwPlatformId == WIN32_VER_PLATFORM_WIN32_NT, 15);

    char name_a[64];
    uint64_t name_args[3] = { 0ULL, (uint64_t)(uintptr_t)name_a, (uint64_t)sizeof(name_a) };
    CHECK(find_api(tbl, count, "GetModuleFileNameA")(name_args) == 9ULL, 16);
    CHECK(strcmp(name_a, "extra.exe") == 0, 17);
    name_args[2] = 4ULL;
    CHECK(find_api(tbl, count, "GetModuleFileNameA")(name_args) == 4ULL, 18);
    CHECK(win32_get_last_error(&rt) == WIN32_ERROR_INSUFFICIENT_BUFFER, 19);

    uint16_t name_w[64];
    uint64_t name_w_args[3] = { 0ULL, (uint64_t)(uintptr_t)name_w, 64ULL };
    CHECK(find_api(tbl, count, "GetModuleFileNameW")(name_w_args) == 9ULL, 20);
    CHECK(wide_equals_ascii(name_w, "extra.exe"), 21);

    const uint16_t *cmdline_w = (const uint16_t *)(uintptr_t)
        find_api(tbl, count, "GetCommandLineW")(NULL);
    CHECK(cmdline_w != NULL && wide_equals_ascii(cmdline_w, "extra.exe arg"), 22);

    WIN32_STARTUPINFOA startup;
    memset(&startup, 0, sizeof(startup));
    uint64_t startup_args[1] = { (uint64_t)(uintptr_t)&startup };
    CHECK(find_api(tbl, count, "GetStartupInfoA")(startup_args) == 0ULL, 23);
    CHECK(startup.cb == sizeof(startup) && startup.hStdOutput != 0ULL &&
          startup.hStdInput != 0ULL && startup.hStdError != 0ULL, 24);
    memset(&startup, 0, sizeof(startup));
    CHECK(find_api(tbl, count, "GetStartupInfoW")(startup_args) == 0ULL, 25);
    CHECK(startup.cb == sizeof(startup), 26);

    const win32_api_fn_t fn_tick64 = find_api(tbl, count, "GetTickCount64");
    const uint64_t tick0 = fn_tick64(NULL);
    const uint64_t tick1 = fn_tick64(NULL);
    CHECK(tick1 > tick0, 27);
    CHECK(find_api(tbl, count, "GetTickCount")(NULL) <= 0xFFFFFFFFULL, 28);

    WIN32_FILETIME ft;
    memset(&ft, 0, sizeof(ft));
    uint64_t ft_args[1] = { (uint64_t)(uintptr_t)&ft };
    CHECK(find_api(tbl, count, "GetSystemTimeAsFileTime")(ft_args) == 0ULL, 29);
    CHECK(ft.dwHighDateTime != 0U, 30);

    uint64_t qpc0 = 0ULL, qpc1 = 0ULL, qpf = 0ULL;
    uint64_t qpc_args[1] = { (uint64_t)(uintptr_t)&qpc0 };
    CHECK(find_api(tbl, count, "QueryPerformanceCounter")(qpc_args) == WIN32_TRUE, 31);
    qpc_args[0] = (uint64_t)(uintptr_t)&qpc1;
    CHECK(find_api(tbl, count, "QueryPerformanceCounter")(qpc_args) == WIN32_TRUE, 32);
    CHECK(qpc1 > qpc0, 33);
    qpc_args[0] = (uint64_t)(uintptr_t)&qpf;
    CHECK(find_api(tbl, count, "QueryPerformanceFrequency")(qpc_args) == WIN32_TRUE, 34);
    CHECK(qpf == 10000000ULL, 35);

    CHECK(find_api(tbl, count, "GetACP")(NULL) == 1252ULL, 36);
    CHECK(find_api(tbl, count, "GetOEMCP")(NULL) == 437ULL, 37);
    CHECK(find_api(tbl, count, "GetConsoleCP")(NULL) == 437ULL, 38);
    CHECK(find_api(tbl, count, "GetConsoleOutputCP")(NULL) == 437ULL, 39);
    CHECK(find_api(tbl, count, "IsDebuggerPresent")(NULL) == 0ULL, 40);

    const win32_api_fn_t fn_galloc = find_api(tbl, count, "GlobalAlloc");
    const win32_api_fn_t fn_glock = find_api(tbl, count, "GlobalLock");
    const win32_api_fn_t fn_gunlock = find_api(tbl, count, "GlobalUnlock");
    const win32_api_fn_t fn_grealloc = find_api(tbl, count, "GlobalReAlloc");
    const win32_api_fn_t fn_gfree = find_api(tbl, count, "GlobalFree");
    uint64_t ga_args[3] = { WIN32_GMEM_ZEROINIT, 64ULL, 0ULL };
    uint8_t *ga = (uint8_t *)(uintptr_t)fn_galloc(ga_args);
    CHECK(ga != NULL, 41);
    for (size_t i = 0U; i < 64U; ++i) CHECK(ga[i] == 0U, 42);
    uint64_t gp_args[1] = { (uint64_t)(uintptr_t)ga };
    CHECK(fn_glock(gp_args) == (uint64_t)(uintptr_t)ga, 43);
    CHECK(fn_gunlock(gp_args) == WIN32_TRUE, 44);
    for (size_t i = 0U; i < 64U; ++i) ga[i] = (uint8_t)(i + 1U);
    uint64_t gr_args[3] = { (uint64_t)(uintptr_t)ga, 128ULL, WIN32_GMEM_ZEROINIT };
    uint8_t *gr = (uint8_t *)(uintptr_t)fn_grealloc(gr_args);
    CHECK(gr != NULL, 45);
    for (size_t i = 0U; i < 64U; ++i) CHECK(gr[i] == (uint8_t)(i + 1U), 46);
    for (size_t i = 64U; i < 128U; ++i) CHECK(gr[i] == 0U, 47);
    gp_args[0] = (uint64_t)(uintptr_t)gr;
    CHECK(fn_gfree(gp_args) == 0ULL, 48);

    const win32_api_fn_t fn_lalloc = find_api(tbl, count, "LocalAlloc");
    const win32_api_fn_t fn_lfree = find_api(tbl, count, "LocalFree");
    uint64_t la_args[3] = { WIN32_LMEM_ZEROINIT, 32ULL, 0ULL };
    uint8_t *la = (uint8_t *)(uintptr_t)fn_lalloc(la_args);
    CHECK(la != NULL, 49);
    for (size_t i = 0U; i < 32U; ++i) CHECK(la[i] == 0U, 50);
    uint64_t lp_args[1] = { (uint64_t)(uintptr_t)la };
    CHECK(fn_lfree(lp_args) == 0ULL, 51);

    const win32_api_fn_t fn_tls_alloc = find_api(tbl, count, "TlsAlloc");
    const win32_api_fn_t fn_tls_get = find_api(tbl, count, "TlsGetValue");
    const win32_api_fn_t fn_tls_set = find_api(tbl, count, "TlsSetValue");
    const win32_api_fn_t fn_tls_free = find_api(tbl, count, "TlsFree");
    const uint64_t slot = fn_tls_alloc(NULL);
    CHECK(slot < 64ULL, 52);
    uint64_t tls_args[2] = { slot, 0ULL };
    CHECK(fn_tls_get(tls_args) == 0ULL, 53);
    tls_args[1] = 0xDEADBEEFULL;
    CHECK(fn_tls_set(tls_args) == WIN32_TRUE, 54);
    CHECK(fn_tls_get(tls_args) == 0xDEADBEEFULL, 55);
    CHECK(fn_tls_free(tls_args) == WIN32_TRUE, 56);
    CHECK(fn_tls_set(tls_args) == WIN32_FALSE, 57);

    uint64_t cs = 0ULL;
    uint64_t cs_args[2] = { (uint64_t)(uintptr_t)&cs, 0ULL };
    CHECK(find_api(tbl, count, "InitializeCriticalSection")(cs_args) == 0ULL, 58);
    CHECK(find_api(tbl, count, "InitializeCriticalSectionAndSpinCount")(cs_args) == WIN32_TRUE, 59);
    CHECK(find_api(tbl, count, "InitializeCriticalSectionEx")(cs_args) == WIN32_TRUE, 60);
    CHECK(find_api(tbl, count, "EnterCriticalSection")(cs_args) == 0ULL, 61);
    CHECK(find_api(tbl, count, "LeaveCriticalSection")(cs_args) == 0ULL, 62);
    CHECK(find_api(tbl, count, "TryEnterCriticalSection")(cs_args) == WIN32_TRUE, 63);
    CHECK(find_api(tbl, count, "SetCriticalSectionSpinCount")(cs_args) == 0ULL, 64);
    CHECK(find_api(tbl, count, "DeleteCriticalSection")(cs_args) == 0ULL, 65);

    uint64_t ptr_args[1] = { 0x123456789ABCDEF0ULL };
    CHECK(find_api(tbl, count, "EncodePointer")(ptr_args) == 0x123456789ABCDEF0ULL, 66);
    CHECK(find_api(tbl, count, "DecodePointer")(ptr_args) == 0x123456789ABCDEF0ULL, 67);

    printf("KERNEL32_EXTRA_TEST=PASS apis=%zu\n", count);
    return 0;
}