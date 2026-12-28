/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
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
static char g_console_capture[256];
static size_t g_console_capture_len;
static int g_console_capture_stderr;

static win32_api_fn_t find_api(const win32_export_entry_t *tbl, size_t count, const char *name)
{
    for (size_t i = 0U; i < count; ++i) {
        if (w32_streq(tbl[i].proc_name, name)) {
            return tbl[i].fn;
        }
    }
    return NULL;
}

/* Mutex and event calls with the arguments the Win32 prototypes take. */
typedef struct {
    uint32_t n_length;
    uint32_t reserved0;
    uint64_t security_descriptor;
    int32_t  inherit_handle;
    uint32_t reserved1;
} test_security_attributes_t;

static uint64_t t_mutex_a(win32_api_fn_t fn, const void *sa, int owner, const char *name)
{
    const uint64_t a[3] = { (uint64_t)(uintptr_t)sa, (uint64_t)owner, (uint64_t)(uintptr_t)name };
    return fn(a);
}

static uint64_t t_mutex_w(win32_api_fn_t fn, int owner, const uint16_t *name)
{
    const uint64_t a[3] = { 0ULL, (uint64_t)owner, (uint64_t)(uintptr_t)name };
    return fn(a);
}

static uint64_t t_event_a(win32_api_fn_t fn, const void *sa, int manual, int initial, const char *name)
{
    const uint64_t a[4] = { (uint64_t)(uintptr_t)sa, (uint64_t)manual, (uint64_t)initial,
                            (uint64_t)(uintptr_t)name };
    return fn(a);
}

static uint64_t t_event_w(win32_api_fn_t fn, int manual, int initial, const uint16_t *name)
{
    const uint64_t a[4] = { 0ULL, (uint64_t)manual, (uint64_t)initial, (uint64_t)(uintptr_t)name };
    return fn(a);
}

static uint32_t t_wait(win32_api_fn_t fn, uint64_t h, uint32_t ms)
{
    const uint64_t a[2] = { h, (uint64_t)ms };
    return (uint32_t)fn(a);
}

static uint64_t t_h1(win32_api_fn_t fn, uint64_t h)
{
    const uint64_t a[1] = { h };
    return fn(a);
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

static size_t widen_ascii(const char *s, uint16_t *out, size_t cap)
{
    size_t i = 0U;

    if (out == NULL || cap == 0U) {
        return 0U;
    }
    if (s != NULL) {
        while (s[i] != '\0' && (i + 1U) < cap) {
            out[i] = (uint16_t)(uint8_t)s[i];
            ++i;
        }
    }
    out[i] = 0U;
    return i;
}

static size_t g_console_bytes; /* since the test cleared it */
static unsigned g_console_bad; /* writes that do not start with a character */

static void test_console_write(void *ctx, int is_stderr, const char *data, size_t len)
{
    g_console_bytes += len;
    g_console_bad += (len > 0U && ((uint8_t)data[0] & 0xC0U) == 0x80U) ? 1U : 0U;
    (void)ctx;
    if (len >= sizeof(g_console_capture)) {
        len = sizeof(g_console_capture) - 1U;
    }
    if (len > 0U) {
        memcpy(g_console_capture, data, len);
    }
    g_console_capture[len] = '\0';
    g_console_capture_len = len;
    g_console_capture_stderr = is_stderr;
}

static const char *g_test_input = "";
static size_t g_test_input_pos;
static uint32_t test_console_read(void *ctx, char *buf, size_t cap, size_t *out_len)
{
    size_t n = 0U;
    (void)ctx;
    if (buf == NULL || cap == 0U || out_len == NULL) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    while (g_test_input[g_test_input_pos] != '\0' && n < cap) {
        buf[n++] = g_test_input[g_test_input_pos++];
        if (buf[n - 1U] == '\n') {
            break;
        }
    }
    *out_len = n;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t test_file_read(void *ctx, const char *path, uint8_t *buf, size_t cap, size_t *out_size)
{
    static const uint8_t payload[] = { 'P', 'E', '6', '4' };
    (void)ctx;

    if (path == NULL || strcmp(path, "fixture.bin") != 0) {
        return WIN32_ERROR_FILE_NOT_FOUND;
    }
    if (cap < sizeof(payload)) {
        return WIN32_ERROR_ACCESS_DENIED;
    }
    memcpy(buf, payload, sizeof(payload));
    if (out_size != NULL) {
        *out_size = sizeof(payload);
    }
    return WIN32_ERROR_SUCCESS;
}

/* Controllable clock: each tick read advances 1 ms, Sleep advances by the
 * amount asked, wall clock is fixed. Proves the hook path, not the virtual
 * fallback. */
static uint64_t g_fake_tick_ms = 1000ULL;
static uint64_t test_tick_ms(void *ctx) { (void)ctx; return g_fake_tick_ms++; }
static uint64_t test_unix_ms(void *ctx) { (void)ctx; return 1700000000000ULL; }
static void test_sleep_ms(void *ctx, uint32_t ms) { (void)ctx; g_fake_tick_ms += ms; }

/* Scripted platform input for the user32 queue tests. */
typedef struct { uint32_t msg; uint64_t wp; int64_t lp; } test_event_t;
static test_event_t g_test_events[16];
static size_t g_test_events_n;
static size_t g_test_events_pos;
static int g_test_wait_event;

/* A guest window procedure that handles nothing. */
__attribute__((ms_abi)) static uint64_t test_wndproc(uint64_t hwnd, uint64_t msg, uint64_t wp, uint64_t lp)
{
    size_t n = 0U;
    const win32_export_entry_t *t = win32_user32_exports(&n);
    const uint64_t args[4] = { hwnd, msg, wp, lp };
    for (size_t i = 0U; i < n; ++i)
        if (strcmp(t[i].proc_name, "DefWindowProcA") == 0) return t[i].fn(args);
    return 0ULL;
}

static void test_push_event(uint32_t msg, uint64_t wp, int64_t lp)
{
    if (g_test_events_n < sizeof(g_test_events) / sizeof(g_test_events[0])) {
        g_test_events[g_test_events_n].msg = msg;
        g_test_events[g_test_events_n].wp = wp;
        g_test_events[g_test_events_n].lp = lp;
        ++g_test_events_n;
    }
}

static int64_t test_point(int x, int y)
{
    return (int64_t)(((uint32_t)(uint16_t)(int16_t)y << 16) | (uint32_t)(uint16_t)(int16_t)x);
}

static int test_poll_input(void *ctx, uint32_t *out_msg, uint64_t *out_wp, int64_t *out_lp)
{
    (void)ctx;
    if (g_test_events_pos >= g_test_events_n) {
        return 0;
    }
    *out_msg = g_test_events[g_test_events_pos].msg;
    *out_wp = g_test_events[g_test_events_pos].wp;
    *out_lp = g_test_events[g_test_events_pos].lp;
    ++g_test_events_pos;
    return 1;
}

/* Delivers one key press ('X') the first time it is asked to wait, then
 * reports that no more input can come. */
static int test_wait_input(void *ctx)
{
    (void)ctx;
    if (!g_test_wait_event) {
        return 0;
    }
    g_test_wait_event = 0;
    test_push_event(WIN32_WM_KEYDOWN, 0x58ULL, 0LL);
    return 1;
}

/* A small disk for the file hooks. */
#define MEM_FILES 4
#define MEM_FILE_BYTES 65536U
static struct { char name[260]; int exists; uint8_t data[MEM_FILE_BYTES]; size_t size; } g_mem_files[MEM_FILES];
static unsigned g_mem_syncs;
static unsigned g_mem_reads;
/* The file_write hook: calls, the last call's arguments, and faults. At most
 * g_mem_write_max bytes are written, then g_mem_write_error is returned. */
static unsigned g_mem_writes;
static uint64_t g_mem_write_offset;
static size_t g_mem_write_size;
static uint32_t g_mem_write_flags;
static size_t g_mem_write_max;
static uint32_t g_mem_write_error;
static uint32_t g_mem_delete_error;

static int mem_find(const char *path)
{
    for (int i = 0; i < MEM_FILES; ++i) {
        if (g_mem_files[i].exists && w32_strieq(g_mem_files[i].name, path)) {
            return i;
        }
    }
    return -1;
}

static uint32_t mem_file_read(void *ctx, const char *path, uint8_t *buf, size_t cap, size_t *out_size)
{
    const int i = mem_find(path);
    (void)ctx;
    ++g_mem_reads;
    if (i < 0) {
        return WIN32_ERROR_FILE_NOT_FOUND;
    }
    const size_t take = (cap < g_mem_files[i].size) ? cap : g_mem_files[i].size;
    if (take > 0U) {
        memcpy(buf, g_mem_files[i].data, take);
    }
    *out_size = g_mem_files[i].size;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t mem_file_create(void *ctx, const char *path)
{
    (void)ctx;
    if (mem_find(path) >= 0) {
        return WIN32_ERROR_FILE_EXISTS;
    }
    for (int i = 0; i < MEM_FILES; ++i) {
        if (!g_mem_files[i].exists) {
            (void)w32_strlcpy(g_mem_files[i].name, path, sizeof(g_mem_files[i].name));
            g_mem_files[i].exists = 1;
            g_mem_files[i].size = 0U;
            return WIN32_ERROR_SUCCESS;
        }
    }
    return WIN32_ERROR_ACCESS_DENIED;
}

/* fat32_write_file's rules. A write that does not fit changes nothing. */
static uint32_t mem_file_write(void *ctx, const char *path, uint64_t offset,
                               const uint8_t *data, size_t size, uint32_t flags,
                               size_t *out_written)
{
    int i = mem_find(path);
    ++g_mem_writes;
    g_mem_write_offset = offset;
    g_mem_write_size = size;
    g_mem_write_flags = flags;
    if (g_mem_write_error != WIN32_ERROR_SUCCESS && (size == 0U || g_mem_write_max == 0U)) {
        return g_mem_write_error;
    }
    if (size > g_mem_write_max) {
        size = g_mem_write_max;
    }
    if (i < 0 && (flags & WIN32_HOOK_WRITE_CREATE) == 0U) {
        return WIN32_ERROR_FILE_NOT_FOUND;
    }
    if (i >= 0 && (flags & WIN32_HOOK_WRITE_EXCL) != 0U) {
        return WIN32_ERROR_FILE_EXISTS;
    }
    size_t old = (i < 0 || (flags & WIN32_HOOK_WRITE_TRUNC) != 0U) ? 0U : g_mem_files[i].size;
    if ((flags & WIN32_HOOK_WRITE_APPEND) != 0U) {
        offset = old;
    }
    if (size > 0U && (offset > MEM_FILE_BYTES || size > MEM_FILE_BYTES - offset)) {
        return WIN32_ERROR_NOT_ENOUGH_MEMORY;
    }
    if (i < 0) {
        const uint32_t err = mem_file_create(ctx, path);
        if (err != WIN32_ERROR_SUCCESS) {
            return err;
        }
        i = mem_find(path);
    }
    g_mem_files[i].size = old;
    if (size == 0U) {
        return WIN32_ERROR_SUCCESS;
    }
    if (offset > old) {
        memset(g_mem_files[i].data + old, 0, (size_t)offset - old);
    }
    memcpy(g_mem_files[i].data + offset, data, size);
    if (offset + size > old) {
        g_mem_files[i].size = (size_t)offset + size;
    }
    *out_written = size;
    return g_mem_write_error;
}

static int mem_holds(const char *path, const char *want, size_t size)
{
    const int i = mem_find(path);
    return i >= 0 && g_mem_files[i].size == size && memcmp(g_mem_files[i].data, want, size) == 0;
}

static uint32_t mem_file_sync(void *ctx, const char *path)
{
    (void)ctx;
    ++g_mem_syncs;
    return mem_find(path) >= 0 ? WIN32_ERROR_SUCCESS : WIN32_ERROR_NOT_READY;
}

static uint32_t mem_file_delete(void *ctx, const char *path)
{
    const int i = mem_find(path);
    (void)ctx;
    if (g_mem_delete_error != WIN32_ERROR_SUCCESS) {
        return g_mem_delete_error;
    }
    if (i < 0) {
        return WIN32_ERROR_FILE_NOT_FOUND;
    }
    g_mem_files[i].exists = 0;
    return WIN32_ERROR_SUCCESS;
}

static win32_platform_hooks_t g_test_hooks = {
    .console_write = test_console_write,
    .console_read = test_console_read,
    .file_read = test_file_read,
    .tick_ms = test_tick_ms,
    .unix_ms = test_unix_ms,
    .sleep_ms = test_sleep_ms,
    .protect_memory = win32_host_protect_memory
};

static int __attribute__((ms_abi)) test_cmp_int(const void *a, const void *b)
{
    const int x = *(const int *)a;
    const int y = *(const int *)b;
    return (x > y) - (x < y);
}

#define PTR(x) ((uint64_t)(uintptr_t)(x))
#define CRT(name, ...) crt_call(name, (const uint64_t[12]){ __VA_ARGS__ })

static uint64_t crt_call(const char *name, const uint64_t *args)
{
    return win32_call_export("msvcrt.dll", name, args);
}

static int crt_errno(void)
{
    return *(const int *)(uintptr_t)CRT("_errno", 0);
}

/* C streams over a disk: what a program writes is on the disk, and what could
 * not be written is reported. */
static int crt_files_test(win32_runtime_t *rt)
{
    const char *const f = "D:\\C.TXT";
    for (int i = 0; i < MEM_FILES; ++i) g_mem_files[i].exists = 0;
    g_mem_write_max = SIZE_MAX;
    g_mem_write_error = WIN32_ERROR_SUCCESS;
    win32_msvcrt_reset(rt);

    /* fopen("w") makes the file, fflush and fclose write it. */
    uint64_t fp = CRT("fopen", PTR(f), PTR("w"));
    CHECK(fp != 0ULL && mem_holds(f, "", 0U), 3001);
    CHECK((int64_t)CRT("fputs", PTR("one\n"), fp) >= 0 && CRT("fflush", fp) == 0ULL && mem_holds(f, "one\n", 4U), 3002);
    CHECK((int32_t)CRT("fprintf", fp, PTR("%d-%s\n"), 42ULL, PTR("two")) == 7, 3003);
    CHECK(CRT("fclose", fp) == 0ULL && mem_holds(f, "one\n42-two\n", 11U), 3004);

    /* fopen("a") keeps what is there, and the disk's later text is read. */
    fp = CRT("fopen", PTR(f), PTR("a"));
    CHECK(fp != 0ULL && CRT("fwrite", PTR("end"), 1ULL, 3ULL, fp) == 3ULL && CRT("fclose", fp) == 0ULL &&
          mem_holds(f, "one\n42-two\nend", 14U), 3005);
    memcpy(g_mem_files[mem_find(f)].data, "ONE", 3U);
    char got[16] = { 0 };
    fp = CRT("fopen", PTR(f), PTR("r"));
    CHECK(fp != 0ULL && CRT("fread", PTR(got), 1ULL, 3ULL, fp) == 3ULL && memcmp(got, "ONE", 3U) == 0 &&
          CRT("fclose", fp) == 0ULL, 3006);

    /* Longer than the formatter's buffer: all of it, and the true length. */
    static char big[5000];
    memset(big, 'x', sizeof(big) - 1U);
    fp = CRT("fopen", PTR(f), PTR("w"));
    CHECK((int32_t)CRT("fprintf", fp, PTR("<%s>"), PTR(big)) == 5001 && CRT("fclose", fp) == 0ULL &&
          g_mem_files[mem_find(f)].size == 5001U && g_mem_files[mem_find(f)].data[0] == '<' &&
          g_mem_files[mem_find(f)].data[2500] == 'x' && g_mem_files[mem_find(f)].data[5000] == '>', 3007);
    g_console_bytes = 0U;
    CHECK((int32_t)CRT("printf", PTR("<%s>"), PTR(big)) == 5001 && g_console_bytes == 5001U, 3008);
    static char out[6000];
    CHECK((int32_t)CRT("sprintf", PTR(out), PTR("<%s>"), PTR(big)) == 5001 && strlen(out) == 5001U && out[5000] == '>', 3009);

    /* A seek past the end leaves zeros. */
    fp = CRT("fopen", PTR(f), PTR("w"));
    CHECK(CRT("fseek", fp, 3ULL, 0ULL) == 0ULL && CRT("fwrite", PTR("z"), 1ULL, 1ULL, fp) == 1ULL &&
          CRT("fclose", fp) == 0ULL && mem_holds(f, "\0\0\0z", 4U), 3010);

    /* A disk that takes less, or nothing: fflush and fclose say so. */
    fp = CRT("fopen", PTR(f), PTR("w"));
    g_mem_write_max = 2U;
    CHECK(CRT("fwrite", PTR("12345"), 1ULL, 5ULL, fp) == 5ULL && (int32_t)CRT("fflush", fp) == -1 &&
          crt_errno() == 28 && CRT("ferror", fp) != 0ULL, 3011);
    CHECK((int32_t)CRT("fclose", fp) == -1, 3012);
    g_mem_write_max = SIZE_MAX;
    g_mem_write_error = WIN32_ERROR_ACCESS_DENIED;
    CHECK(CRT("fopen", PTR(f), PTR("w")) != 0ULL || crt_errno() == 13, 3013);
    g_mem_write_error = WIN32_ERROR_SUCCESS;
    win32_msvcrt_reset(rt);

    /* remove() acts on the disk. */
    CHECK(CRT("remove", PTR(f)) == 0ULL && mem_find(f) < 0, 3014);
    CHECK((int32_t)CRT("remove", PTR(f)) == -1 && crt_errno() == 2, 3015);
    CHECK(CRT("fopen", PTR(f), PTR("r")) == 0ULL && crt_errno() == 2, 3016);

    /* What is still open at exit is written: _cexit runs the same flush. */
    fp = CRT("fopen", PTR(f), PTR("w"));
    CHECK(CRT("fwrite", PTR("left"), 1ULL, 4ULL, fp) == 4ULL && mem_holds(f, "", 0U), 3017);
    (void)CRT("_cexit", 0);
    CHECK(mem_holds(f, "left", 4U), 3018);
    win32_msvcrt_reset(rt);
    return 0;
}

/* Memory that is given back can be had again, and page records follow the
 * newest change. */
static int memory_test(win32_runtime_t *rt)
{
    const uint64_t heap = win32_call_export("kernel32.dll", "GetProcessHeap", (const uint64_t[12]){ 0 });
    const size_t rounds = 4U * rt->pool->capacity / 65536U;
    CHECK(rounds > 4U, 3100);
    for (size_t i = 0U; i < rounds; ++i) {
        uint64_t a[12] = { heap, 8ULL, 65536ULL };
        a[2] = win32_call_export("kernel32.dll", "HeapAlloc", a);
        CHECK(a[2] != 0ULL && *(const uint64_t *)(uintptr_t)a[2] == 0ULL, 3101);
        memset((void *)(uintptr_t)a[2], 0xAA, 65536U);
        a[1] = 0ULL;
        CHECK(win32_call_export("kernel32.dll", "HeapFree", a) == WIN32_TRUE, 3102);
        const uint64_t p = CRT("malloc", 65536ULL);
        CHECK(p != 0ULL && (p & 15ULL) == 0ULL, 3103);
        memset((void *)(uintptr_t)p, 0xBB, 65536U);
        const uint64_t q = CRT("realloc", p, 65000ULL);
        CHECK(q == p, 3104);
        (void)CRT("free", q);
    }
    /* Two blocks in use are two blocks, and a block freed twice is one. */
    const uint64_t x = CRT("malloc", 100ULL);
    (void)CRT("free", x);
    (void)CRT("free", x);
    const uint64_t y = CRT("malloc", 100ULL), z = CRT("malloc", 100ULL);
    CHECK(y != 0ULL && z != 0ULL && y != z, 3105);

    win32_protect_range_t r = { 0x10000ULL, 0x1000ULL, 0x10000ULL, 2U, 4U, 0x1000U, 0x20000U }, hit;
    win32_protect_track_reset();
    r.base = 0x11000ULL;
    win32_protect_track_record(&r);          /* one page read-only */
    r.base = 0x10000ULL;
    r.size = 0x4000ULL;
    r.protect = 4U;
    win32_protect_track_record(&r);          /* then the whole region writable */
    CHECK(win32_protect_track_find(0x11800ULL, &hit) != 0 && hit.protect == 4U && hit.size == 0x4000ULL, 3106);
    r.base = 0x12000ULL;
    r.size = 0x1000ULL;
    r.protect = 1U;
    win32_protect_track_record(&r);          /* and a page out of its middle */
    CHECK(win32_protect_track_find(0x12000ULL, &hit) != 0 && hit.protect == 1U && hit.size == 0x1000ULL, 3107);
    CHECK(win32_protect_track_find(0x11FFFULL, &hit) != 0 && hit.protect == 4U && hit.base == 0x10000ULL &&
          hit.size == 0x2000ULL, 3108);
    CHECK(win32_protect_track_find(0x13000ULL, &hit) != 0 && hit.protect == 4U && hit.base == 0x13000ULL &&
          hit.size == 0x1000ULL, 3109);
    win32_protect_track_reset();

    /* clock() is the time that passed, not the number of calls. */
    win32_msvcrt_reset(rt);
    const uint64_t c = CRT("clock", 0);
    (void)win32_call_export("kernel32.dll", "Sleep", (const uint64_t[12]){ 500ULL });
    const uint64_t passed = CRT("clock", 0) - c;
    CHECK(passed >= 500ULL && passed < 520ULL, 3110);
    return 0;
}

static uint32_t cwd_mock_path_info(void *ctx, const char *path, win32_path_info_t *out)
{
    (void)ctx;
    if (path == NULL || out == NULL) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    memset(out, 0, sizeof(*out));
    if (strcmp(path, "C:\\") == 0 ||
        strcmp(path, "D:\\") == 0 ||
        strcmp(path, "C:\\sub") == 0 ||
        strcmp(path, "C:\\sub\\nested") == 0 ||
        strcmp(path, "D:\\work") == 0) {
        out->attributes = WIN32_FILE_ATTRIBUTE_DIRECTORY;
        return WIN32_ERROR_SUCCESS;
    }
    if (strcmp(path, "C:\\note.txt") == 0 ||
        strcmp(path, "C:\\sub\\file.bin") == 0) {
        out->attributes = WIN32_FILE_ATTRIBUTE_NORMAL;
        out->size = 12U;
        return WIN32_ERROR_SUCCESS;
    }
    if (strncmp(path, "C:\\missing\\", 11U) == 0) {
        return WIN32_ERROR_PATH_NOT_FOUND;
    }
    return WIN32_ERROR_FILE_NOT_FOUND;
}

int main(void)
{
    static const char *const required[] = {
        "GetCurrentProcessId", "GetCurrentThreadId", "GetCurrentProcess", "GetCurrentThread",
        "GetProcessId", "GetThreadId", "GetSystemInfo", "GetNativeSystemInfo", "GetVersion", "GetVersionExA",
        "GetModuleFileNameA", "GetModuleFileNameW", "GetCommandLineW", "GetStartupInfoA",
        "GetStartupInfoW", "GetTickCount", "GetTickCount64", "GetSystemTimeAsFileTime",
        "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetACP", "GetOEMCP",
        "GetConsoleCP", "GetConsoleOutputCP", "IsDebuggerPresent", "GlobalAlloc",
        "GlobalReAlloc", "GlobalFree", "GlobalLock", "GlobalUnlock", "LocalAlloc",
        "LocalReAlloc", "LocalFree", "LocalLock", "LocalUnlock", "InitializeCriticalSection",
        "InitializeCriticalSectionAndSpinCount", "InitializeCriticalSectionEx",
        "EnterCriticalSection", "LeaveCriticalSection", "DeleteCriticalSection",
        "TryEnterCriticalSection", "SetCriticalSectionSpinCount", "EncodePointer",
        "DecodePointer", "TlsAlloc", "TlsFree", "TlsGetValue", "TlsSetValue",
        "LoadLibraryA", "LoadLibraryW", "FreeLibrary", "GetProcAddress",
        "GetEnvironmentStringsW", "FreeEnvironmentStringsW", "GetEnvironmentVariableA",
        "GetEnvironmentVariableW", "ExpandEnvironmentStringsA",
        "ExpandEnvironmentStringsW", "GetSystemDirectoryA",
        "GetSystemDirectoryW", "GetWindowsDirectoryA", "GetWindowsDirectoryW",
        "GetSystemWindowsDirectoryA", "GetSystemWindowsDirectoryW",
        "GetCurrentDirectoryA", "GetCurrentDirectoryW",
        "SetCurrentDirectoryA", "SetCurrentDirectoryW",
        "SetErrorMode",
        "GetModuleHandleW", "GetFileType", "GetConsoleMode",
        "SetConsoleMode", "WriteConsoleA", "WriteConsoleW", "ReadConsoleA",
        "ReadConsoleW", "VirtualProtect", "VirtualQuery", "AddAtomA",
        "AddAtomW", "DeleteAtom", "FindAtomA", "FindAtomW", "GetAtomNameA",
        "GetAtomNameW", "GlobalAddAtomA", "GlobalAddAtomW", "GlobalDeleteAtom",
        "GlobalFindAtomA", "GlobalFindAtomW", "GlobalGetAtomNameA",
        "GlobalGetAtomNameW", "lstrlenA", "lstrlenW", "lstrcpyA", "lstrcpyW",
        "lstrcpynA", "lstrcpynW", "lstrcatA", "lstrcatW", "lstrcmpA",
        "lstrcmpW", "lstrcmpiA", "lstrcmpiW"
    };
    mem_pool_t pool;
    win32_runtime_t rt;
    size_t count = 0U;

    CHECK(mem_pool_init(&pool, g_pool_mem, sizeof(g_pool_mem)) == ERR_OK, 1);
    CHECK(win32_runtime_init(&rt, &pool, &g_test_hooks, "extra.exe", "extra.exe arg", 1) == ERR_OK, 2);
    rt.peb->ImageBaseAddress = 0x140000000ULL;

    const win32_export_entry_t *tbl = win32_kernel32_all_exports(&count);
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

    CHECK(find_api(tbl, count, "GetVersion")(NULL) == 0x0ECE0205ULL, 14);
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
    CHECK((((uint64_t)ft.dwHighDateTime << 32U) | ft.dwLowDateTime) ==
          116444736000000000ULL + 1700000000000ULL * 10000ULL, 30);

    uint64_t qpc0 = 0ULL, qpc1 = 0ULL, qpf = 0ULL;
    uint64_t qpc_args[1] = { (uint64_t)(uintptr_t)&qpc0 };
    CHECK(find_api(tbl, count, "QueryPerformanceCounter")(qpc_args) == WIN32_TRUE, 31);
    qpc_args[0] = (uint64_t)(uintptr_t)&qpc1;
    CHECK(find_api(tbl, count, "QueryPerformanceCounter")(qpc_args) == WIN32_TRUE, 32);
    CHECK(qpc1 > qpc0, 33);
    qpc_args[0] = (uint64_t)(uintptr_t)&qpf;
    CHECK(find_api(tbl, count, "QueryPerformanceFrequency")(qpc_args) == WIN32_TRUE, 34);
    CHECK(qpf == 10000000ULL, 35);

    CHECK(find_api(tbl, count, "GetACP")(NULL) == 65001ULL, 36);
    CHECK(find_api(tbl, count, "GetOEMCP")(NULL) == 65001ULL, 37);
    CHECK(find_api(tbl, count, "GetConsoleCP")(NULL) == 65001ULL, 38);
    CHECK(find_api(tbl, count, "GetConsoleOutputCP")(NULL) == 65001ULL, 39);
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

    uint64_t cs[5] = { 0ULL }; /* 40-byte CRITICAL_SECTION */
    uint64_t cs_args[3] = { (uint64_t)(uintptr_t)cs, 0ULL, 0ULL };
    CHECK(find_api(tbl, count, "InitializeCriticalSection")(cs_args) == 0ULL, 58);
    CHECK(find_api(tbl, count, "InitializeCriticalSectionAndSpinCount")(cs_args) == WIN32_TRUE, 59);
    CHECK(find_api(tbl, count, "InitializeCriticalSectionEx")(cs_args) == WIN32_TRUE, 60);
    CHECK(find_api(tbl, count, "EnterCriticalSection")(cs_args) == 0ULL, 61);
    CHECK(find_api(tbl, count, "LeaveCriticalSection")(cs_args) == 0ULL, 62);
    CHECK(find_api(tbl, count, "TryEnterCriticalSection")(cs_args) == WIN32_TRUE, 63);
    CHECK(find_api(tbl, count, "SetCriticalSectionSpinCount")(cs_args) == 0ULL, 64);
    CHECK(find_api(tbl, count, "DeleteCriticalSection")(cs_args) == 0ULL, 65);

    uint64_t ptr_args[1] = { 0x123456789ABCDEF0ULL };
    const uint64_t encoded = find_api(tbl, count, "EncodePointer")(ptr_args);
    CHECK(encoded != 0x123456789ABCDEF0ULL, 66);
    ptr_args[0] = encoded;
    CHECK(find_api(tbl, count, "DecodePointer")(ptr_args) == 0x123456789ABCDEF0ULL, 67);

    /* ---- Batch #1: dynamic loading ---- */
    const win32_api_fn_t fn_load_a = find_api(tbl, count, "LoadLibraryA");
    const win32_api_fn_t fn_load_w = find_api(tbl, count, "LoadLibraryW");
    const win32_api_fn_t fn_free_lib = find_api(tbl, count, "FreeLibrary");
    const win32_api_fn_t fn_getproc = find_api(tbl, count, "GetProcAddress");
    uint16_t w_name[64];
    uint64_t mod_args[1];

    mod_args[0] = (uint64_t)(uintptr_t)"KERNEL32.DLL";
    const uint64_t h_k32 = fn_load_a(mod_args);
    CHECK(h_k32 != 0ULL, 68);
    mod_args[0] = (uint64_t)(uintptr_t)"kernel32";
    CHECK(fn_load_a(mod_args) == h_k32, 69);
    mod_args[0] = (uint64_t)(uintptr_t)"C:\\Windows\\System32\\KERNEL32.DLL";
    CHECK(fn_load_a(mod_args) == h_k32, 70);
    mod_args[0] = (uint64_t)(uintptr_t)"user32.dll";
    const uint64_t h_user32 = fn_load_a(mod_args);
    CHECK(h_user32 != 0ULL && h_user32 != h_k32, 71);
    mod_args[0] = (uint64_t)(uintptr_t)"missing.dll";
    CHECK(fn_load_a(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 72);
    mod_args[0] = 0ULL;
    CHECK(fn_load_a(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 73);

    widen_ascii("KERNEL32.DLL", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_load_w(mod_args) == h_k32, 74);
    widen_ascii("user32", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_load_w(mod_args) == h_user32, 75);
    widen_ascii("kernel32", w_name, 64U);
    w_name[8] = 0x00E9U;
    w_name[9] = 0U;
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_load_w(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 76);
    mod_args[0] = 0ULL;
    CHECK(fn_load_w(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 77);

    uint64_t gp_api_args[2] = { h_k32, (uint64_t)(uintptr_t)"GetCurrentProcessId" };
    const uint64_t p_getpid = fn_getproc(gp_api_args);
    CHECK(p_getpid != 0ULL, 78);
    int resolve_error = 1;
    void *direct_thunk = win32_resolve_import(&rt, "kernel32.dll", "GetCurrentProcessId", 0ULL, &resolve_error);
    CHECK(direct_thunk != NULL && resolve_error == 0 && p_getpid == (uint64_t)(uintptr_t)direct_thunk, 79);
    gp_api_args[1] = (uint64_t)(uintptr_t)"getcurrentprocessid";
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_PROC_NOT_FOUND, 80);
    gp_api_args[1] = (uint64_t)(uintptr_t)"NoSuchExport";
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_PROC_NOT_FOUND, 81);
    gp_api_args[0] = h_user32;
    gp_api_args[1] = (uint64_t)(uintptr_t)"GetCurrentProcessId";
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_PROC_NOT_FOUND, 82);
    gp_api_args[1] = (uint64_t)(uintptr_t)"CreateWindowExA";
    CHECK(fn_getproc(gp_api_args) != 0ULL, 83);
    gp_api_args[0] = 0x140000000ULL;
    gp_api_args[1] = (uint64_t)(uintptr_t)"TlsAlloc";
    /* Exe exports are not DLL exports: no search-all substitution. */
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_PROC_NOT_FOUND, 84);
    gp_api_args[0] = 0ULL;
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 85);
    gp_api_args[0] = 0xDEADBEEFULL;
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 86);
    gp_api_args[0] = h_k32;
    gp_api_args[1] = 0ULL;
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 87);
    gp_api_args[1] = 1ULL;
    CHECK(fn_getproc(gp_api_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_PROC_NOT_FOUND, 88);

    mod_args[0] = h_k32;
    CHECK(fn_free_lib(mod_args) == WIN32_TRUE, 89);
    mod_args[0] = 0x140000000ULL;
    CHECK(fn_free_lib(mod_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 90);
    mod_args[0] = 0ULL;
    CHECK(fn_free_lib(mod_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 91);
    mod_args[0] = 0xDEADBEEFULL;
    CHECK(fn_free_lib(mod_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 92);

    /* Module lifecycle: loaded state, paths, double-free. */
    const win32_api_fn_t fn_gma = find_api(tbl, count, "GetModuleHandleA");
    const win32_api_fn_t fn_gmw2 = find_api(tbl, count, "GetModuleHandleW");
    const win32_api_fn_t fn_gmfa = find_api(tbl, count, "GetModuleFileNameA");
    const win32_api_fn_t fn_gmfw = find_api(tbl, count, "GetModuleFileNameW");
    CHECK(fn_gma != NULL && fn_gmw2 != NULL && fn_gmfa != NULL && fn_gmfw != NULL, 1300);
    mod_args[0] = (uint64_t)(uintptr_t)"kernel32.dll";
    CHECK(fn_gma(mod_args) == h_k32, 1301);
    mod_args[0] = (uint64_t)(uintptr_t)"user32";
    CHECK(fn_gma(mod_args) == h_user32, 1302);
    mod_args[0] = (uint64_t)(uintptr_t)"gdi32.dll";
    CHECK(fn_gma(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 1303);
    widen_ascii("gdi32.dll", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_gmw2(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 1304);
    mod_args[0] = (uint64_t)(uintptr_t)"C:\\evil\\kernel32.dll";
    CHECK(fn_gma(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 1305);
    mod_args[0] = (uint64_t)(uintptr_t)"extra.exe";
    CHECK(fn_gma(mod_args) == 0x140000000ULL, 1306);
    mod_args[0] = (uint64_t)(uintptr_t)"C:\\apps\\extra.exe";
    CHECK(fn_gma(mod_args) == 0x140000000ULL, 1307);
    mod_args[0] = 0ULL;
    CHECK(fn_gma(mod_args) == 0x140000000ULL, 1308);
    char mod_path[64];
    uint64_t gmf_args[3] = { h_k32, (uint64_t)(uintptr_t)mod_path, (uint64_t)sizeof(mod_path) };
    CHECK(fn_gmfa(gmf_args) == 32ULL, 1309);
    CHECK(strcmp(mod_path, "C:\\Windows\\System32\\kernel32.dll") == 0, 1310);
    uint16_t mod_path_w[64];
    gmf_args[1] = (uint64_t)(uintptr_t)mod_path_w;
    gmf_args[2] = 64ULL;
    CHECK(fn_gmfw(gmf_args) == 32ULL &&
          wide_equals_ascii(mod_path_w, "C:\\Windows\\System32\\kernel32.dll"), 1311);
    gmf_args[0] = 0xDEADBEEFULL;
    gmf_args[1] = (uint64_t)(uintptr_t)mod_path;
    gmf_args[2] = (uint64_t)sizeof(mod_path);
    CHECK(fn_gmfa(gmf_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1312);
    mod_args[0] = (uint64_t)(uintptr_t)"C:\\evil\\user32.dll";
    CHECK(fn_load_a(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 1313);
    mod_args[0] = (uint64_t)(uintptr_t)"C:/Windows/System32/user32.dll";
    CHECK(fn_load_a(mod_args) == h_user32, 1314);
    mod_args[0] = (uint64_t)(uintptr_t)"msvcrt.dll";
    const uint64_t h_msvcrt = fn_load_a(mod_args);
    CHECK(h_msvcrt != 0ULL && h_msvcrt != h_k32 && h_msvcrt != h_user32, 1315);
    gp_api_args[0] = h_msvcrt;
    gp_api_args[1] = (uint64_t)(uintptr_t)"malloc";
    CHECK(fn_getproc(gp_api_args) != 0ULL, 1316);
    mod_args[0] = h_msvcrt;
    CHECK(fn_free_lib(mod_args) == WIN32_TRUE, 1317);
    CHECK(fn_free_lib(mod_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1318);
    mod_args[0] = (uint64_t)(uintptr_t)"msvcrt.dll";
    CHECK(fn_gma(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 1319);
    gp_api_args[0] = h_msvcrt;
    gp_api_args[1] = (uint64_t)(uintptr_t)"malloc";
    CHECK(fn_getproc(gp_api_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1320);
    gmf_args[0] = h_msvcrt;
    CHECK(fn_gmfa(gmf_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1321);
    uint16_t long_name[160];
    widen_ascii("kernel32.dll", long_name, 160U);
    for (size_t i = 12U; i < 140U; ++i) {
        long_name[i] = (uint16_t)'x';
    }
    long_name[140] = 0U;
    mod_args[0] = (uint64_t)(uintptr_t)long_name;
    CHECK(fn_load_w(mod_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 1322);

    /* Heap flags and in-place realloc. */
    const win32_api_fn_t fn_heap_alloc = find_api(tbl, count, "HeapAlloc");
    const win32_api_fn_t fn_heap_realloc = find_api(tbl, count, "HeapReAlloc");
    const win32_api_fn_t fn_heap_free = find_api(tbl, count, "HeapFree");
    const win32_api_fn_t fn_get_heap = find_api(tbl, count, "GetProcessHeap");
    CHECK(fn_heap_alloc != NULL && fn_heap_realloc != NULL &&
          fn_heap_free != NULL && fn_get_heap != NULL, 1400);
    const uint64_t heap = fn_get_heap(NULL);
    CHECK(heap != 0ULL, 1401);
    uint64_t heap_args[4] = { heap, 0x80000000ULL, 64ULL, 0ULL };
    CHECK(fn_heap_alloc(heap_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1402);
    heap_args[1] = WIN32_HEAP_GENERATE_EXCEPTIONS;
    CHECK(fn_heap_alloc(heap_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1403);
    heap_args[1] = WIN32_HEAP_ZERO_MEMORY;
    heap_args[2] = 32ULL;
    uint8_t *hp = (uint8_t *)(uintptr_t)fn_heap_alloc(heap_args);
    CHECK(hp != NULL && hp[0] == 0U && hp[31] == 0U, 1404);
    hp[0] = 0xABU;
    heap_args[1] = WIN32_HEAP_REALLOC_IN_PLACE_ONLY;
    heap_args[2] = (uint64_t)(uintptr_t)hp;
    heap_args[3] = 4096ULL;
    CHECK(fn_heap_realloc(heap_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_NOT_ENOUGH_MEMORY, 1405);
    CHECK(hp[0] == 0xABU, 1406);
    heap_args[1] = WIN32_HEAP_ZERO_MEMORY;
    heap_args[3] = 128ULL;
    uint8_t *hr = (uint8_t *)(uintptr_t)fn_heap_realloc(heap_args);
    CHECK(hr != NULL && hr[0] == 0xABU && hr[127] == 0U, 1407);
    heap_args[1] = WIN32_HEAP_ZERO_MEMORY;
    heap_args[2] = (uint64_t)(uintptr_t)hr;
    CHECK(fn_heap_free(heap_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1408);
    heap_args[1] = 0ULL;
    CHECK(fn_heap_free(heap_args) == WIN32_TRUE, 1409);
    CHECK(fn_heap_free(heap_args) == WIN32_FALSE, 1410);

    /* Global moveable handle and lock count. */
    ga_args[0] = WIN32_GMEM_MOVEABLE | WIN32_GMEM_ZEROINIT;
    ga_args[1] = 64ULL;
    const uint64_t hglob = fn_galloc(ga_args);
    CHECK(hglob != 0ULL, 1411);
    gp_args[0] = hglob;
    uint8_t *gptr = (uint8_t *)(uintptr_t)fn_glock(gp_args);
    CHECK(gptr != NULL && (uint64_t)(uintptr_t)gptr != hglob, 1412);
    CHECK(gptr[0] == 0U && gptr[63] == 0U, 1413);
    gptr[0] = 0xCDU;
    CHECK(fn_glock(gp_args) == (uint64_t)(uintptr_t)gptr, 1414);
    CHECK(fn_gunlock(gp_args) == WIN32_TRUE, 1415);
    gr_args[0] = hglob;
    gr_args[1] = 128ULL;
    gr_args[2] = WIN32_GMEM_ZEROINIT;
    CHECK(fn_grealloc(gr_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1416);
    CHECK(fn_gunlock(gp_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1417);
    CHECK(fn_gunlock(gp_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_NOT_LOCKED, 1418);
    gr_args[2] = WIN32_GMEM_MOVEABLE | WIN32_GMEM_ZEROINIT;
    CHECK(fn_grealloc(gr_args) == hglob, 1419);
    gptr = (uint8_t *)(uintptr_t)fn_glock(gp_args);
    CHECK(gptr != NULL && gptr[0] == 0xCDU && gptr[127] == 0U, 1420);
    CHECK(fn_gunlock(gp_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1421);
    CHECK(fn_gfree(gp_args) == 0ULL, 1422);
    CHECK(fn_gfree(gp_args) == hglob &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1423);
    CHECK(fn_glock(gp_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1424);
    gp_args[0] = 0xDEADBEEFULL;
    CHECK(fn_glock(gp_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1425);
    CHECK(fn_gunlock(gp_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1426);
    CHECK(fn_gfree(gp_args) == 0xDEADBEEFULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 1427);
    ga_args[0] = 0x8000ULL;
    ga_args[1] = 64ULL;
    CHECK(fn_galloc(ga_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1428);

    /* Local moveable shares the same object model. */
    const win32_api_fn_t fn_llock2 = find_api(tbl, count, "LocalLock");
    const win32_api_fn_t fn_lunlock2 = find_api(tbl, count, "LocalUnlock");
    CHECK(fn_llock2 != NULL && fn_lunlock2 != NULL, 1429);
    la_args[0] = WIN32_LMEM_MOVEABLE | WIN32_LMEM_ZEROINIT;
    la_args[1] = 32ULL;
    const uint64_t hloc = fn_lalloc(la_args);
    CHECK(hloc != 0ULL, 1430);
    lp_args[0] = hloc;
    uint8_t *lptr2 = (uint8_t *)(uintptr_t)fn_llock2(lp_args);
    CHECK(lptr2 != NULL && (uint64_t)(uintptr_t)lptr2 != hloc &&
          lptr2[0] == 0U && lptr2[31] == 0U, 1431);
    CHECK(fn_lunlock2(lp_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1432);
    CHECK(fn_lfree(lp_args) == 0ULL, 1433);

    /* Critical section state and pointer encoding. */
    const win32_api_fn_t fn_cs_init_spin =
        find_api(tbl, count, "InitializeCriticalSectionAndSpinCount");
    const win32_api_fn_t fn_cs_init_ex =
        find_api(tbl, count, "InitializeCriticalSectionEx");
    const win32_api_fn_t fn_cs_enter = find_api(tbl, count, "EnterCriticalSection");
    const win32_api_fn_t fn_cs_leave = find_api(tbl, count, "LeaveCriticalSection");
    const win32_api_fn_t fn_cs_try = find_api(tbl, count, "TryEnterCriticalSection");
    const win32_api_fn_t fn_cs_delete = find_api(tbl, count, "DeleteCriticalSection");
    const win32_api_fn_t fn_cs_spin =
        find_api(tbl, count, "SetCriticalSectionSpinCount");
    CHECK(fn_cs_init_spin != NULL && fn_cs_init_ex != NULL &&
          fn_cs_enter != NULL && fn_cs_leave != NULL && fn_cs_try != NULL &&
          fn_cs_delete != NULL && fn_cs_spin != NULL, 1500);
    uint64_t cs2[5] = { 0ULL };
    uint64_t cs2_args[3] = { (uint64_t)(uintptr_t)cs2, 77ULL, 0ULL };
    CHECK(fn_cs_init_spin(cs2_args) == WIN32_TRUE, 1501);
    cs2_args[1] = 99ULL;
    CHECK(fn_cs_spin(cs2_args) == 77ULL, 1502);
    cs2_args[1] = 5ULL;
    CHECK(fn_cs_spin(cs2_args) == 99ULL, 1503);
    CHECK(fn_cs_enter(cs2_args) == 0ULL, 1504);
    CHECK(fn_cs_try(cs2_args) == WIN32_TRUE, 1505); /* recursive */
    CHECK(fn_cs_leave(cs2_args) == 0ULL, 1506);
    CHECK(fn_cs_leave(cs2_args) == 0ULL, 1507);
    CHECK(fn_cs_leave(cs2_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1508);
    CHECK(fn_cs_delete(cs2_args) == 0ULL, 1509);
    CHECK(fn_cs_enter(cs2_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1510);
    CHECK(fn_cs_try(cs2_args) == WIN32_FALSE, 1511);
    cs2_args[1] = 0ULL;
    CHECK(fn_cs_init_spin(cs2_args) == WIN32_TRUE, 1512);
    CHECK(fn_cs_enter(cs2_args) == 0ULL, 1513);
    CHECK(fn_cs_delete(cs2_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1514);
    CHECK(fn_cs_leave(cs2_args) == 0ULL, 1515);
    CHECK(fn_cs_delete(cs2_args) == 0ULL, 1516);
    cs2_args[0] = 0ULL;
    CHECK(fn_cs_enter(cs2_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1517);
    CHECK(fn_cs_try(cs2_args) == WIN32_FALSE, 1518);
    CHECK(fn_cs_spin(cs2_args) == 0ULL &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1519);
    CHECK(fn_cs_init_spin(cs2_args) == WIN32_FALSE, 1520);
    cs2_args[0] = (uint64_t)(uintptr_t)cs2;
    cs2_args[2] = 1ULL;
    CHECK(fn_cs_init_ex(cs2_args) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1521);
    ptr_args[0] = 0ULL;
    const uint64_t encoded_null = find_api(tbl, count, "EncodePointer")(ptr_args);
    CHECK(encoded_null != 0ULL, 1522);
    ptr_args[0] = encoded_null;
    CHECK(find_api(tbl, count, "DecodePointer")(ptr_args) == 0ULL, 1523);

    /* ---- Batch #1: environment & Unicode bootstrap ---- */
    const win32_api_fn_t fn_env_strings = find_api(tbl, count, "GetEnvironmentStringsW");
    const win32_api_fn_t fn_free_env = find_api(tbl, count, "FreeEnvironmentStringsW");
    const win32_api_fn_t fn_getenv_a = find_api(tbl, count, "GetEnvironmentVariableA");
    const win32_api_fn_t fn_getenv_w = find_api(tbl, count, "GetEnvironmentVariableW");
    const win32_api_fn_t fn_gmw = find_api(tbl, count, "GetModuleHandleW");

    widen_ascii("extra.exe", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_gmw(mod_args) == 0x140000000ULL, 93);
    widen_ascii("EXTRA.EXE", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_gmw(mod_args) == 0x140000000ULL, 94);
    widen_ascii("C:\\apps\\extra.exe", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_gmw(mod_args) == 0x140000000ULL, 95);
    mod_args[0] = 0ULL;
    CHECK(fn_gmw(mod_args) == 0x140000000ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 96);
    widen_ascii("kernel32", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_gmw(mod_args) == h_k32, 97);
    widen_ascii("nope.dll", w_name, 64U);
    mod_args[0] = (uint64_t)(uintptr_t)w_name;
    CHECK(fn_gmw(mod_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_MOD_NOT_FOUND, 98);

    const uint16_t *env_block = (const uint16_t *)(uintptr_t)fn_env_strings(NULL);
    CHECK(env_block != NULL, 99);
    size_t env_len = 0U;
    while (env_len < 512U && !(env_block[env_len] == 0U && env_block[env_len + 1U] == 0U)) {
        ++env_len;
    }
    CHECK(env_len > 0U && env_len < 512U, 100);
    uint64_t env_args[1] = { (uint64_t)(uintptr_t)env_block };
    CHECK(fn_free_env(env_args) == WIN32_TRUE, 101);
    env_args[0] = 0ULL;
    CHECK(fn_free_env(env_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 102);
    uint16_t bogus_env[2] = { 0U, 0U };
    env_args[0] = (uint64_t)(uintptr_t)bogus_env;
    CHECK(fn_free_env(env_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 103);

    char env_buf[64];
    uint64_t env_a_args[3] = {
        (uint64_t)(uintptr_t)"PATH", (uint64_t)(uintptr_t)env_buf, (uint64_t)sizeof(env_buf)
    };
    CHECK(fn_getenv_a(env_a_args) == 19ULL, 104);
    CHECK(strcmp(env_buf, "C:\\Windows\\System32") == 0, 105);
    CHECK(win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 106);
    env_a_args[0] = (uint64_t)(uintptr_t)"path";
    CHECK(fn_getenv_a(env_a_args) == 19ULL, 107);
    char env_small[4];
    env_a_args[0] = (uint64_t)(uintptr_t)"PATH";
    env_a_args[1] = (uint64_t)(uintptr_t)env_small;
    env_a_args[2] = (uint64_t)sizeof(env_small);
    CHECK(fn_getenv_a(env_a_args) == 20ULL, 108);
    CHECK(win32_get_last_error(&rt) == WIN32_ERROR_INSUFFICIENT_BUFFER, 109);
    env_a_args[1] = 0ULL;
    env_a_args[2] = 0ULL;
    CHECK(fn_getenv_a(env_a_args) == 20ULL, 110);
    env_a_args[0] = (uint64_t)(uintptr_t)"HADEED_NO_SUCH_VARIABLE";
    env_a_args[1] = (uint64_t)(uintptr_t)env_buf;
    env_a_args[2] = (uint64_t)sizeof(env_buf);
    CHECK(fn_getenv_a(env_a_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ENVVAR_NOT_FOUND, 111);
    env_a_args[0] = 0ULL;
    CHECK(fn_getenv_a(env_a_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 112);
    env_a_args[0] = (uint64_t)(uintptr_t)"PATH";
    env_a_args[1] = 0ULL;
    env_a_args[2] = 8ULL;
    CHECK(fn_getenv_a(env_a_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 113);

    uint16_t env_wbuf[64];
    widen_ascii("PATH", w_name, 64U);
    uint64_t env_w_args[3] = {
        (uint64_t)(uintptr_t)w_name, (uint64_t)(uintptr_t)env_wbuf, 64ULL
    };
    CHECK(fn_getenv_w(env_w_args) == 19ULL, 114);
    CHECK(wide_equals_ascii(env_wbuf, "C:\\Windows\\System32"), 115);
    env_w_args[2] = 4ULL;
    CHECK(fn_getenv_w(env_w_args) == 20ULL, 116);
    CHECK(win32_get_last_error(&rt) == WIN32_ERROR_INSUFFICIENT_BUFFER, 117);
    env_w_args[1] = 0ULL;
    env_w_args[2] = 0ULL;
    CHECK(fn_getenv_w(env_w_args) == 20ULL, 118);
    widen_ascii("HADEED_NO_SUCH_VARIABLE", w_name, 64U);
    env_w_args[0] = (uint64_t)(uintptr_t)w_name;
    env_w_args[1] = (uint64_t)(uintptr_t)env_wbuf;
    env_w_args[2] = 64ULL;
    CHECK(fn_getenv_w(env_w_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ENVVAR_NOT_FOUND, 119);
    env_w_args[0] = 0ULL;
    CHECK(fn_getenv_w(env_w_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 120);
    widen_ascii("PATH", w_name, 64U);
    env_w_args[0] = (uint64_t)(uintptr_t)w_name;
    env_w_args[1] = 0ULL;
    env_w_args[2] = 8ULL;
    CHECK(fn_getenv_w(env_w_args) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 121);

    /* ---- Batch #1: handle types and console ---- */
    const win32_api_fn_t fn_getstd = find_api(tbl, count, "GetStdHandle");
    const win32_api_fn_t fn_filetype = find_api(tbl, count, "GetFileType");
    const win32_api_fn_t fn_createfile = find_api(tbl, count, "CreateFileA");
    const win32_api_fn_t fn_close = find_api(tbl, count, "CloseHandle");
    const win32_api_fn_t fn_getcm = find_api(tbl, count, "GetConsoleMode");
    const win32_api_fn_t fn_setcm = find_api(tbl, count, "SetConsoleMode");
    const win32_api_fn_t fn_wca = find_api(tbl, count, "WriteConsoleA");
    const win32_api_fn_t fn_wcw = find_api(tbl, count, "WriteConsoleW");

    uint64_t std_args[1] = { WIN32_STD_OUTPUT_HANDLE };
    const uint64_t h_stdout = fn_getstd(std_args);
    std_args[0] = WIN32_STD_ERROR_HANDLE;
    const uint64_t h_stderr = fn_getstd(std_args);
    uint64_t ft_type_args[1] = { h_stdout };
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_CHAR, 122);
    ft_type_args[0] = h_stderr;
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_CHAR, 123);
    std_args[0] = WIN32_STD_INPUT_HANDLE;
    ft_type_args[0] = fn_getstd(std_args);
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_CHAR, 124);

    uint64_t cf_args[7] = {
        (uint64_t)(uintptr_t)"fixture.bin", WIN32_GENERIC_READ, 0ULL, 0ULL,
        WIN32_OPEN_EXISTING, 0ULL, 0ULL
    };
    const uint64_t h_file = fn_createfile(cf_args);
    CHECK(h_file != WIN32_INVALID_HANDLE_VALUE, 125);
    ft_type_args[0] = h_file;
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_DISK, 126);
    uint64_t close_args[1] = { h_file };
    CHECK(fn_close(close_args) == WIN32_TRUE, 127);
    ft_type_args[0] = h_file;
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_UNKNOWN, 128);
    ft_type_args[0] = 0ULL;
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_UNKNOWN, 129);
    ft_type_args[0] = WIN32_INVALID_HANDLE_VALUE;
    CHECK(fn_filetype(ft_type_args) == WIN32_FILE_TYPE_UNKNOWN, 130);

    /* CreateFileA access/share/flags/disposition enforcement. */
    const win32_api_fn_t fn_readfile = find_api(tbl, count, "ReadFile");
    CHECK(fn_readfile != NULL, 900);
    uint64_t cf_enf[7] = {
        (uint64_t)(uintptr_t)"fixture.bin", WIN32_GENERIC_READ, 0ULL, 0ULL,
        WIN32_OPEN_EXISTING, 0ULL, 0ULL
    };
    const uint64_t h_enf_first = fn_createfile(cf_enf);
    CHECK(h_enf_first != WIN32_INVALID_HANDLE_VALUE, 901);
    /* First handle granted no sharing: second read open must conflict. */
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_SHARING_VIOLATION, 902);
    close_args[0] = h_enf_first;
    CHECK(fn_close(close_args) == WIN32_TRUE, 903);
    /* Both sides share read: second open with specific right succeeds. */
    cf_enf[2] = WIN32_FILE_SHARE_READ;
    const uint64_t h_enf_a = fn_createfile(cf_enf);
    CHECK(h_enf_a != WIN32_INVALID_HANDLE_VALUE, 904);
    cf_enf[1] = WIN32_FILE_READ_DATA;
    const uint64_t h_enf_b = fn_createfile(cf_enf);
    CHECK(h_enf_b != WIN32_INVALID_HANDLE_VALUE, 905);
    uint8_t enf_buf[4] = { 0U, 0U, 0U, 0U };
    uint32_t enf_n = 0U;
    uint64_t enf_rd[5] = {
        h_enf_b, (uint64_t)(uintptr_t)enf_buf, 4ULL,
        (uint64_t)(uintptr_t)&enf_n, 0ULL
    };
    CHECK(fn_readfile(enf_rd) == WIN32_TRUE && enf_n == 4U &&
          memcmp(enf_buf, "PE64", 4U) == 0, 906);
    close_args[0] = h_enf_a;
    CHECK(fn_close(close_args) == WIN32_TRUE, 907);
    close_args[0] = h_enf_b;
    CHECK(fn_close(close_args) == WIN32_TRUE, 908);
    /* Write-ish access bits are denied, not silently dropped. */
    cf_enf[1] = WIN32_FILE_WRITE_DATA;
    cf_enf[2] = WIN32_FILE_SHARE_READ | WIN32_FILE_SHARE_WRITE;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 909); /* no file_write hook */
    cf_enf[1] = WIN32_GENERIC_ALL;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 910);
    cf_enf[1] = WIN32_DELETE;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 911);
    cf_enf[1] = 0x00008000U; /* unknown access bit */
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 912);
    /* Zero access opens for query only; ReadFile must refuse. */
    cf_enf[1] = 0ULL;
    cf_enf[2] = WIN32_FILE_SHARE_READ;
    const uint64_t h_enf_zero = fn_createfile(cf_enf);
    CHECK(h_enf_zero != WIN32_INVALID_HANDLE_VALUE, 913);
    enf_rd[0] = h_enf_zero;
    enf_n = 99U;
    CHECK(fn_readfile(enf_rd) == WIN32_FALSE &&
          win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 914);
    close_args[0] = h_enf_zero;
    CHECK(fn_close(close_args) == WIN32_TRUE, 915);
    /* Overlapped flag is not silently ignored. */
    cf_enf[1] = WIN32_GENERIC_READ;
    cf_enf[5] = WIN32_FILE_FLAG_OVERLAPPED;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 916);
    cf_enf[5] = 0ULL;
    /* OPEN_ALWAYS on existing file: opens, last error ALREADY_EXISTS. */
    cf_enf[4] = WIN32_OPEN_ALWAYS;
    const uint64_t h_enf_oa = fn_createfile(cf_enf);
    CHECK(h_enf_oa != WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 917);
    close_args[0] = h_enf_oa;
    CHECK(fn_close(close_args) == WIN32_TRUE, 918);
    /* CREATE_NEW on existing file: FILE_EXISTS. */
    cf_enf[4] = WIN32_CREATE_NEW;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_FILE_EXISTS, 919);
    /* CREATE_NEW/OPEN_ALWAYS on missing file would create: denied. */
    cf_enf[0] = (uint64_t)(uintptr_t)"missing.bin";
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 920);
    cf_enf[4] = WIN32_OPEN_ALWAYS;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 921);
    /* Invalid disposition and unknown share bit. */
    cf_enf[0] = (uint64_t)(uintptr_t)"fixture.bin";
    cf_enf[4] = 99ULL;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 922);
    cf_enf[4] = WIN32_OPEN_EXISTING;
    cf_enf[2] = 0x8ULL;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 923);
    cf_enf[2] = WIN32_FILE_SHARE_READ;
    /* Security descriptor (ACL) is not silently ignored. */
    struct {
        uint32_t n_length; uint32_t reserved0; uint64_t sd;
        int32_t inherit; uint32_t reserved1;
    } enf_sa = { 24U, 0U, 0x1234ULL, 0, 0U };
    cf_enf[3] = (uint64_t)(uintptr_t)&enf_sa;
    CHECK(fn_createfile(cf_enf) == WIN32_INVALID_HANDLE_VALUE &&
          win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 924);
    cf_enf[3] = 0ULL;

    uint32_t mode = 0U;
    uint64_t cm_args[2] = { h_stdout, (uint64_t)(uintptr_t)&mode };
    CHECK(fn_getcm(cm_args) == WIN32_TRUE, 131);
    CHECK(mode == (WIN32_ENABLE_PROCESSED_OUTPUT | WIN32_ENABLE_WRAP_AT_EOL_OUTPUT), 132);
    cm_args[1] = 0x7ULL;
    CHECK(fn_setcm(cm_args) == WIN32_TRUE, 133);
    cm_args[1] = (uint64_t)(uintptr_t)&mode;
    CHECK(fn_getcm(cm_args) == WIN32_TRUE && mode == 0x7U, 134);
    /* Input is always by the line and echoed: turning that off is refused. */
    {
        const uint64_t in[1] = { (uint64_t)WIN32_STD_INPUT_HANDLE };
        uint64_t set[2] = { find_api(tbl, count, "GetStdHandle")(in), 0x3ULL };
        CHECK(fn_setcm(set) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 1341);
        CHECK(fn_getcm(cm_args) == WIN32_TRUE && mode == 0x7U, 1342);
        set[1] = 0x7ULL;
        CHECK(fn_setcm(set) == WIN32_TRUE, 1343);
    }
    cm_args[0] = 0ULL;
    CHECK(fn_getcm(cm_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 135);
    cm_args[0] = h_stdout;
    cm_args[1] = 0ULL;
    CHECK(fn_getcm(cm_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 136);
    cm_args[0] = 0ULL;
    cm_args[1] = 0x3ULL;
    CHECK(fn_setcm(cm_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 137);
    cm_args[0] = h_stdout;
    cm_args[1] = 0x80000000ULL;
    CHECK(fn_setcm(cm_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 138);

    static const char msg_a[] = "hello";
    uint32_t written = 0U;
    uint64_t wc_args[5] = {
        h_stdout, (uint64_t)(uintptr_t)msg_a, 5ULL, (uint64_t)(uintptr_t)&written, 0ULL
    };
    g_console_capture_len = 0U;
    g_console_capture[0] = '\0';
    g_console_capture_stderr = -1;
    CHECK(fn_wca(wc_args) == WIN32_TRUE, 139);
    CHECK(written == 5U && g_console_capture_len == 5U && g_console_capture_stderr == 0 &&
          memcmp(g_console_capture, "hello", 5U) == 0, 140);
    wc_args[0] = h_stderr;
    written = 0U;
    g_console_capture_stderr = -1;
    CHECK(fn_wca(wc_args) == WIN32_TRUE, 141);
    CHECK(written == 5U && g_console_capture_stderr == 1, 142);
    wc_args[0] = h_stdout;
    wc_args[1] = 0ULL;
    wc_args[2] = 1ULL;
    CHECK(fn_wca(wc_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 143);
    wc_args[0] = 0ULL;
    wc_args[1] = (uint64_t)(uintptr_t)msg_a;
    CHECK(fn_wca(wc_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 144);
    wc_args[0] = h_stdout;
    wc_args[1] = 0ULL;
    wc_args[2] = 0ULL;
    written = 99U;
    CHECK(fn_wca(wc_args) == WIN32_TRUE && written == 0U, 145);

    uint16_t wmsg[4];
    wmsg[0] = (uint16_t)'H';
    wmsg[1] = (uint16_t)'i';
    wmsg[2] = 0x20ACU;
    wmsg[3] = 0U;
    wc_args[0] = h_stdout;
    wc_args[1] = (uint64_t)(uintptr_t)wmsg;
    wc_args[2] = 3ULL;
    wc_args[3] = (uint64_t)(uintptr_t)&written;
    written = 0U;
    g_console_capture_len = 0U;
    g_console_capture[0] = '\0';
    CHECK(fn_wcw(wc_args) == WIN32_TRUE, 146);
    CHECK(written == 3U && g_console_capture_len == 5U &&
          memcmp(g_console_capture, "Hi\xE2\x82\xAC", 5U) == 0, 147);
    /* A surrogate pair is one character, also across the console's chunks. */
    static uint16_t wlong[600];
    for (size_t i = 0U; i < 600U; i += 2U) {
        wlong[i] = 0xD83DU;
        wlong[i + 1U] = 0xDE00U;
    }
    for (uint32_t odd = 0U; odd < 2U; ++odd) {
        g_console_bytes = 0U;
        g_console_bad = 0U;
        wc_args[1] = (uint64_t)(uintptr_t)(wlong + 0U);
        wc_args[2] = 600ULL;
        if (odd != 0U) wlong[0] = wlong[1] = (uint16_t)'a';
        CHECK(fn_wcw(wc_args) == WIN32_TRUE && written == 600U && g_console_bad == 0U &&
              g_console_bytes == (odd != 0U ? 299U * 4U + 2U : 1200U), 1471);
    }
    wc_args[1] = 0ULL;
    wc_args[2] = 1ULL;
    CHECK(fn_wcw(wc_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 148);
    wc_args[0] = 0ULL;
    wc_args[1] = (uint64_t)(uintptr_t)wmsg;
    wc_args[2] = 3ULL;
    CHECK(fn_wcw(wc_args) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 149);
    wc_args[0] = h_stdout;
    wc_args[1] = 0ULL;
    wc_args[2] = 0ULL;
    written = 7U;
    CHECK(fn_wcw(wc_args) == WIN32_TRUE && written == 0U, 150);

    /* Console input: cooked line, pending remainder, EOF, honesty. */
    {
        const win32_api_fn_t fn_rca = find_api(tbl, count, "ReadConsoleA");
        const win32_api_fn_t fn_rcw = find_api(tbl, count, "ReadConsoleW");
        const win32_api_fn_t fn_readfile = find_api(tbl, count, "ReadFile");
        const win32_api_fn_t fn_writefile = find_api(tbl, count, "WriteFile");
        uint64_t stdin_args[1] = { (uint64_t)WIN32_STD_INPUT_HANDLE };
        const uint64_t h_stdin = fn_getstd(stdin_args);
        char rbuf[32];
        uint16_t wrbuf[16];
        uint32_t got = 99U;
        uint64_t rc_args[5] = { h_stdin, (uint64_t)(uintptr_t)rbuf, 2ULL,
                                (uint64_t)(uintptr_t)&got, 0ULL };
        CHECK(fn_rca != NULL && fn_rcw != NULL && fn_readfile != NULL &&
              fn_writefile != NULL, 900);
        g_test_input = "hi\nbye\n";
        g_test_input_pos = 0U;
        CHECK(fn_rca(rc_args) == WIN32_TRUE && got == 2U &&
              memcmp(rbuf, "hi", 2U) == 0, 901);
        rc_args[2] = 16ULL;
        CHECK(fn_rca(rc_args) == WIN32_TRUE && got == 2U &&
              memcmp(rbuf, "\r\n", 2U) == 0, 902);
        CHECK(fn_rca(rc_args) == WIN32_TRUE && got == 5U &&
              memcmp(rbuf, "bye\r\n", 5U) == 0, 903);
        CHECK(fn_rca(rc_args) == WIN32_TRUE && got == 0U, 904);
        rc_args[0] = h_stdout;
        CHECK(fn_rca(rc_args) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 905);
        g_test_input = "ok\n";
        g_test_input_pos = 0U;
        rc_args[0] = h_stdin;
        rc_args[1] = (uint64_t)(uintptr_t)wrbuf;
        CHECK(fn_rcw(rc_args) == WIN32_TRUE && got == 4U && wrbuf[0] == 'o' &&
              wrbuf[1] == 'k' && wrbuf[2] == '\r' && wrbuf[3] == '\n', 906);
        g_test_input = "file\n";
        g_test_input_pos = 0U;
        rc_args[1] = (uint64_t)(uintptr_t)rbuf;
        rc_args[2] = 3ULL;
        CHECK(fn_readfile(rc_args) == WIN32_TRUE && got == 3U &&
              memcmp(rbuf, "fil", 3U) == 0, 907);
        rc_args[2] = 16ULL;
        CHECK(fn_readfile(rc_args) == WIN32_TRUE && got == 3U &&
              memcmp(rbuf, "e\r\n", 3U) == 0, 908);
        CHECK(fn_readfile(rc_args) == WIN32_TRUE && got == 0U, 909);
        g_test_hooks.console_read = NULL;
        CHECK(fn_rca(rc_args) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 910);
        g_test_hooks.console_read = test_console_read;
        g_test_hooks.console_write = NULL;
        wc_args[0] = h_stdout;
        wc_args[1] = (uint64_t)(uintptr_t)msg_a;
        wc_args[2] = 5ULL;
        wc_args[3] = (uint64_t)(uintptr_t)&written;
        written = 99U;
        CHECK(fn_wca(wc_args) == WIN32_FALSE && written == 0U &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 911);
        CHECK(fn_writefile(wc_args) == WIN32_FALSE && written == 0U &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 912);
        g_test_hooks.console_write = test_console_write;
    }

    /* Imports a stock MinGW program makes before main(): found by building
     * one and listing what the shim lacked. */
    {
        const win32_api_fn_t fn_sleep = find_api(tbl, count, "Sleep");
        const win32_api_fn_t fn_seh = find_api(tbl, count, "SetUnhandledExceptionFilter");
        const win32_api_fn_t fn_dbcs = find_api(tbl, count, "IsDBCSLeadByteEx");
        const win32_api_fn_t fn_mb2w = find_api(tbl, count, "MultiByteToWideChar");
        const win32_api_fn_t fn_w2mb = find_api(tbl, count, "WideCharToMultiByte");
        CHECK(fn_sleep != NULL && fn_seh != NULL && fn_dbcs != NULL && fn_mb2w != NULL && fn_w2mb != NULL, 151);

        /* Sleep moves the platform clock by at least the time asked. */
        const uint64_t before = fn_tick64(NULL);
        uint64_t sleep_args[1] = { 50ULL };
        fn_sleep(sleep_args);
        CHECK(fn_tick64(NULL) - before >= 50ULL, 152);

        /* The filter is remembered and the previous one returned. */
        uint64_t seh_args[1] = { 0x1234ULL };
        CHECK(fn_seh(seh_args) == 0ULL, 153);
        seh_args[0] = 0ULL;
        CHECK(fn_seh(seh_args) == 0x1234ULL, 154);

        /* No double-byte code page is supported, so no byte leads one. */
        uint64_t dbcs_args[2] = { 932ULL, 0x81ULL };
        CHECK(fn_dbcs(dbcs_args) == 0ULL, 155);

        /* UTF-8 to UTF-16: "h", e-acute, "llo", then U+1F600 as a surrogate pair. */
        static const char utf8[] = { 'h', (char)0xC3, (char)0xA9, 'l', 'l', 'o',
                                     (char)0xF0, (char)0x9F, (char)0x98, (char)0x80, '\0' };
        uint16_t wide[16];
        uint64_t m_args[6] = { 65001ULL, 0ULL, (uint64_t)(uintptr_t)utf8, (uint64_t)-1LL, 0ULL, 0ULL };
        CHECK(fn_mb2w(m_args) == 8ULL, 156);   /* 7 characters, one a pair, plus the NUL */
        m_args[4] = (uint64_t)(uintptr_t)wide;
        m_args[5] = 16ULL;
        CHECK(fn_mb2w(m_args) == 8ULL, 157);
        CHECK(wide[0] == 'h' && wide[1] == 0x00E9U && wide[2] == 'l' && wide[3] == 'l' && wide[4] == 'o', 158);
        CHECK(wide[5] == 0xD83DU && wide[6] == 0xDE00U && wide[7] == 0U, 159);
        m_args[5] = 4ULL;   /* too small: nothing is claimed to be written */
        CHECK(fn_mb2w(m_args) == 0ULL, 160);

        /* An exact byte count, not NUL-terminated, converts no terminator. */
        m_args[3] = 3ULL;
        m_args[5] = 16ULL;
        CHECK(fn_mb2w(m_args) == 2ULL && wide[0] == 'h' && wide[1] == 0x00E9U, 161);

        /* UTF-16 back to UTF-8, with the size query first. */
        char back[16];
        uint64_t w_args[8] = { 65001ULL, 0ULL, (uint64_t)(uintptr_t)wide, 7ULL, 0ULL, 0ULL, 0ULL, 0ULL };
        wide[0] = 'h'; wide[1] = 0x00E9U; wide[2] = 'l'; wide[3] = 'l'; wide[4] = 'o';
        wide[5] = 0xD83DU; wide[6] = 0xDE00U;
        CHECK(fn_w2mb(w_args) == 10ULL, 162);   /* 1 + 2 + 1 + 1 + 1 + 4 */
        w_args[4] = (uint64_t)(uintptr_t)back;
        w_args[5] = 16ULL;
        CHECK(fn_w2mb(w_args) == 10ULL && memcmp(back, utf8, 10U) == 0, 163);
        w_args[5] = 5ULL;
        CHECK(fn_w2mb(w_args) == 0ULL, 164);

        /* Other code pages are treated as Latin-1: E9 is U+00E9, and U+0100 has no byte. */
        static const char latin[] = { (char)0xE9, '\0' };
        m_args[0] = 1252ULL;
        m_args[2] = (uint64_t)(uintptr_t)latin;
        m_args[3] = (uint64_t)-1LL;
        CHECK(fn_mb2w(m_args) == 2ULL && wide[0] == 0x00E9U, 165);
        wide[0] = 0x0100U;
        wide[1] = 0U;
        w_args[0] = 1252ULL;
        w_args[3] = 1ULL;
        w_args[5] = 16ULL;
        CHECK(fn_w2mb(w_args) == 1ULL && back[0] == '?', 166);
    }

    {
        const win32_api_fn_t fn_vprotect = find_api(tbl, count, "VirtualProtect");
        const win32_api_fn_t fn_vquery = find_api(tbl, count, "VirtualQuery");
        CHECK(fn_vprotect != NULL && fn_vquery != NULL, 167);

        rt.image.image_base = g_pool_mem;
        rt.image.image_size = 0x10000U;
        uint32_t old_protect = 0U;
        uint64_t vp_args[4] = { (uint64_t)(uintptr_t)(g_pool_mem + 0xF123U), 0x100ULL,
                                0x20ULL, (uint64_t)(uintptr_t)&old_protect };
        CHECK(fn_vprotect(vp_args) == WIN32_TRUE && old_protect == 0x40U, 168);
        vp_args[0] = 0ULL;
        CHECK(fn_vprotect(vp_args) == WIN32_FALSE && win32_get_last_error(&rt) == 87U, 169);
        vp_args[0] = 0x1000ULL;
        CHECK(fn_vprotect(vp_args) == WIN32_FALSE && win32_get_last_error(&rt) == 87U, 170);

        uint8_t mbi[48];
        uint32_t mbi_state = 0U;
        uint32_t mbi_protect = 0U;
        uint32_t mbi_type = 0U;
        uint64_t vq_args[3] = { (uint64_t)(uintptr_t)(g_pool_mem + 0xF234U),
                                (uint64_t)(uintptr_t)mbi, 48ULL };
        CHECK(fn_vquery(vq_args) == 48ULL, 171);
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        memcpy(&mbi_protect, mbi + 36, sizeof(mbi_protect));
        memcpy(&mbi_type, mbi + 40, sizeof(mbi_type));
        CHECK(mbi_type == 0x01000000U && mbi_state == 0x1000U && mbi_protect == 0x20U, 172);
        vp_args[0] = (uint64_t)(uintptr_t)(g_pool_mem + 0xF123U);
        vp_args[2] = 0x40ULL;
        g_test_hooks.protect_memory = NULL;
        CHECK(fn_vprotect(vp_args) == WIN32_FALSE && win32_get_last_error(&rt) == 50U, 1169);
        g_test_hooks.protect_memory = win32_host_protect_memory;
        CHECK(fn_vprotect(vp_args) == WIN32_TRUE && old_protect == 0x20U, 1168);
        vq_args[0] = 0x1000ULL;
        CHECK(fn_vquery(vq_args) == 48ULL, 173);
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        CHECK(mbi_state == 0x10000U, 174);
        vq_args[2] = 47ULL;
        CHECK(fn_vquery(vq_args) == 0ULL && win32_get_last_error(&rt) == 87U, 175);

    {
        size_t kcount = 0U;
        const win32_export_entry_t *ktbl = win32_kernel32_exports(&kcount);
        const win32_api_fn_t fn_valloc = find_api(ktbl, kcount, "VirtualAlloc");
        const win32_api_fn_t fn_vfree = find_api(ktbl, kcount, "VirtualFree");
        const win32_api_fn_t fn_vquery2 = find_api(tbl, count, "VirtualQuery");
        CHECK(fn_valloc != NULL && fn_vfree != NULL && fn_vquery2 != NULL, 1200);

        uint8_t mbi[48];
        uint64_t alloc_base = 0ULL;
        uint64_t region_size = 0ULL;
        uint32_t alloc_protect = 0U;
        uint32_t mbi_state = 0U;
        uint32_t mbi_protect = 0U;
        uint32_t mbi_type = 0U;
        uint64_t vq_args[3] = { 0ULL, (uint64_t)(uintptr_t)mbi, 48ULL };

        /* Reserve two pages: inaccessible, state MEM_RESERVE. */
        uint64_t va_args[4] = { 0ULL, 0x2000ULL, 0x2000ULL, 0x04ULL };
        const uint64_t region = fn_valloc(va_args);
        CHECK(region != 0ULL && (region & 0xFFFULL) == 0ULL, 1201);
        vq_args[0] = region;
        CHECK(fn_vquery2(vq_args) == 48ULL, 1202);
        memcpy(&alloc_base, mbi + 8, sizeof(alloc_base));
        memcpy(&alloc_protect, mbi + 16, sizeof(alloc_protect));
        memcpy(&region_size, mbi + 24, sizeof(region_size));
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        memcpy(&mbi_protect, mbi + 36, sizeof(mbi_protect));
        memcpy(&mbi_type, mbi + 40, sizeof(mbi_type));
        CHECK(alloc_base == region && alloc_protect == 0x04U &&
              region_size == 0x2000ULL && mbi_state == 0x2000U &&
              mbi_protect == 0x01U && mbi_type == 0x20000U, 1203);

        /* Commit second page read-only: zero-filled, first stays reserved. */
        va_args[0] = region + 0x1000ULL;
        va_args[1] = 0x1000ULL;
        va_args[2] = 0x1000ULL;
        va_args[3] = 0x02ULL;
        CHECK(fn_valloc(va_args) == region + 0x1000ULL, 1204);
        CHECK(((const uint8_t *)(uintptr_t)(region + 0x1000ULL))[0] == 0U, 1205);
        vq_args[0] = region + 0x1000ULL;
        CHECK(fn_vquery2(vq_args) == 48ULL, 1206);
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        memcpy(&mbi_protect, mbi + 36, sizeof(mbi_protect));
        CHECK(mbi_state == 0x1000U && mbi_protect == 0x02U, 1207);
        vq_args[0] = region;
        CHECK(fn_vquery2(vq_args) == 48ULL, 1208);
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        CHECK(mbi_state == 0x2000U, 1209);

        /* Decommit makes it reserved/inaccessible again. */
        uint64_t vf_args[3] = { region + 0x1000ULL, 0x1000ULL, 0x4000ULL };
        CHECK(fn_vfree(vf_args) == WIN32_TRUE, 1210);
        vq_args[0] = region + 0x1000ULL;
        CHECK(fn_vquery2(vq_args) == 48ULL, 1211);
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        memcpy(&mbi_protect, mbi + 36, sizeof(mbi_protect));
        CHECK(mbi_state == 0x2000U && mbi_protect == 0x01U, 1212);

        /* Invalid protect, unenforceable protect, no backend: honest fail. */
        va_args[0] = 0ULL; va_args[1] = 0x1000ULL;
        va_args[2] = 0x3000ULL; va_args[3] = 0x03ULL;
        CHECK(fn_valloc(va_args) == 0ULL && win32_get_last_error(&rt) == 87U, 1213);
        va_args[3] = 0x08ULL; /* PAGE_WRITECOPY */
        CHECK(fn_valloc(va_args) == 0ULL && win32_get_last_error(&rt) == 50U, 1214);
        va_args[3] = 0x04ULL;
        g_test_hooks.protect_memory = NULL;
        CHECK(fn_valloc(va_args) == 0ULL && win32_get_last_error(&rt) == 50U, 1215);
        g_test_hooks.protect_memory = win32_host_protect_memory;

        /* Release: state MEM_FREE, second release fails. */
        vf_args[0] = region; vf_args[1] = 0ULL; vf_args[2] = 0x8000ULL;
        CHECK(fn_vfree(vf_args) == WIN32_TRUE, 1216);
        vq_args[0] = region;
        CHECK(fn_vquery2(vq_args) == 48ULL, 1217);
        memcpy(&alloc_base, mbi + 8, sizeof(alloc_base));
        memcpy(&mbi_state, mbi + 32, sizeof(mbi_state));
        memcpy(&mbi_protect, mbi + 36, sizeof(mbi_protect));
        CHECK(alloc_base == 0ULL && mbi_state == 0x10000U &&
              mbi_protect == 0x01U, 1218);
        CHECK(fn_vfree(vf_args) == WIN32_FALSE &&
              win32_get_last_error(&rt) == 487U, 1219);
    }

        size_t mcount = 0U;
        const win32_export_entry_t *mtbl = win32_msvcrt_exports(&mcount);
        CHECK(mtbl != NULL && mcount > 0U, 176);
        const win32_api_fn_t fn_errno = find_api(mtbl, mcount, "_errno");
        const win32_api_fn_t fn_localeconv = find_api(mtbl, mcount, "localeconv");
        const win32_api_fn_t fn_strerror = find_api(mtbl, mcount, "strerror");
        const win32_api_fn_t fn_wcslen = find_api(mtbl, mcount, "wcslen");
        const win32_api_fn_t fn_fputc = find_api(mtbl, mcount, "fputc");
        const win32_api_fn_t fn_iob = find_api(mtbl, mcount, "__iob_func");
        const win32_api_fn_t fn_cp = find_api(mtbl, mcount, "___lc_codepage_func");
        const win32_api_fn_t fn_mb = find_api(mtbl, mcount, "___mb_cur_max_func");
        CHECK(fn_errno != NULL && fn_localeconv != NULL && fn_strerror != NULL &&
              fn_wcslen != NULL && fn_fputc != NULL && fn_iob != NULL &&
              fn_cp != NULL && fn_mb != NULL, 177);

        int32_t *errno_ptr = (int32_t *)(uintptr_t)fn_errno(NULL);
        CHECK(errno_ptr != NULL, 178);
        *errno_ptr = 42;
        CHECK(*errno_ptr == 42, 179);

        char **lconv = (char **)(uintptr_t)fn_localeconv(NULL);
        CHECK(lconv != NULL && strcmp(lconv[0], ".") == 0, 180);

        uint64_t se_args[1] = { 2ULL };
        const char *se = (const char *)(uintptr_t)fn_strerror(se_args);
        CHECK(se != NULL && se[0] != '\0', 181);

        static const uint16_t ws[] = { (uint16_t)'h', (uint16_t)'i', 0U };
        uint64_t wl_args[1] = { (uint64_t)(uintptr_t)ws };
        CHECK(fn_wcslen(wl_args) == 2ULL, 182);

        const uint64_t iob = fn_iob(NULL);
        CHECK(iob != 0ULL, 183);
        g_console_capture_len = 0U;
        g_console_capture[0] = '\0';
        g_console_capture_stderr = -1;
        uint64_t fp_args[2] = { (uint64_t)'X', iob + 48ULL };
        CHECK(fn_fputc(fp_args) == (uint64_t)'X', 184);
        CHECK(g_console_capture_len == 1U && g_console_capture[0] == 'X' &&
              g_console_capture_stderr == 0, 185);
        fp_args[1] = iob;
        CHECK(fn_fputc(fp_args) == (uint64_t)(int64_t)-1 && *errno_ptr == 9, 186);

        CHECK(fn_cp(NULL) == 65001ULL && fn_mb(NULL) == 4ULL, 187);
        lconv[0] = NULL;
        win32_msvcrt_reset(&rt);
        CHECK(*errno_ptr == 0, 188);
        CHECK(lconv[0] != NULL && strcmp(lconv[0], ".") == 0, 189);
    }

    {
        size_t mcount = 0U;
        const win32_export_entry_t *mtbl = win32_msvcrt_exports(&mcount);
        const win32_api_fn_t fn_strcmp = find_api(mtbl, mcount, "strcmp");
        const win32_api_fn_t fn_memcmp = find_api(mtbl, mcount, "memcmp");
        const win32_api_fn_t fn_malloc = find_api(mtbl, mcount, "malloc");
        const win32_api_fn_t fn_realloc = find_api(mtbl, mcount, "realloc");
        const win32_api_fn_t fn_qsort = find_api(mtbl, mcount, "qsort");
        const win32_api_fn_t fn_atoi = find_api(mtbl, mcount, "atoi");
        const win32_api_fn_t fn_atof = find_api(mtbl, mcount, "atof");
        const win32_api_fn_t fn_getenv = find_api(mtbl, mcount, "getenv");
        const win32_api_fn_t fn_clock = find_api(mtbl, mcount, "clock");
        const win32_api_fn_t fn_time64 = find_api(mtbl, mcount, "_time64");
        const win32_api_fn_t fn_fopen = find_api(mtbl, mcount, "fopen");
        const win32_api_fn_t fn_fclose = find_api(mtbl, mcount, "fclose");
        const win32_api_fn_t fn_fread = find_api(mtbl, mcount, "fread");
        const win32_api_fn_t fn_fwrite = find_api(mtbl, mcount, "fwrite");
        const win32_api_fn_t fn_errno = find_api(mtbl, mcount, "_errno");
        CHECK(fn_strcmp != NULL && fn_memcmp != NULL && fn_realloc != NULL &&
              fn_qsort != NULL && fn_atoi != NULL && fn_atof != NULL &&
              fn_getenv != NULL && fn_clock != NULL && fn_time64 != NULL &&
              fn_fopen != NULL && fn_fclose != NULL && fn_fread != NULL &&
              fn_fwrite != NULL && fn_malloc != NULL && fn_errno != NULL, 190);
        int32_t *errno_ptr = (int32_t *)(uintptr_t)fn_errno(NULL);

        uint64_t sc_args[2] = { (uint64_t)(uintptr_t)"abc", (uint64_t)(uintptr_t)"abd" };
        CHECK((int64_t)fn_strcmp(sc_args) < 0, 191);
        sc_args[1] = sc_args[0];
        CHECK(fn_strcmp(sc_args) == 0ULL, 192);
        uint64_t mc_args[3] = { (uint64_t)(uintptr_t)"abc", (uint64_t)(uintptr_t)"abd", 2ULL };
        CHECK(fn_memcmp(mc_args) == 0ULL, 193);
        mc_args[2] = 3ULL;
        CHECK((int64_t)fn_memcmp(mc_args) < 0, 194);

        uint64_t ma_args[1] = { 16ULL };
        char *blk = (char *)(uintptr_t)fn_malloc(ma_args);
        CHECK(blk != NULL, 195);
        memcpy(blk, "abcdef", 7U);
        uint64_t re_args[2] = { (uint64_t)(uintptr_t)blk, 64ULL };
        blk = (char *)(uintptr_t)fn_realloc(re_args);
        CHECK(blk != NULL && strcmp(blk, "abcdef") == 0, 196);
        re_args[0] = 0ULL;
        re_args[1] = 8ULL;
        CHECK(fn_realloc(re_args) != 0ULL, 197);
        re_args[0] = (uint64_t)(uintptr_t)blk;
        re_args[1] = 0ULL;
        CHECK(fn_realloc(re_args) == 0ULL, 198);

        int v[5] = { 5, 1, 4, 2, 3 };
        union { int (__attribute__((ms_abi)) *fn)(const void *, const void *); uint64_t u; } cv = { test_cmp_int };
        uint64_t qs_args[4] = { (uint64_t)(uintptr_t)v, 5ULL, sizeof(int), cv.u };
        fn_qsort(qs_args);
        CHECK(v[0] == 1 && v[1] == 2 && v[2] == 3 && v[3] == 4 && v[4] == 5, 199);

        uint64_t at_args[1] = { (uint64_t)(uintptr_t)"  -123x" };
        CHECK((int64_t)fn_atoi(at_args) == -123, 200);
        double dv = 0.0;
        uint64_t bits = 0ULL;
        at_args[0] = (uint64_t)(uintptr_t)"2.5";
        bits = fn_atof(at_args);
        memcpy(&dv, &bits, sizeof(dv));
        CHECK(dv == 2.5, 201);
        at_args[0] = (uint64_t)(uintptr_t)"-1.25e2";
        bits = fn_atof(at_args);
        memcpy(&dv, &bits, sizeof(dv));
        CHECK(dv == -125.0, 202);

        uint64_t ge_args[1] = { (uint64_t)(uintptr_t)"path" };
        const char *path_v = (const char *)(uintptr_t)fn_getenv(ge_args);
        CHECK(path_v != NULL && strstr(path_v, "Windows") != NULL, 203);
        ge_args[0] = (uint64_t)(uintptr_t)"NOPE_XYZ";
        CHECK(fn_getenv(ge_args) == 0ULL, 204);

        const uint64_t c1 = fn_clock(NULL);
        const uint64_t c2 = fn_clock(NULL);
        CHECK(c2 > c1, 205);
        int64_t tsec = -1;
        uint64_t tm_args[1] = { (uint64_t)(uintptr_t)&tsec };
        CHECK(fn_time64(tm_args) == (uint64_t)tsec && tsec >= 0, 206);

        uint64_t fo_args[2] = { (uint64_t)(uintptr_t)"t.txt", (uint64_t)(uintptr_t)"w" };
        const uint64_t fp = fn_fopen(fo_args);
        CHECK(fp != 0ULL, 207);
        uint64_t fw_args[4] = { (uint64_t)(uintptr_t)"data123", 1ULL, 7ULL, fp };
        CHECK(fn_fwrite(fw_args) == 7ULL, 208);
        uint64_t fc_args[1] = { fp };
        CHECK(fn_fclose(fc_args) == 0ULL, 209);
        fo_args[1] = (uint64_t)(uintptr_t)"r";
        const uint64_t fp2 = fn_fopen(fo_args);
        CHECK(fp2 != 0ULL, 210);
        char rb[16] = { 0 };
        uint64_t fr_args[4] = { (uint64_t)(uintptr_t)rb, 1ULL, 7ULL, fp2 };
        CHECK(fn_fread(fr_args) == 7ULL && strcmp(rb, "data123") == 0, 211);
        fw_args[3] = fp2;
        CHECK(fn_fwrite(fw_args) == 0ULL && *errno_ptr == 9, 212);
        fc_args[0] = fp2;
        CHECK(fn_fclose(fc_args) == 0ULL, 213);
        fo_args[0] = (uint64_t)(uintptr_t)"fixture.bin";
        const uint64_t fp3 = fn_fopen(fo_args);
        CHECK(fp3 != 0ULL, 214);
        memset(rb, 0, sizeof(rb));
        fr_args[2] = 4ULL;
        fr_args[3] = fp3;
        CHECK(fn_fread(fr_args) == 4ULL && memcmp(rb, "PE64", 4U) == 0, 215);
        fc_args[0] = fp3;
        fn_fclose(fc_args);
        fo_args[0] = (uint64_t)(uintptr_t)"missing_xyz.txt";
        CHECK(fn_fopen(fo_args) == 0ULL && *errno_ptr == 2, 216);

        win32_msvcrt_reset(&rt);
        fo_args[0] = (uint64_t)(uintptr_t)"t.txt";
        CHECK(fn_fopen(fo_args) == 0ULL && *errno_ptr == 2, 217);
    }

    {
        size_t mcount = 0U;
        const win32_export_entry_t *mtbl = win32_msvcrt_exports(&mcount);
        const win32_api_fn_t fn_memset = find_api(mtbl, mcount, "memset");
        const win32_api_fn_t fn_strchr = find_api(mtbl, mcount, "strchr");
        const win32_api_fn_t fn_strstr = find_api(mtbl, mcount, "strstr");
        const win32_api_fn_t fn_strtok = find_api(mtbl, mcount, "strtok");
        const win32_api_fn_t fn_strtol = find_api(mtbl, mcount, "strtol");
        const win32_api_fn_t fn_fopen = find_api(mtbl, mcount, "fopen");
        const win32_api_fn_t fn_fclose = find_api(mtbl, mcount, "fclose");
        const win32_api_fn_t fn_fread = find_api(mtbl, mcount, "fread");
        const win32_api_fn_t fn_fputs = find_api(mtbl, mcount, "fputs");
        const win32_api_fn_t fn_fgets = find_api(mtbl, mcount, "fgets");
        const win32_api_fn_t fn_fseek = find_api(mtbl, mcount, "fseek");
        const win32_api_fn_t fn_ftell = find_api(mtbl, mcount, "ftell");
        const win32_api_fn_t fn_feof = find_api(mtbl, mcount, "feof");
        const win32_api_fn_t fn_remove = find_api(mtbl, mcount, "remove");
        const win32_api_fn_t fn_errno = find_api(mtbl, mcount, "_errno");
        CHECK(fn_memset != NULL && fn_strchr != NULL && fn_strstr != NULL &&
              fn_strtok != NULL && fn_strtol != NULL && fn_fputs != NULL &&
              fn_fgets != NULL && fn_fseek != NULL && fn_ftell != NULL &&
              fn_feof != NULL && fn_remove != NULL && fn_fopen != NULL &&
              fn_fclose != NULL && fn_fread != NULL && fn_errno != NULL, 218);
        int32_t *errno_ptr = (int32_t *)(uintptr_t)fn_errno(NULL);

        char mb[8] = { 0 };
        uint64_t ms_args[3] = { (uint64_t)(uintptr_t)mb, (uint64_t)'x', 4ULL };
        CHECK(fn_memset(ms_args) == (uint64_t)(uintptr_t)mb &&
              mb[0] == 'x' && mb[3] == 'x' && mb[4] == '\0', 219);

        char sc[] = "abc";
        uint64_t sc_args[2] = { (uint64_t)(uintptr_t)sc, (uint64_t)'b' };
        CHECK(fn_strchr(sc_args) == (uint64_t)(uintptr_t)(sc + 1), 220);
        sc_args[1] = 0ULL;
        CHECK(fn_strchr(sc_args) == (uint64_t)(uintptr_t)(sc + 3), 221);
        sc_args[1] = (uint64_t)'z';
        CHECK(fn_strchr(sc_args) == 0ULL, 222);

        char hw[] = "hello world";
        uint64_t ss_args[2] = { (uint64_t)(uintptr_t)hw, (uint64_t)(uintptr_t)"wor" };
        CHECK(fn_strstr(ss_args) == (uint64_t)(uintptr_t)(hw + 6), 223);
        ss_args[1] = (uint64_t)(uintptr_t)"";
        CHECK(fn_strstr(ss_args) == (uint64_t)(uintptr_t)hw, 224);
        ss_args[1] = (uint64_t)(uintptr_t)"xyz";
        CHECK(fn_strstr(ss_args) == 0ULL, 225);

        char tok[] = "a,,b";
        uint64_t tk_args[2] = { (uint64_t)(uintptr_t)tok, (uint64_t)(uintptr_t)"," };
        const char *t1 = (const char *)(uintptr_t)fn_strtok(tk_args);
        tk_args[0] = 0ULL;
        const char *t2 = (const char *)(uintptr_t)fn_strtok(tk_args);
        const char *t3 = (const char *)(uintptr_t)fn_strtok(tk_args);
        CHECK(t1 != NULL && t2 != NULL && t3 == NULL &&
              strcmp(t1, "a") == 0 && strcmp(t2, "b") == 0, 226);

        char *endp = NULL;
        uint64_t sl_args[3] = { (uint64_t)(uintptr_t)"0x1F",
                                (uint64_t)(uintptr_t)&endp, 0ULL };
        CHECK((int64_t)fn_strtol(sl_args) == 31 && endp != NULL && *endp == '\0', 227);
        sl_args[0] = (uint64_t)(uintptr_t)"  -42x";
        sl_args[2] = 10ULL;
        CHECK((int64_t)fn_strtol(sl_args) == -42 && endp != NULL && *endp == 'x', 228);
        sl_args[0] = (uint64_t)(uintptr_t)"9999999999";
        CHECK((int64_t)fn_strtol(sl_args) == 2147483647LL && *errno_ptr == 34, 229);
        const char *bad = "x";
        sl_args[0] = (uint64_t)(uintptr_t)bad;
        CHECK(fn_strtol(sl_args) == 0ULL && endp == bad, 230);

        uint64_t fo_args[2] = { (uint64_t)(uintptr_t)"t4.txt", (uint64_t)(uintptr_t)"w" };
        const uint64_t fp = fn_fopen(fo_args);
        CHECK(fp != 0ULL, 231);
        uint64_t fp_args[2] = { (uint64_t)(uintptr_t)"line1\nline2\n", fp };
        CHECK((int64_t)fn_fputs(fp_args) >= 0, 232);
        uint64_t fc_args[1] = { fp };
        CHECK(fn_fclose(fc_args) == 0ULL, 233);
        fo_args[1] = (uint64_t)(uintptr_t)"r";
        const uint64_t fp2 = fn_fopen(fo_args);
        CHECK(fp2 != 0ULL, 234);
        char rb[32] = { 0 };
        uint64_t fg_args[3] = { (uint64_t)(uintptr_t)rb, 32ULL, fp2 };
        CHECK(fn_fgets(fg_args) == (uint64_t)(uintptr_t)rb &&
              strcmp(rb, "line1\n") == 0, 235);
        uint64_t ft_args[1] = { fp2 };
        CHECK((int64_t)fn_ftell(ft_args) == 6, 236);
        uint64_t fs_args[3] = { fp2, 0ULL, 2ULL };
        CHECK(fn_fseek(fs_args) == 0ULL && (int64_t)fn_ftell(ft_args) == 12, 237);
        fs_args[1] = (uint64_t)(int64_t)-6;
        CHECK(fn_fseek(fs_args) == 0ULL && (int64_t)fn_ftell(ft_args) == 6, 238);
        fs_args[1] = 0ULL;
        fn_fseek(fs_args);
        char c = 0;
        uint64_t fr_args[4] = { (uint64_t)(uintptr_t)&c, 1ULL, 1ULL, fp2 };
        CHECK(fn_fread(fr_args) == 0ULL && fn_feof(ft_args) != 0ULL, 239);
        fs_args[2] = 0ULL;
        CHECK(fn_fseek(fs_args) == 0ULL && fn_feof(ft_args) == 0ULL, 240);
        uint64_t rm_args[1] = { (uint64_t)(uintptr_t)"t4.txt" };
        CHECK((int64_t)fn_remove(rm_args) == -1 && *errno_ptr == 13, 241);
        fc_args[0] = fp2;
        CHECK(fn_fclose(fc_args) == 0ULL, 242);
        CHECK(fn_remove(rm_args) == 0ULL, 243);
        CHECK((int64_t)fn_remove(rm_args) == -1 && *errno_ptr == 2, 244);
        CHECK(fn_fopen(fo_args) == 0ULL && *errno_ptr == 2, 245);

        char tok2[] = "x,y";
        tk_args[0] = (uint64_t)(uintptr_t)tok2;
        tk_args[1] = (uint64_t)(uintptr_t)",";
        CHECK(fn_strtok(tk_args) != 0ULL, 246);
        win32_msvcrt_reset(&rt);
        tk_args[0] = 0ULL;
        CHECK(fn_strtok(tk_args) == 0ULL, 247);
    }

    {
        size_t mcount = 0U;
        const win32_export_entry_t *mtbl = win32_msvcrt_exports(&mcount);
        const win32_api_fn_t fn_bsearch = find_api(mtbl, mcount, "bsearch");
        const win32_api_fn_t fn_fflush = find_api(mtbl, mcount, "fflush");
        const win32_api_fn_t fn_fgetc = find_api(mtbl, mcount, "fgetc");
        const win32_api_fn_t fn_isalpha = find_api(mtbl, mcount, "isalpha");
        const win32_api_fn_t fn_rand = find_api(mtbl, mcount, "rand");
        const win32_api_fn_t fn_srand = find_api(mtbl, mcount, "srand");
        const win32_api_fn_t fn_strcspn = find_api(mtbl, mcount, "strcspn");
        const win32_api_fn_t fn_strpbrk = find_api(mtbl, mcount, "strpbrk");
        const win32_api_fn_t fn_strrchr = find_api(mtbl, mcount, "strrchr");
        const win32_api_fn_t fn_strspn = find_api(mtbl, mcount, "strspn");
        const win32_api_fn_t fn_tolower = find_api(mtbl, mcount, "tolower");
        const win32_api_fn_t fn_toupper = find_api(mtbl, mcount, "toupper");
        const win32_api_fn_t fn_fopen = find_api(mtbl, mcount, "fopen");
        const win32_api_fn_t fn_fclose = find_api(mtbl, mcount, "fclose");
        const win32_api_fn_t fn_fputs = find_api(mtbl, mcount, "fputs");
        const win32_api_fn_t fn_remove = find_api(mtbl, mcount, "remove");
        const win32_api_fn_t fn_errno = find_api(mtbl, mcount, "_errno");
        CHECK(fn_bsearch != NULL && fn_fflush != NULL && fn_fgetc != NULL &&
              fn_isalpha != NULL && fn_rand != NULL && fn_srand != NULL &&
              fn_strcspn != NULL && fn_strpbrk != NULL && fn_strrchr != NULL &&
              fn_strspn != NULL && fn_tolower != NULL && fn_toupper != NULL &&
              fn_fopen != NULL && fn_fclose != NULL && fn_fputs != NULL &&
              fn_remove != NULL && fn_errno != NULL, 248);
        int32_t *errno_ptr = (int32_t *)(uintptr_t)fn_errno(NULL);

        char path[] = "a/b/c";
        uint64_t sr_args[2] = { (uint64_t)(uintptr_t)path, (uint64_t)'/' };
        CHECK(fn_strrchr(sr_args) == (uint64_t)(uintptr_t)(path + 3), 249);
        sr_args[1] = 0ULL;
        CHECK(fn_strrchr(sr_args) == (uint64_t)(uintptr_t)(path + 5), 250);
        sr_args[1] = (uint64_t)'z';
        CHECK(fn_strrchr(sr_args) == 0ULL, 251);

        uint64_t sp_args[2] = { (uint64_t)(uintptr_t)"123abc",
                                (uint64_t)(uintptr_t)"0123456789" };
        CHECK(fn_strspn(sp_args) == 3ULL, 252);
        sp_args[0] = (uint64_t)(uintptr_t)"abc123";
        CHECK(fn_strcspn(sp_args) == 3ULL, 253);
        char hello[] = "hello";
        uint64_t pb_args[2] = { (uint64_t)(uintptr_t)hello,
                                (uint64_t)(uintptr_t)"ol" };
        CHECK(fn_strpbrk(pb_args) == (uint64_t)(uintptr_t)(hello + 2), 254);
        pb_args[1] = (uint64_t)(uintptr_t)"xyz";
        CHECK(fn_strpbrk(pb_args) == 0ULL, 255);

        int v[5] = { 1, 2, 3, 4, 5 };
        int key = 4;
        uint64_t bs_args[5] = { (uint64_t)(uintptr_t)&key,
                                (uint64_t)(uintptr_t)v, 5ULL,
                                (uint64_t)sizeof(int),
                                (uint64_t)(uintptr_t)test_cmp_int };
        CHECK(fn_bsearch(bs_args) == (uint64_t)(uintptr_t)(v + 3), 256);
        key = 9;
        CHECK(fn_bsearch(bs_args) == 0ULL, 257);

        uint64_t sd_args[1] = { 42ULL };
        fn_srand(sd_args);
        CHECK(fn_rand(NULL) == 175ULL && fn_rand(NULL) == 400ULL, 258);
        fn_srand(sd_args);
        CHECK(fn_rand(NULL) == 175ULL, 259);
        win32_msvcrt_reset(&rt);
        CHECK(fn_rand(NULL) == 41ULL, 260);

        uint64_t ct_args[1] = { (uint64_t)'A' };
        CHECK(fn_isalpha(ct_args) != 0ULL, 261);
        ct_args[0] = (uint64_t)'7';
        CHECK(fn_isalpha(ct_args) == 0ULL, 262);
        ct_args[0] = (uint64_t)(int64_t)-1;
        CHECK(fn_isalpha(ct_args) == 0ULL &&
              (int64_t)fn_tolower(ct_args) == -1, 263);
        ct_args[0] = (uint64_t)'A';
        CHECK(fn_tolower(ct_args) == (uint64_t)'a', 264);
        ct_args[0] = (uint64_t)'a';
        CHECK(fn_toupper(ct_args) == (uint64_t)'A', 265);
        ct_args[0] = (uint64_t)'7';
        CHECK(fn_tolower(ct_args) == (uint64_t)'7' &&
              fn_toupper(ct_args) == (uint64_t)'7', 266);

        uint64_t fo_args[2] = { (uint64_t)(uintptr_t)"t5.txt",
                                (uint64_t)(uintptr_t)"w" };
        const uint64_t fp = fn_fopen(fo_args);
        CHECK(fp != 0ULL, 267);
        uint64_t fp_args[2] = { (uint64_t)(uintptr_t)"hi", fp };
        fn_fputs(fp_args);
        uint64_t fl_args[1] = { fp };
        CHECK(fn_fflush(fl_args) == 0ULL, 268);
        fl_args[0] = 0ULL;
        CHECK(fn_fflush(fl_args) == 0ULL, 269);
        uint64_t fg_args[1] = { fp };
        CHECK((int64_t)fn_fgetc(fg_args) == -1 && *errno_ptr == 9, 270);
        uint64_t fc_args[1] = { fp };
        CHECK(fn_fclose(fc_args) == 0ULL, 271);
        fo_args[1] = (uint64_t)(uintptr_t)"r";
        const uint64_t fp2 = fn_fopen(fo_args);
        CHECK(fp2 != 0ULL, 272);
        fg_args[0] = fp2;
        CHECK(fn_fgetc(fg_args) == (uint64_t)'h' &&
              fn_fgetc(fg_args) == (uint64_t)'i', 273);
        CHECK((int64_t)fn_fgetc(fg_args) == -1, 274);
        fc_args[0] = fp2;
        CHECK(fn_fclose(fc_args) == 0ULL, 275);
        uint64_t rm_args[1] = { (uint64_t)(uintptr_t)"t5.txt" };
        CHECK(fn_remove(rm_args) == 0ULL, 276);
    }

    {
        size_t mcount = 0U;
        const win32_export_entry_t *mtbl = win32_msvcrt_exports(&mcount);
        const win32_api_fn_t fn_clearerr = find_api(mtbl, mcount, "clearerr");
        const win32_api_fn_t fn_ferror = find_api(mtbl, mcount, "ferror");
        const win32_api_fn_t fn_getc = find_api(mtbl, mcount, "getc");
        const win32_api_fn_t fn_isalnum = find_api(mtbl, mcount, "isalnum");
        const win32_api_fn_t fn_isdigit = find_api(mtbl, mcount, "isdigit");
        const win32_api_fn_t fn_islower = find_api(mtbl, mcount, "islower");
        const win32_api_fn_t fn_isspace = find_api(mtbl, mcount, "isspace");
        const win32_api_fn_t fn_isupper = find_api(mtbl, mcount, "isupper");
        const win32_api_fn_t fn_isxdigit = find_api(mtbl, mcount, "isxdigit");
        const win32_api_fn_t fn_rewind = find_api(mtbl, mcount, "rewind");
        const win32_api_fn_t fn_strcpy = find_api(mtbl, mcount, "strcpy");
        const win32_api_fn_t fn_strncat = find_api(mtbl, mcount, "strncat");
        const win32_api_fn_t fn_strtoul = find_api(mtbl, mcount, "strtoul");
        const win32_api_fn_t fn_ungetc = find_api(mtbl, mcount, "ungetc");
        const win32_api_fn_t fn_strtoi64 = find_api(mtbl, mcount, "_strtoi64");
        const win32_api_fn_t fn_strtoui64 = find_api(mtbl, mcount, "_strtoui64");
        const win32_api_fn_t fn_strtol = find_api(mtbl, mcount, "strtol");
        const win32_api_fn_t fn_fopen = find_api(mtbl, mcount, "fopen");
        const win32_api_fn_t fn_fclose = find_api(mtbl, mcount, "fclose");
        const win32_api_fn_t fn_fputs = find_api(mtbl, mcount, "fputs");
        const win32_api_fn_t fn_fread = find_api(mtbl, mcount, "fread");
        const win32_api_fn_t fn_fgets = find_api(mtbl, mcount, "fgets");
        const win32_api_fn_t fn_fgetc = find_api(mtbl, mcount, "fgetc");
        const win32_api_fn_t fn_feof = find_api(mtbl, mcount, "feof");
        const win32_api_fn_t fn_ftell = find_api(mtbl, mcount, "ftell");
        const win32_api_fn_t fn_remove = find_api(mtbl, mcount, "remove");
        const win32_api_fn_t fn_errno = find_api(mtbl, mcount, "_errno");
        CHECK(fn_clearerr != NULL && fn_ferror != NULL && fn_getc != NULL &&
              fn_isalnum != NULL && fn_isdigit != NULL && fn_islower != NULL &&
              fn_isspace != NULL && fn_isupper != NULL && fn_isxdigit != NULL &&
              fn_rewind != NULL && fn_strcpy != NULL && fn_strncat != NULL &&
              fn_strtoul != NULL && fn_ungetc != NULL && fn_strtoi64 != NULL &&
              fn_strtoui64 != NULL && fn_strtol != NULL && fn_fopen != NULL &&
              fn_fclose != NULL && fn_fputs != NULL && fn_fread != NULL &&
              fn_fgets != NULL && fn_fgetc != NULL && fn_feof != NULL &&
              fn_ftell != NULL && fn_remove != NULL && fn_errno != NULL, 277);
        int32_t *errno_ptr = (int32_t *)(uintptr_t)fn_errno(NULL);

        char cb[16] = { 0 };
        uint64_t cp_args[2] = { (uint64_t)(uintptr_t)cb,
                                (uint64_t)(uintptr_t)"hello" };
        CHECK(fn_strcpy(cp_args) == (uint64_t)(uintptr_t)cb &&
              strcmp(cb, "hello") == 0, 278);
        uint64_t nc_args[3] = { (uint64_t)(uintptr_t)cb,
                                (uint64_t)(uintptr_t)"XYZ", 2ULL };
        CHECK(fn_strncat(nc_args) == (uint64_t)(uintptr_t)cb &&
              strcmp(cb, "helloXY") == 0, 279);

        char *endp = NULL;
        uint64_t st_args[3] = { (uint64_t)(uintptr_t)"0xFF",
                                (uint64_t)(uintptr_t)&endp, 0ULL };
        CHECK(fn_strtoul(st_args) == 255ULL && endp != NULL &&
              *endp == '\0', 280);
        st_args[0] = (uint64_t)(uintptr_t)"-1";
        st_args[2] = 10ULL;
        CHECK(fn_strtoul(st_args) == 4294967295ULL, 281);
        *errno_ptr = 0;
        st_args[0] = (uint64_t)(uintptr_t)"99999999999";
        CHECK(fn_strtoul(st_args) == 4294967295ULL && *errno_ptr == 34, 282);

        st_args[0] = (uint64_t)(uintptr_t)"9223372036854775807";
        CHECK(fn_strtoi64(st_args) == 9223372036854775807ULL, 283);
        st_args[0] = (uint64_t)(uintptr_t)"-9223372036854775808";
        CHECK(fn_strtoi64(st_args) == 9223372036854775808ULL, 284);
        *errno_ptr = 0;
        st_args[0] = (uint64_t)(uintptr_t)"99999999999999999999";
        CHECK(fn_strtoi64(st_args) == 9223372036854775807ULL &&
              *errno_ptr == 34, 285);

        st_args[0] = (uint64_t)(uintptr_t)"18446744073709551615";
        CHECK(fn_strtoui64(st_args) == 18446744073709551615ULL, 286);
        st_args[0] = (uint64_t)(uintptr_t)"-1";
        CHECK(fn_strtoui64(st_args) == 18446744073709551615ULL, 287);
        st_args[0] = (uint64_t)(uintptr_t)"-2147483648";
        CHECK((int64_t)fn_strtol(st_args) == -2147483648LL, 288);

        uint64_t ct_args[1] = { (uint64_t)'7' };
        CHECK(fn_isalnum(ct_args) != 0ULL && fn_isdigit(ct_args) != 0ULL, 289);
        ct_args[0] = (uint64_t)' ';
        CHECK(fn_isalnum(ct_args) == 0ULL && fn_isspace(ct_args) != 0ULL, 290);
        ct_args[0] = (uint64_t)'A';
        CHECK(fn_isupper(ct_args) != 0ULL && fn_islower(ct_args) == 0ULL, 291);
        ct_args[0] = (uint64_t)'a';
        CHECK(fn_islower(ct_args) != 0ULL && fn_isupper(ct_args) == 0ULL, 292);
        ct_args[0] = (uint64_t)'f';
        CHECK(fn_isxdigit(ct_args) != 0ULL, 293);
        ct_args[0] = (uint64_t)'g';
        CHECK(fn_isxdigit(ct_args) == 0ULL && fn_isdigit(ct_args) == 0ULL, 294);

        uint64_t fo_args[2] = { (uint64_t)(uintptr_t)"t6.txt",
                                (uint64_t)(uintptr_t)"w" };
        const uint64_t fp = fn_fopen(fo_args);
        CHECK(fp != 0ULL, 295);
        uint64_t fp_args[2] = { (uint64_t)(uintptr_t)"xyz", fp };
        fn_fputs(fp_args);
        uint64_t fc_args[1] = { fp };
        CHECK(fn_fclose(fc_args) == 0ULL, 296);
        fo_args[1] = (uint64_t)(uintptr_t)"r";
        const uint64_t fp2 = fn_fopen(fo_args);
        CHECK(fp2 != 0ULL, 297);
        uint64_t one_args[1] = { fp2 };
        CHECK(fn_getc(one_args) == (uint64_t)'x', 298);
        uint64_t ug_args[2] = { (uint64_t)'Q', fp2 };
        CHECK(fn_ungetc(ug_args) == (uint64_t)'Q', 299);
        CHECK((int64_t)fn_ftell(one_args) == 0, 300);
        ug_args[0] = (uint64_t)'R';
        CHECK((int64_t)fn_ungetc(ug_args) == -1, 301);
        CHECK(fn_fgetc(one_args) == (uint64_t)'Q', 302);
        CHECK((int64_t)fn_ftell(one_args) == 1, 303);
        char rb[8] = { 0 };
        uint64_t fr_args[4] = { (uint64_t)(uintptr_t)rb, 1ULL, 1ULL, fp2 };
        CHECK(fn_fread(fr_args) == 1ULL && rb[0] == 'y', 304);
        ug_args[0] = (uint64_t)'y';
        CHECK(fn_ungetc(ug_args) == (uint64_t)'y', 305);
        uint64_t fg_args[3] = { (uint64_t)(uintptr_t)rb, 8ULL, fp2 };
        CHECK(fn_fgets(fg_args) == (uint64_t)(uintptr_t)rb &&
              strcmp(rb, "yz") == 0 && fn_feof(one_args) != 0ULL, 306);
        fn_clearerr(one_args);
        CHECK(fn_feof(one_args) == 0ULL && fn_ferror(one_args) == 0ULL, 307);
        fn_rewind(one_args);
        CHECK(fn_getc(one_args) == (uint64_t)'x', 308);
        ug_args[0] = (uint64_t)(int64_t)-1;
        CHECK((int64_t)fn_ungetc(ug_args) == -1, 309);
        fc_args[0] = fp2;
        CHECK(fn_fclose(fc_args) == 0ULL, 310);

        fo_args[1] = (uint64_t)(uintptr_t)"w";
        const uint64_t fp3 = fn_fopen(fo_args);
        CHECK(fp3 != 0ULL, 311);
        one_args[0] = fp3;
        CHECK((int64_t)fn_fgetc(one_args) == -1 &&
              fn_ferror(one_args) != 0ULL, 312);
        fn_clearerr(one_args);
        CHECK(fn_ferror(one_args) == 0ULL, 313);
        fc_args[0] = fp3;
        CHECK(fn_fclose(fc_args) == 0ULL, 314);
        uint64_t rm_args[1] = { (uint64_t)(uintptr_t)"t6.txt" };
        CHECK(fn_remove(rm_args) == 0ULL, 315);
    }

    {
        const win32_api_fn_t fn_add_a = find_api(tbl, count, "AddAtomA");
        const win32_api_fn_t fn_add_w = find_api(tbl, count, "AddAtomW");
        const win32_api_fn_t fn_del = find_api(tbl, count, "DeleteAtom");
        const win32_api_fn_t fn_find_a = find_api(tbl, count, "FindAtomA");
        const win32_api_fn_t fn_find_w = find_api(tbl, count, "FindAtomW");
        const win32_api_fn_t fn_name_a = find_api(tbl, count, "GetAtomNameA");
        const win32_api_fn_t fn_name_w = find_api(tbl, count, "GetAtomNameW");
        const win32_api_fn_t fn_gadd_a = find_api(tbl, count, "GlobalAddAtomA");
        const win32_api_fn_t fn_gadd_w = find_api(tbl, count, "GlobalAddAtomW");
        const win32_api_fn_t fn_gdel = find_api(tbl, count, "GlobalDeleteAtom");
        const win32_api_fn_t fn_gfind_a = find_api(tbl, count, "GlobalFindAtomA");
        const win32_api_fn_t fn_gfind_w = find_api(tbl, count, "GlobalFindAtomW");
        const win32_api_fn_t fn_gname_a = find_api(tbl, count, "GlobalGetAtomNameA");
        const win32_api_fn_t fn_gname_w = find_api(tbl, count, "GlobalGetAtomNameW");
        CHECK(fn_add_a != NULL && fn_add_w != NULL && fn_del != NULL &&
              fn_find_a != NULL && fn_find_w != NULL && fn_name_a != NULL &&
              fn_name_w != NULL && fn_gadd_a != NULL && fn_gadd_w != NULL &&
              fn_gdel != NULL && fn_gfind_a != NULL && fn_gfind_w != NULL &&
              fn_gname_a != NULL && fn_gname_w != NULL, 1600);

        uint64_t one[1] = { (uint64_t)(uintptr_t)"HadeedAtom" };
        const uint64_t atom1 = fn_add_a(one);
        CHECK(atom1 >= 0xC000ULL && atom1 <= 0xFFFFULL, 1601);
        one[0] = (uint64_t)(uintptr_t)"hadeedatom";
        CHECK(fn_add_a(one) == atom1, 1602);          /* ref 2, same atom */
        one[0] = (uint64_t)(uintptr_t)"HADEEDATOM";
        CHECK(fn_find_a(one) == atom1, 1603);

        char buf[64] = { 0 };
        uint64_t gn[3] = { atom1, (uint64_t)(uintptr_t)buf, 64ULL };
        CHECK(fn_name_a(gn) == 10ULL && strcmp(buf, "HadeedAtom") == 0, 1604);
        gn[2] = 5ULL;
        CHECK(fn_name_a(gn) == 4ULL && strcmp(buf, "Hade") == 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_INSUFFICIENT_BUFFER, 1605);

        uint16_t wname[64] = { 0 };
        widen_ascii("HadeedAtom", wname, 64U);
        one[0] = (uint64_t)(uintptr_t)wname;
        CHECK(fn_add_w(one) == atom1, 1606);          /* ref 3 */
        CHECK(fn_find_w(one) == atom1, 1607);
        uint16_t wbuf[64] = { 0 };
        uint64_t gw[3] = { atom1, (uint64_t)(uintptr_t)wbuf, 64ULL };
        CHECK(fn_name_w(gw) == 10ULL && wide_equals_ascii(wbuf, "HadeedAtom"), 1608);

        one[0] = (uint64_t)(uintptr_t)"HadeedAtom";
        CHECK(fn_gfind_a(one) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1609);
        const uint64_t gatom = fn_gadd_a(one);
        CHECK(gatom >= 0xC000ULL && gatom <= 0xFFFFULL, 1610);
        widen_ascii("hadeedatom", wname, 64U);
        one[0] = (uint64_t)(uintptr_t)wname;
        CHECK(fn_gfind_w(one) == gatom && fn_gadd_w(one) == gatom, 1611);
        uint64_t gg[3] = { gatom, (uint64_t)(uintptr_t)buf, 64ULL };
        CHECK(fn_gname_a(gg) == 10ULL && strcmp(buf, "HadeedAtom") == 0, 1612);
        uint64_t ggw[3] = { gatom, (uint64_t)(uintptr_t)wbuf, 64ULL };
        CHECK(fn_gname_w(ggw) == 10ULL && wide_equals_ascii(wbuf, "HadeedAtom"), 1613);

        one[0] = (uint64_t)(uintptr_t)"#1234";
        CHECK(fn_add_a(one) == 1234ULL, 1614);
        one[0] = 1234ULL;                              /* MAKEINTATOM */
        CHECK(fn_find_a(one) == 1234ULL, 1615);
        uint64_t gi[3] = { 1234ULL, (uint64_t)(uintptr_t)buf, 64ULL };
        CHECK(fn_name_a(gi) == 5ULL && strcmp(buf, "#1234") == 0, 1616);
        one[0] = 1234ULL;
        CHECK(fn_del(one) == 0ULL && fn_gdel(one) == 0ULL, 1617);

        one[0] = (uint64_t)(uintptr_t)"#0";
        CHECK(fn_add_a(one) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1618);
        one[0] = (uint64_t)(uintptr_t)"#49152";
        CHECK(fn_add_a(one) == 0ULL, 1619);
        one[0] = 0ULL;
        CHECK(fn_add_a(one) == 0ULL, 1620);
        one[0] = (uint64_t)(uintptr_t)"";
        CHECK(fn_add_a(one) == 0ULL, 1621);

        char long_name[257];
        memset(long_name, 'a', 256U);
        long_name[256] = '\0';
        one[0] = (uint64_t)(uintptr_t)long_name;
        CHECK(fn_add_a(one) == 0ULL, 1622);            /* 256 bytes: too long */
        long_name[255] = '\0';
        const uint64_t atom_long = fn_add_a(one);
        CHECK(atom_long >= 0xC000ULL, 1623);           /* 255 bytes: ok */
        one[0] = atom_long;
        CHECK(fn_del(one) == 0ULL, 1624);

        one[0] = atom1;
        CHECK(fn_del(one) == 0ULL, 1625);              /* ref 2 */
        one[0] = (uint64_t)(uintptr_t)"HadeedAtom";
        CHECK(fn_find_a(one) == atom1, 1626);
        one[0] = atom1;
        CHECK(fn_del(one) == 0ULL && fn_del(one) == 0ULL, 1627); /* ref 0 */
        one[0] = (uint64_t)(uintptr_t)"HadeedAtom";
        CHECK(fn_find_a(one) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1628);
        one[0] = atom1;
        CHECK(fn_del(one) == atom1 &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1629);

        one[0] = gatom;
        CHECK(fn_gdel(one) == 0ULL && fn_gdel(one) == 0ULL, 1630);
        one[0] = (uint64_t)(uintptr_t)"HadeedAtom";
        CHECK(fn_gfind_a(one) == 0ULL, 1631);
        one[0] = gatom;
        CHECK(fn_gdel(one) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1632);

        uint64_t bad[3] = { 0xC064ULL, (uint64_t)(uintptr_t)buf, 64ULL };
        CHECK(fn_name_a(bad) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1633);
        bad[0] = 1234ULL;
        bad[1] = 0ULL;
        CHECK(fn_name_a(bad) == 0ULL, 1634);
        bad[1] = (uint64_t)(uintptr_t)buf;
        bad[2] = 0ULL;
        CHECK(fn_name_a(bad) == 0ULL, 1635);
    }

    {
        const win32_api_fn_t fn_len_a = find_api(tbl, count, "lstrlenA");
        const win32_api_fn_t fn_len_w = find_api(tbl, count, "lstrlenW");
        const win32_api_fn_t fn_cpy_a = find_api(tbl, count, "lstrcpyA");
        const win32_api_fn_t fn_cpy_w = find_api(tbl, count, "lstrcpyW");
        const win32_api_fn_t fn_cpyn_a = find_api(tbl, count, "lstrcpynA");
        const win32_api_fn_t fn_cpyn_w = find_api(tbl, count, "lstrcpynW");
        const win32_api_fn_t fn_cat_a = find_api(tbl, count, "lstrcatA");
        const win32_api_fn_t fn_cat_w = find_api(tbl, count, "lstrcatW");
        const win32_api_fn_t fn_cmp_a = find_api(tbl, count, "lstrcmpA");
        const win32_api_fn_t fn_cmp_w = find_api(tbl, count, "lstrcmpW");
        const win32_api_fn_t fn_cmpi_a = find_api(tbl, count, "lstrcmpiA");
        const win32_api_fn_t fn_cmpi_w = find_api(tbl, count, "lstrcmpiW");
        CHECK(fn_len_a != NULL && fn_len_w != NULL && fn_cpy_a != NULL &&
              fn_cpy_w != NULL && fn_cpyn_a != NULL && fn_cpyn_w != NULL &&
              fn_cat_a != NULL && fn_cat_w != NULL && fn_cmp_a != NULL &&
              fn_cmp_w != NULL && fn_cmpi_a != NULL && fn_cmpi_w != NULL, 1700);

        uint64_t one[1] = { (uint64_t)(uintptr_t)"hadeed" };
        CHECK(fn_len_a(one) == 6ULL, 1701);
        one[0] = 0ULL;
        CHECK(fn_len_a(one) == 0ULL && fn_len_w(one) == 0ULL, 1702);
        uint16_t wsrc[64] = { 0 };
        widen_ascii("hadeed", wsrc, 64U);
        one[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_len_w(one) == 6ULL, 1703);

        char buf[64] = { 0 };
        uint64_t two[2] = { (uint64_t)(uintptr_t)buf,
                            (uint64_t)(uintptr_t)"hadeed" };
        CHECK(fn_cpy_a(two) == (uint64_t)(uintptr_t)buf &&
              strcmp(buf, "hadeed") == 0, 1704);
        two[1] = 0ULL;
        CHECK(fn_cpy_a(two) == (uint64_t)(uintptr_t)buf && buf[0] == '\0', 1705);
        two[0] = 0ULL;
        two[1] = (uint64_t)(uintptr_t)"x";
        CHECK(fn_cpy_a(two) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1706);

        uint16_t wbuf[64] = { 0 };
        two[0] = (uint64_t)(uintptr_t)wbuf;
        two[1] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_cpy_w(two) == (uint64_t)(uintptr_t)wbuf &&
              wide_equals_ascii(wbuf, "hadeed"), 1707);

        uint64_t three[3] = { (uint64_t)(uintptr_t)buf,
                              (uint64_t)(uintptr_t)"hello", 3ULL };
        CHECK(fn_cpyn_a(three) == (uint64_t)(uintptr_t)buf &&
              strcmp(buf, "he") == 0, 1708);
        three[2] = 1ULL;
        CHECK(fn_cpyn_a(three) == (uint64_t)(uintptr_t)buf && buf[0] == '\0', 1709);
        three[2] = 0ULL;
        CHECK(fn_cpyn_a(three) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1710);
        three[2] = (uint64_t)(int64_t)-1;
        CHECK(fn_cpyn_a(three) == 0ULL, 1711);
        three[1] = (uint64_t)(uintptr_t)"hi";
        three[2] = 10ULL;
        CHECK(fn_cpyn_a(three) == (uint64_t)(uintptr_t)buf &&
              strcmp(buf, "hi") == 0, 1712);
        widen_ascii("hello", wsrc, 64U);
        three[0] = (uint64_t)(uintptr_t)wbuf;
        three[1] = (uint64_t)(uintptr_t)wsrc;
        three[2] = 3ULL;
        CHECK(fn_cpyn_w(three) == (uint64_t)(uintptr_t)wbuf &&
              wide_equals_ascii(wbuf, "he"), 1713);

        strcpy(buf, "ha");
        two[0] = (uint64_t)(uintptr_t)buf;
        two[1] = (uint64_t)(uintptr_t)"deed";
        CHECK(fn_cat_a(two) == (uint64_t)(uintptr_t)buf &&
              strcmp(buf, "hadeed") == 0, 1714);
        two[1] = 0ULL;
        CHECK(fn_cat_a(two) == (uint64_t)(uintptr_t)buf &&
              strcmp(buf, "hadeed") == 0, 1715);
        two[0] = 0ULL;
        two[1] = (uint64_t)(uintptr_t)"x";
        CHECK(fn_cat_a(two) == 0ULL, 1716);
        widen_ascii("ha", wbuf, 64U);
        widen_ascii("deed", wsrc, 64U);
        two[0] = (uint64_t)(uintptr_t)wbuf;
        two[1] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_cat_w(two) == (uint64_t)(uintptr_t)wbuf &&
              wide_equals_ascii(wbuf, "hadeed"), 1717);

        two[0] = (uint64_t)(uintptr_t)"abc";
        two[1] = (uint64_t)(uintptr_t)"abc";
        CHECK(fn_cmp_a(two) == 0ULL, 1718);
        two[1] = (uint64_t)(uintptr_t)"abd";
        CHECK((int64_t)fn_cmp_a(two) < 0, 1719);
        two[0] = (uint64_t)(uintptr_t)"abd";
        two[1] = (uint64_t)(uintptr_t)"abc";
        CHECK((int64_t)fn_cmp_a(two) > 0, 1720);
        two[0] = (uint64_t)(uintptr_t)"b";
        two[1] = (uint64_t)(uintptr_t)"a";
        CHECK((int64_t)fn_cmp_a(two) == 1, 1721);
        two[0] = (uint64_t)(uintptr_t)"a";
        two[1] = (uint64_t)(uintptr_t)"c";
        CHECK((int64_t)fn_cmp_a(two) == -2, 1722);
        two[0] = 0ULL;
        two[1] = (uint64_t)(uintptr_t)"a";
        CHECK((int64_t)fn_cmp_a(two) == -1, 1723);
        two[0] = (uint64_t)(uintptr_t)"a";
        two[1] = 0ULL;
        CHECK((int64_t)fn_cmp_a(two) == 1, 1724);
        two[0] = 0ULL;
        CHECK(fn_cmp_a(two) == 0ULL, 1725);

        two[0] = (uint64_t)(uintptr_t)"HaDeEd";
        two[1] = (uint64_t)(uintptr_t)"hadeed";
        CHECK(fn_cmpi_a(two) == 0ULL, 1726);
        two[0] = (uint64_t)(uintptr_t)"a";
        two[1] = (uint64_t)(uintptr_t)"B";
        CHECK((int64_t)fn_cmpi_a(two) < 0 && (int64_t)fn_cmp_a(two) > 0, 1727);

        uint16_t wa[64] = { 0 };
        uint16_t wb[64] = { 0 };
        widen_ascii("HaDeEd", wa, 64U);
        widen_ascii("hadeed", wb, 64U);
        two[0] = (uint64_t)(uintptr_t)wa;
        two[1] = (uint64_t)(uintptr_t)wb;
        CHECK(fn_cmpi_w(two) == 0ULL && (int64_t)fn_cmp_w(two) != 0, 1728);
    }

    {
        const win32_api_fn_t fn_expand_a = find_api(tbl, count, "ExpandEnvironmentStringsA");
        const win32_api_fn_t fn_expand_w = find_api(tbl, count, "ExpandEnvironmentStringsW");
        const win32_api_fn_t fn_sysdir_a = find_api(tbl, count, "GetSystemDirectoryA");
        const win32_api_fn_t fn_sysdir_w = find_api(tbl, count, "GetSystemDirectoryW");
        const win32_api_fn_t fn_windir_a = find_api(tbl, count, "GetWindowsDirectoryA");
        const win32_api_fn_t fn_windir_w = find_api(tbl, count, "GetWindowsDirectoryW");
        const win32_api_fn_t fn_syswin_a = find_api(tbl, count, "GetSystemWindowsDirectoryA");
        const win32_api_fn_t fn_syswin_w = find_api(tbl, count, "GetSystemWindowsDirectoryW");
        const win32_api_fn_t fn_curdir_w = find_api(tbl, count, "GetCurrentDirectoryW");
        CHECK(fn_expand_a != NULL && fn_expand_w != NULL &&
              fn_sysdir_a != NULL && fn_sysdir_w != NULL &&
              fn_windir_a != NULL && fn_windir_w != NULL &&
              fn_syswin_a != NULL && fn_syswin_w != NULL &&
              fn_curdir_w != NULL, 1800);

        char buf[128] = { 0 };
        uint64_t args3[3] = { (uint64_t)(uintptr_t)"%SystemRoot%\\System32",
                              (uint64_t)(uintptr_t)buf,
                              (uint64_t)sizeof(buf) };
        CHECK(fn_expand_a(args3) ==
                  (uint64_t)strlen("C:\\Windows\\System32") + 1ULL &&
              strcmp(buf, "C:\\Windows\\System32") == 0, 1801);
        args3[0] = (uint64_t)(uintptr_t)"%systemroot%|%PATH%";
        CHECK(fn_expand_a(args3) ==
                  (uint64_t)strlen("C:\\Windows|C:\\Windows\\System32") + 1ULL &&
              strcmp(buf, "C:\\Windows|C:\\Windows\\System32") == 0, 1802);
        args3[0] = (uint64_t)(uintptr_t)"%NOPE%\\x";
        CHECK(fn_expand_a(args3) == (uint64_t)strlen("%NOPE%\\x") + 1ULL &&
              strcmp(buf, "%NOPE%\\x") == 0, 1803);
        args3[0] = (uint64_t)(uintptr_t)"100%SystemRoot";
        CHECK(fn_expand_a(args3) ==
                  (uint64_t)strlen("100%SystemRoot") + 1ULL &&
              strcmp(buf, "100%SystemRoot") == 0, 1804);
        args3[0] = (uint64_t)(uintptr_t)"%%";
        CHECK(fn_expand_a(args3) == 3ULL && strcmp(buf, "%%") == 0, 1805);
        args3[0] = (uint64_t)(uintptr_t)"plain";
        CHECK(fn_expand_a(args3) == 6ULL && strcmp(buf, "plain") == 0, 1806);
        args3[0] = (uint64_t)(uintptr_t)"";
        CHECK(fn_expand_a(args3) == 1ULL && buf[0] == '\0', 1807);

        args3[0] = (uint64_t)(uintptr_t)"%SystemRoot%";
        args3[1] = 0ULL;
        args3[2] = 0ULL;
        CHECK(fn_expand_a(args3) ==
                  (uint64_t)strlen("C:\\Windows") + 1ULL, 1808);
        strcpy(buf, "sentinel");
        args3[1] = (uint64_t)(uintptr_t)buf;
        args3[2] = (uint64_t)strlen("C:\\Windows");
        CHECK(fn_expand_a(args3) ==
                  (uint64_t)strlen("C:\\Windows") + 1ULL &&
              strcmp(buf, "sentinel") == 0 &&
              win32_get_last_error(&rt) ==
                  WIN32_ERROR_INSUFFICIENT_BUFFER, 1809);
        args3[2] = (uint64_t)strlen("C:\\Windows") + 1ULL;
        CHECK(fn_expand_a(args3) == args3[2] &&
              strcmp(buf, "C:\\Windows") == 0, 1810);
        args3[0] = 0ULL;
        args3[1] = (uint64_t)(uintptr_t)buf;
        args3[2] = (uint64_t)sizeof(buf);
        CHECK(fn_expand_a(args3) == 0ULL &&
              win32_get_last_error(&rt) ==
                  WIN32_ERROR_INVALID_PARAMETER, 1811);
        args3[0] = (uint64_t)(uintptr_t)"x";
        args3[1] = 0ULL;
        args3[2] = 1ULL;
        CHECK(fn_expand_a(args3) == 0ULL &&
              win32_get_last_error(&rt) ==
                  WIN32_ERROR_INVALID_PARAMETER, 1812);

        uint16_t wsrc[128] = { 0 };
        uint16_t wbuf[128] = { 0 };
        widen_ascii("%SystemRoot%\\System32", wsrc, 128U);
        args3[0] = (uint64_t)(uintptr_t)wsrc;
        args3[1] = (uint64_t)(uintptr_t)wbuf;
        args3[2] = 128ULL;
        CHECK(fn_expand_w(args3) ==
                  (uint64_t)strlen("C:\\Windows\\System32") + 1ULL &&
              wide_equals_ascii(wbuf, "C:\\Windows\\System32"), 1813);
        widen_ascii("%NOPE%", wsrc, 128U);
        CHECK(fn_expand_w(args3) == 7ULL &&
              wide_equals_ascii(wbuf, "%NOPE%"), 1814);

        uint64_t args2[2] = { (uint64_t)(uintptr_t)buf,
                              (uint64_t)sizeof(buf) };
        CHECK(fn_sysdir_a(args2) ==
                  (uint64_t)strlen("C:\\Windows\\System32") &&
              strcmp(buf, "C:\\Windows\\System32") == 0, 1815);
        args2[0] = 0ULL;
        args2[1] = 0ULL;
        CHECK(fn_sysdir_a(args2) ==
                  (uint64_t)strlen("C:\\Windows\\System32") + 1ULL, 1816);
        strcpy(buf, "sentinel");
        args2[0] = (uint64_t)(uintptr_t)buf;
        args2[1] = (uint64_t)strlen("C:\\Windows\\System32");
        CHECK(fn_sysdir_a(args2) == args2[1] + 1ULL &&
              strcmp(buf, "sentinel") == 0 &&
              win32_get_last_error(&rt) ==
                  WIN32_ERROR_INSUFFICIENT_BUFFER, 1817);
        args2[1] = (uint64_t)strlen("C:\\Windows\\System32") + 1ULL;
        CHECK(fn_sysdir_a(args2) == args2[1] - 1ULL &&
              strcmp(buf, "C:\\Windows\\System32") == 0, 1818);
        args2[0] = 0ULL;
        args2[1] = 1ULL;
        CHECK(fn_sysdir_a(args2) == 0ULL &&
              win32_get_last_error(&rt) ==
                  WIN32_ERROR_INVALID_PARAMETER, 1819);

        args2[0] = (uint64_t)(uintptr_t)wbuf;
        args2[1] = 128ULL;
        CHECK(fn_sysdir_w(args2) ==
                  (uint64_t)strlen("C:\\Windows\\System32") &&
              wide_equals_ascii(wbuf, "C:\\Windows\\System32"), 1820);
        args2[0] = (uint64_t)(uintptr_t)buf;
        args2[1] = (uint64_t)sizeof(buf);
        CHECK(fn_windir_a(args2) == (uint64_t)strlen("C:\\Windows") &&
              strcmp(buf, "C:\\Windows") == 0, 1821);
        args2[0] = (uint64_t)(uintptr_t)wbuf;
        args2[1] = 128ULL;
        CHECK(fn_windir_w(args2) == (uint64_t)strlen("C:\\Windows") &&
              wide_equals_ascii(wbuf, "C:\\Windows"), 1822);
        args2[0] = (uint64_t)(uintptr_t)buf;
        args2[1] = (uint64_t)sizeof(buf);
        CHECK(fn_syswin_a(args2) == (uint64_t)strlen("C:\\Windows") &&
              strcmp(buf, "C:\\Windows") == 0, 1823);
        args2[0] = (uint64_t)(uintptr_t)wbuf;
        args2[1] = 128ULL;
        CHECK(fn_syswin_w(args2) == (uint64_t)strlen("C:\\Windows") &&
              wide_equals_ascii(wbuf, "C:\\Windows"), 1824);

        args2[0] = 0ULL;
        args2[1] = 0ULL;
        CHECK(fn_curdir_w(args2) == (uint64_t)strlen("D:\\") + 1ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1825);
        args2[0] = 1ULL;
        args2[1] = 0ULL;
        CHECK(fn_curdir_w(args2) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 1826);
        widen_ascii("sentinel", wbuf, 128U);
        args2[0] = (uint64_t)strlen("D:\\");
        args2[1] = (uint64_t)(uintptr_t)wbuf;
        CHECK(fn_curdir_w(args2) == (uint64_t)strlen("D:\\") + 1ULL &&
              wide_equals_ascii(wbuf, "sentinel") &&
              win32_get_last_error(&rt) == WIN32_ERROR_INSUFFICIENT_BUFFER, 1827);
        args2[0] = (uint64_t)strlen("D:\\") + 1ULL;
        args2[1] = (uint64_t)(uintptr_t)wbuf;
        CHECK(fn_curdir_w(args2) == (uint64_t)strlen("D:\\") &&
              wide_equals_ascii(wbuf, "D:\\") &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1828);
        args2[0] = 128ULL;
        args2[1] = (uint64_t)(uintptr_t)wbuf;
        CHECK(fn_curdir_w(args2) == (uint64_t)strlen("D:\\") &&
              wide_equals_ascii(wbuf, "D:\\"), 1829);

        /* SetCurrentDirectoryW/A + GetCurrentDirectoryW/A + =X: drive env. */
        const win32_api_fn_t fn_curdir_a = find_api(tbl, count, "GetCurrentDirectoryA");
        const win32_api_fn_t fn_setdir_a = find_api(tbl, count, "SetCurrentDirectoryA");
        const win32_api_fn_t fn_setdir_w = find_api(tbl, count, "SetCurrentDirectoryW");
        CHECK(fn_curdir_a != NULL && fn_setdir_a != NULL && fn_setdir_w != NULL, 1830);

        const win32_platform_hooks_t saved_cwd_hooks = g_test_hooks;
        g_test_hooks.path_info = cwd_mock_path_info;

        /* NULL and empty path -> ERROR_INVALID_NAME (123). */
        uint64_t sarg[1] = { 0ULL };
        CHECK(fn_setdir_w(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1831);
        wsrc[0] = 0U;
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1832);
        sarg[0] = 0ULL;
        CHECK(fn_setdir_a(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1833);
        sarg[0] = (uint64_t)(uintptr_t)"";
        CHECK(fn_setdir_a(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 1834);

        /* Drive root C:\ */
        widen_ascii("C:\\", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_TRUE &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1835);
        args2[0] = 128ULL;
        args2[1] = (uint64_t)(uintptr_t)wbuf;
        CHECK(fn_curdir_w(args2) == 3ULL && wide_equals_ascii(wbuf, "C:\\"), 1836);
        args2[0] = (uint64_t)sizeof(buf);
        args2[1] = (uint64_t)(uintptr_t)buf;
        CHECK(fn_curdir_a(args2) == 3ULL && strcmp(buf, "C:\\") == 0, 1837);

        /* Drive env variable =C: updated. */
        args3[0] = (uint64_t)(uintptr_t)"=C:";
        args3[1] = (uint64_t)(uintptr_t)buf;
        args3[2] = (uint64_t)sizeof(buf);
        CHECK(fn_getenv_a(args3) == 3ULL && strcmp(buf, "C:\\") == 0, 1838);

        /* Relative subdir + trailing slash + forward slashes + .. clamping at root. */
        widen_ascii("sub\\", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_TRUE, 1839);
        args2[0] = (uint64_t)sizeof(buf);
        args2[1] = (uint64_t)(uintptr_t)buf;
        CHECK(fn_curdir_a(args2) == (uint64_t)strlen("C:\\sub") &&
              strcmp(buf, "C:\\sub") == 0, 1840);

        widen_ascii("nested/", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_TRUE, 1841);
        CHECK(fn_curdir_a(args2) == (uint64_t)strlen("C:\\sub\\nested") &&
              strcmp(buf, "C:\\sub\\nested") == 0, 1842);

        widen_ascii("..", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_TRUE, 1843);
        CHECK(fn_curdir_a(args2) == (uint64_t)strlen("C:\\sub") &&
              strcmp(buf, "C:\\sub") == 0, 1844);

        /* .. past root must clamp at C:\ */
        widen_ascii("..\\..\\..", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_TRUE, 1845);
        CHECK(fn_curdir_a(args2) == 3ULL && strcmp(buf, "C:\\") == 0, 1846);

        /* Forward-slash absolute path with trailing slash. */
        widen_ascii("c:/sub/./nested/", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_TRUE, 1847);
        CHECK(fn_curdir_a(args2) == (uint64_t)strlen("C:\\sub\\nested") &&
              strcmp(buf, "C:\\sub\\nested") == 0, 1848);
        args3[0] = (uint64_t)(uintptr_t)"=C:";
        args3[1] = (uint64_t)(uintptr_t)buf;
        args3[2] = (uint64_t)sizeof(buf);
        CHECK(fn_getenv_a(args3) == (uint64_t)strlen("C:\\sub\\nested") &&
              strcmp(buf, "C:\\sub\\nested") == 0, 1849);

        /* Nonexistent directory -> ERROR_FILE_NOT_FOUND (2), cwd unchanged. */
        widen_ascii("C:\\nope", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_FILE_NOT_FOUND, 1850);
        CHECK(fn_curdir_a(args2) == (uint64_t)strlen("C:\\sub\\nested") &&
              strcmp(buf, "C:\\sub\\nested") == 0, 1851);

        /* Nonexistent parent -> ERROR_PATH_NOT_FOUND (3), cwd unchanged. */
        widen_ascii("C:\\missing\\child", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_PATH_NOT_FOUND, 1852);

        /* Regular file instead of directory -> ERROR_DIRECTORY (267), cwd unchanged. */
        widen_ascii("C:\\note.txt", wsrc, 128U);
        sarg[0] = (uint64_t)(uintptr_t)wsrc;
        CHECK(fn_setdir_w(sarg) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_DIRECTORY, 1853);
        CHECK(fn_curdir_a(args2) == (uint64_t)strlen("C:\\sub\\nested") &&
              strcmp(buf, "C:\\sub\\nested") == 0, 1854);

        /* Restore D:\ via SetCurrentDirectoryA and restore hooks. */
        sarg[0] = (uint64_t)(uintptr_t)"D:\\";
        CHECK(fn_setdir_a(sarg) == WIN32_TRUE &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 1855);
        CHECK(fn_curdir_a(args2) == 3ULL && strcmp(buf, "D:\\") == 0, 1856);
        g_test_hooks = saved_cwd_hooks;

        /* SetErrorMode returns previous mode and persists new mode. */
        const win32_api_fn_t fn_errmode = find_api(tbl, count, "SetErrorMode");
        CHECK(fn_errmode != NULL, 1857);
        sarg[0] = 0x8001ULL; /* SEM_NOOPENFILEERRORBOX | SEM_FAILCRITICALERRORS */
        CHECK(fn_errmode(sarg) == 0ULL, 1858);
        sarg[0] = 0x0002ULL; /* SEM_NOGPFAULTERRORBOX */
        CHECK(fn_errmode(sarg) == 0x8001ULL, 1859);
        sarg[0] = 0ULL;
        CHECK(fn_errmode(sarg) == 0x0002ULL, 1860);
    }

    /* Mutex and event objects. */
    {
        const win32_api_fn_t fn_cma = find_api(tbl, count, "CreateMutexA");
        const win32_api_fn_t fn_cmw = find_api(tbl, count, "CreateMutexW");
        const win32_api_fn_t fn_cea = find_api(tbl, count, "CreateEventA");
        const win32_api_fn_t fn_cew = find_api(tbl, count, "CreateEventW");
        const win32_api_fn_t fn_rel = find_api(tbl, count, "ReleaseMutex");
        const win32_api_fn_t fn_set = find_api(tbl, count, "SetEvent");
        const win32_api_fn_t fn_reset = find_api(tbl, count, "ResetEvent");
        const win32_api_fn_t fn_wait = find_api(tbl, count, "WaitForSingleObject");
        CHECK(fn_cma != NULL && fn_cmw != NULL && fn_cea != NULL && fn_cew != NULL &&
              fn_rel != NULL && fn_set != NULL && fn_reset != NULL && fn_wait != NULL, 2001);

        /* A named mutex created twice: two handles to one object. The second
         * call's initial-owner flag is ignored, which the release count
         * proves: nothing is held, so the first release fails. */
        const uint64_t m1 = t_mutex_a(fn_cma, NULL, 0, "Foo");
        CHECK(m1 != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2002);
        const uint64_t m2 = t_mutex_a(fn_cma, NULL, 1, "Foo");
        CHECK(m2 != 0ULL && m2 != m1 && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2003);
        CHECK(t_h1(fn_rel, m1) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_NOT_OWNER, 2004);
        CHECK(t_h1(fn_close, m1) == WIN32_TRUE, 2005);
        CHECK(t_wait(fn_wait, m2, 0U) == WIN32_WAIT_OBJECT_0, 2006);   /* still alive through m2 */
        CHECK(t_h1(fn_rel, m2) == WIN32_TRUE, 2007);
        CHECK(t_h1(fn_close, m2) == WIN32_TRUE, 2008);
        const uint64_t m3 = t_mutex_a(fn_cma, NULL, 0, "Foo");   /* both closed: a new object */
        CHECK(m3 != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2009);
        CHECK(t_h1(fn_close, m3) == WIN32_TRUE, 2010);

        /* One name, two kinds: refused both ways. */
        uint64_t a = t_mutex_a(fn_cma, NULL, 0, "Kind");
        CHECK(a != 0ULL, 2011);
        CHECK(t_event_a(fn_cea, NULL, 1, 0, "Kind") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2012);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE, 2013);
        a = t_event_a(fn_cea, NULL, 1, 0, "Kind");
        CHECK(a != 0ULL, 2014);
        CHECK(t_mutex_a(fn_cma, NULL, 0, "Kind") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2015);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE, 2016);

        /* Names are case sensitive; Local\ is the same namespace, Global\ is not. */
        a = t_mutex_a(fn_cma, NULL, 0, "Foo");
        uint64_t b = t_mutex_a(fn_cma, NULL, 0, "foo");
        CHECK(a != 0ULL && b != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2017);
        uint64_t c = t_mutex_a(fn_cma, NULL, 0, "Local\\Foo");
        CHECK(c != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2018);
        uint64_t d = t_mutex_a(fn_cma, NULL, 0, "Global\\Foo");
        CHECK(d != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2019);
        uint64_t d2 = t_mutex_a(fn_cma, NULL, 0, "Global\\Foo");
        CHECK(d2 != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2020);
        /* The wide-character entry reaches the same names. */
        uint16_t wname[300];
        widen_ascii("Foo", wname, 300U);
        uint64_t w = t_mutex_w(fn_cmw, 0, wname);
        CHECK(w != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2021);
        uint64_t we = t_event_w(fn_cew, 1, 0, wname);   /* same name, other kind */
        CHECK(we == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2022);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE && t_h1(fn_close, b) == WIN32_TRUE &&
              t_h1(fn_close, c) == WIN32_TRUE && t_h1(fn_close, d) == WIN32_TRUE &&
              t_h1(fn_close, d2) == WIN32_TRUE && t_h1(fn_close, w) == WIN32_TRUE, 2023);

        /* Bad names fail and are never truncated or guessed at. */
        CHECK(t_mutex_a(fn_cma, NULL, 0, "") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2024);
        CHECK(t_mutex_a(fn_cma, NULL, 0, "A\\B") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2025);
        CHECK(t_mutex_a(fn_cma, NULL, 0, "Local\\A\\B") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2026);
        CHECK(t_mutex_a(fn_cma, NULL, 0, "Local\\") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2027);
        char longname[270];
        memset(longname, 'x', sizeof(longname));
        longname[261] = '\0';
        CHECK(t_mutex_a(fn_cma, NULL, 0, longname) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2028);   /* 261 characters */
        longname[260] = '\0';
        a = t_mutex_a(fn_cma, NULL, 0, longname);   /* 260 characters is the limit */
        CHECK(a != 0ULL, 2029);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE, 2030);
        /* Names outside ASCII work: each is kept distinct, never mangled into
         * another name, and the wide and 8-bit entries agree on them (an
         * 8-bit name is read as Latin-1, as everywhere else in this shim). */
        wname[0] = 'N'; wname[1] = 0x00E9U; wname[2] = 0U;
        a = t_mutex_w(fn_cmw, 0, wname);
        CHECK(a != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2031);
        b = t_mutex_w(fn_cmw, 0, wname);
        CHECK(b != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2076);
        static const char latin_name[] = { 'N', (char)0xE9, '\0' };
        c = t_mutex_a(fn_cma, NULL, 0, latin_name);   /* the same name through the 8-bit entry */
        CHECK(c != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2077);
        wname[1] = 0x00E8U;   /* one code unit different: a different object */
        d = t_mutex_w(fn_cmw, 0, wname);
        CHECK(d != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2078);
        wname[1] = 0x20ACU;   /* beyond Latin-1 */
        d2 = t_mutex_w(fn_cmw, 0, wname);
        CHECK(d2 != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2079);
        /* The text a non-ASCII unit is stored as cannot be typed to collide with it. */
        const uint64_t lit = t_mutex_a(fn_cma, NULL, 0, "N%00E9");
        CHECK(lit != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2080);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE && t_h1(fn_close, b) == WIN32_TRUE &&
              t_h1(fn_close, c) == WIN32_TRUE && t_h1(fn_close, d) == WIN32_TRUE &&
              t_h1(fn_close, d2) == WIN32_TRUE && t_h1(fn_close, lit) == WIN32_TRUE, 2081);
        /* Units that differ in only one hex digit each stay distinct, so every
         * digit of the stored form is exercised. */
        {
            static const uint16_t units[4] = { 0x00E9U, 0x01E9U, 0x10E9U, 0x80E9U };
            uint64_t made[4];
            for (size_t i = 0U; i < 4U; ++i) {
                wname[0] = 'D';
                wname[1] = units[i];
                wname[2] = 0U;
                made[i] = t_mutex_w(fn_cmw, 0, wname);
                CHECK(made[i] != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2088);
            }
            for (size_t i = 0U; i < 4U; ++i) {
                CHECK(t_h1(fn_close, made[i]) == WIN32_TRUE, 2089);
            }
        }
        /* Local\ is still dropped, a backslash is still refused, and the
         * length limit counts characters, not stored bytes. */
        wname[0] = 'L'; wname[1] = 'o'; wname[2] = 'c'; wname[3] = 'a'; wname[4] = 'l'; wname[5] = '\\';
        wname[6] = 0x00E9U; wname[7] = 0U;
        a = t_mutex_w(fn_cmw, 0, wname);
        wname[0] = 0x00E9U; wname[1] = 0U;
        b = t_mutex_w(fn_cmw, 0, wname);
        CHECK(a != 0ULL && b != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2082);
        wname[0] = 0x00E9U; wname[1] = '\\'; wname[2] = 0x00E9U; wname[3] = 0U;
        CHECK(t_mutex_w(fn_cmw, 0, wname) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2083);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE && t_h1(fn_close, b) == WIN32_TRUE, 2084);
        for (size_t i = 0U; i < 260U; ++i) {
            wname[i] = 0x00E9U;
        }
        wname[260] = 0U;
        a = t_mutex_w(fn_cmw, 0, wname);   /* 260 characters, the limit */
        CHECK(a != 0ULL, 2085);
        wname[260] = 0x00E9U;
        wname[261] = 0U;
        CHECK(t_mutex_w(fn_cmw, 0, wname) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_NAME, 2086);   /* 261 characters */
        CHECK(t_h1(fn_close, a) == WIN32_TRUE, 2087);

        /* Re-creating an event ignores the new parameters: it stays auto-reset
         * and unsignaled, and a signal is consumed by one wait. */
        const uint64_t e1 = t_event_a(fn_cea, NULL, 0, 0, "Ev");
        const uint64_t e2 = t_event_a(fn_cea, NULL, 1, 1, "Ev");
        CHECK(e1 != 0ULL && e2 != 0ULL && e1 != e2 && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2032);
        CHECK(t_wait(fn_wait, e2, 0U) == WIN32_WAIT_TIMEOUT, 2033);
        CHECK(t_h1(fn_set, e1) == WIN32_TRUE, 2034);
        CHECK(t_wait(fn_wait, e2, 0U) == WIN32_WAIT_OBJECT_0, 2035);
        CHECK(t_wait(fn_wait, e2, 0U) == WIN32_WAIT_TIMEOUT, 2036);
        CHECK(t_h1(fn_close, e1) == WIN32_TRUE && t_h1(fn_close, e2) == WIN32_TRUE, 2037);

        /* Manual reset stays signaled until reset. Unnamed objects never match. */
        const uint64_t mr = t_event_a(fn_cea, NULL, 1, 1, NULL);
        const uint64_t mr2 = t_event_a(fn_cea, NULL, 1, 0, NULL);
        CHECK(mr != 0ULL && mr2 != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2038);
        CHECK(t_wait(fn_wait, mr, 0U) == WIN32_WAIT_OBJECT_0 && t_wait(fn_wait, mr, 0U) == WIN32_WAIT_OBJECT_0, 2039);
        CHECK(t_wait(fn_wait, mr2, 0U) == WIN32_WAIT_TIMEOUT, 2040);   /* a separate object */
        CHECK(t_h1(fn_reset, mr) == WIN32_TRUE, 2041);
        CHECK(t_wait(fn_wait, mr, 0U) == WIN32_WAIT_TIMEOUT, 2042);

        /* A timeout that cannot end in a signal moves the guest clock. */
        const uint64_t clock_before = g_fake_tick_ms;
        CHECK(t_wait(fn_wait, mr, 100U) == WIN32_WAIT_TIMEOUT && g_fake_tick_ms - clock_before >= 100ULL, 2043);
        /* Waiting forever on something nothing can signal is refused, never "timed out". */
        CHECK(t_wait(fn_wait, mr, WIN32_INFINITE) == WIN32_WAIT_FAILED &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2044);
        CHECK(t_h1(fn_close, mr) == WIN32_TRUE && t_h1(fn_close, mr2) == WIN32_TRUE, 2045);

        /* Recursion: initial owner holds once, a wait takes it twice. */
        const uint64_t rm = t_mutex_a(fn_cma, NULL, 1, NULL);
        CHECK(rm != 0ULL, 2046);
        CHECK(t_wait(fn_wait, rm, 0U) == WIN32_WAIT_OBJECT_0, 2047);
        CHECK(t_h1(fn_rel, rm) == WIN32_TRUE && t_h1(fn_rel, rm) == WIN32_TRUE, 2048);
        CHECK(t_h1(fn_rel, rm) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_NOT_OWNER, 2049);
        CHECK(t_wait(fn_wait, rm, WIN32_INFINITE) == WIN32_WAIT_OBJECT_0, 2050);   /* a free mutex never blocks */
        CHECK(t_h1(fn_rel, rm) == WIN32_TRUE, 2051);

        /* The wrong kind of handle, an invalid one, and one that is not a sync object. */
        const uint64_t ev = t_event_a(fn_cea, NULL, 0, 0, NULL);
        CHECK(t_h1(fn_rel, ev) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2052);
        CHECK(t_h1(fn_set, rm) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2053);
        CHECK(t_h1(fn_reset, rm) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2054);
        CHECK(t_h1(fn_rel, 0x9999ULL) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2055);
        CHECK(t_wait(fn_wait, 0x9999ULL, 0U) == WIN32_WAIT_FAILED &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2056);
        CHECK(t_wait(fn_wait, h_stdout, 0U) == WIN32_WAIT_FAILED &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2057);

        /* A closed handle stays dead after its slot is reused. */
        CHECK(t_h1(fn_close, ev) == WIN32_TRUE, 2058);
        const uint64_t ev2 = t_event_a(fn_cea, NULL, 1, 1, NULL);
        CHECK(ev2 != 0ULL && ev2 != ev, 2059);
        CHECK(t_wait(fn_wait, ev, 0U) == WIN32_WAIT_FAILED &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2060);
        CHECK(t_wait(fn_wait, ev2, 0U) == WIN32_WAIT_OBJECT_0, 2061);
        CHECK(t_h1(fn_close, ev2) == WIN32_TRUE && t_h1(fn_close, rm) == WIN32_TRUE, 2062);

        /* Security attributes: a descriptor on a new object is refused, a bad
         * length is refused, and on an existing object they change nothing. */
        test_security_attributes_t sa = { sizeof(sa), 0U, 0ULL, 1, 0U };
        a = t_mutex_a(fn_cma, &sa, 0, "Sec");
        CHECK(a != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2063);
        sa.security_descriptor = 1ULL;
        CHECK(t_mutex_a(fn_cma, &sa, 0, "SecNew") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2064);
        CHECK(t_event_a(fn_cea, &sa, 0, 0, NULL) == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2065);
        b = t_mutex_a(fn_cma, &sa, 0, "Sec");   /* existing: attributes ignored */
        CHECK(b != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2066);
        sa.n_length = 4U;
        CHECK(t_mutex_a(fn_cma, &sa, 0, "SecBad") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 2067);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE && t_h1(fn_close, b) == WIN32_TRUE, 2068);

        /* A full handle table fails cleanly and leaks nothing: the name's
         * reference count is unchanged by the failed attempt. */
        const uint64_t keep = t_mutex_a(fn_cma, NULL, 0, "Leak");
        CHECK(keep != 0ULL, 2069);
        uint64_t fill[80];
        size_t filled = 0U;
        while (filled < 80U) {
            fill[filled] = t_event_a(fn_cea, NULL, 0, 0, NULL);
            if (fill[filled] == 0ULL) {
                break;
            }
            ++filled;
        }
        CHECK(filled > 0U && filled < 80U && win32_get_last_error(&rt) == WIN32_ERROR_NOT_ENOUGH_MEMORY, 2070);
        CHECK(t_mutex_a(fn_cma, NULL, 0, "Leak") == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_ENOUGH_MEMORY, 2071);   /* existing name, no slot */
        CHECK(t_h1(fn_close, keep) == WIN32_TRUE, 2072);
        for (size_t i = 0U; i < filled; ++i) {
            CHECK(t_h1(fn_close, fill[i]) == WIN32_TRUE, 2073);
        }
        a = t_mutex_a(fn_cma, NULL, 0, "Leak");   /* the failed call left no reference behind */
        CHECK(a != 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2074);
        CHECK(t_h1(fn_close, a) == WIN32_TRUE, 2075);
    }

    /* C stdio on the console streams. A stock MinGW program turns
     * fprintf(stderr, "text") into fwrite on stderr and reads input with
     * fgets(stdin): found by running one, where both silently did nothing. */
    {
        size_t mcount = 0U;
        const win32_export_entry_t *mtbl = win32_msvcrt_exports(&mcount);
        const win32_api_fn_t fn_iob = find_api(mtbl, mcount, "__iob_func");
        const win32_api_fn_t fn_fwrite = find_api(mtbl, mcount, "fwrite");
        const win32_api_fn_t fn_fputs = find_api(mtbl, mcount, "fputs");
        const win32_api_fn_t fn_fprintf = find_api(mtbl, mcount, "fprintf");
        const win32_api_fn_t fn_fgets = find_api(mtbl, mcount, "fgets");
        const win32_api_fn_t fn_fgetc = find_api(mtbl, mcount, "fgetc");
        const win32_api_fn_t fn_getc = find_api(mtbl, mcount, "getc");
        const win32_api_fn_t fn_ungetc = find_api(mtbl, mcount, "ungetc");
        const win32_api_fn_t fn_fread = find_api(mtbl, mcount, "fread");
        const win32_api_fn_t fn_feof = find_api(mtbl, mcount, "feof");
        const win32_api_fn_t fn_ferror = find_api(mtbl, mcount, "ferror");
        const win32_api_fn_t fn_clearerr = find_api(mtbl, mcount, "clearerr");
        const win32_api_fn_t fn_errno2 = find_api(mtbl, mcount, "_errno");
        CHECK(fn_iob != NULL && fn_fwrite != NULL && fn_fputs != NULL && fn_fprintf != NULL &&
              fn_fgets != NULL && fn_fgetc != NULL && fn_getc != NULL && fn_ungetc != NULL &&
              fn_fread != NULL && fn_feof != NULL && fn_ferror != NULL && fn_clearerr != NULL &&
              fn_errno2 != NULL, 2100);
        const uint64_t in_s = fn_iob(NULL);
        const uint64_t out_s = in_s + 48ULL;
        const uint64_t err_s = in_s + 96ULL;
        int32_t *en = (int32_t *)(uintptr_t)fn_errno2(NULL);

        /* Output: fwrite reaches the console on the right stream, whole. */
        g_console_capture_len = 0U;
        g_console_capture[0] = '\0';
        g_console_capture_stderr = -1;
        uint64_t fw[4] = { (uint64_t)(uintptr_t)"hello\n", 1ULL, 6ULL, out_s };
        CHECK(fn_fwrite(fw) == 6ULL, 2101);
        CHECK(g_console_capture_len == 6U && memcmp(g_console_capture, "hello\n", 6U) == 0 &&
              g_console_capture_stderr == 0, 2102);
        g_console_capture_len = 0U;
        fw[0] = (uint64_t)(uintptr_t)"abcdef";
        fw[1] = 2ULL;
        fw[2] = 3ULL;
        fw[3] = err_s;
        CHECK(fn_fwrite(fw) == 3ULL, 2103);   /* three items of two bytes */
        CHECK(g_console_capture_len == 6U && memcmp(g_console_capture, "abcdef", 6U) == 0 &&
              g_console_capture_stderr == 1, 2104);
        g_console_capture_len = 0U;
        fw[2] = 0ULL;
        CHECK(fn_fwrite(fw) == 0ULL && g_console_capture_len == 0U, 2105);   /* nothing asked, nothing written */
        *en = 0;
        fw[0] = (uint64_t)(uintptr_t)"x";
        fw[1] = 1ULL;
        fw[2] = 1ULL;
        fw[3] = in_s;   /* stdin is not writable */
        CHECK(fn_fwrite(fw) == 0ULL && *en == 9 && g_console_capture_len == 0U, 2106);
        fw[3] = 0ULL;   /* not a stream */
        CHECK(fn_fwrite(fw) == 0ULL && g_console_capture_len == 0U, 2107);
        uint64_t fs[2] = { (uint64_t)(uintptr_t)"xyz", err_s };
        fn_fputs(fs);
        CHECK(g_console_capture_len == 3U && memcmp(g_console_capture, "xyz", 3U) == 0 &&
              g_console_capture_stderr == 1, 2108);
        g_console_capture_len = 0U;
        uint64_t fpa[4] = { out_s, (uint64_t)(uintptr_t)"%d-%s", 42ULL, (uint64_t)(uintptr_t)"ok" };
        CHECK(fn_fprintf(fpa) == 5ULL && g_console_capture_len == 5U &&
              memcmp(g_console_capture, "42-ok", 5U) == 0, 2109);

        /* Input: lines come cooked as the C library sees them, CR LF as LF. */
        char ib[32];
        memset(ib, '#', sizeof(ib));
        g_test_input = "abc\ndef\r\n";
        g_test_input_pos = 0U;
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);
        uint64_t fg[3] = { (uint64_t)(uintptr_t)ib, 16ULL, in_s };
        CHECK(fn_fgets(fg) == (uint64_t)(uintptr_t)ib && strcmp(ib, "abc\n") == 0, 2110);
        CHECK(fn_fgets(fg) == (uint64_t)(uintptr_t)ib && strcmp(ib, "def\n") == 0, 2111);
        uint64_t one[1] = { in_s };
        CHECK(fn_feof(one) == 0ULL, 2112);
        CHECK(fn_fgets(fg) == 0ULL && fn_feof(one) != 0ULL && fn_ferror(one) == 0ULL, 2113);
        CHECK(fn_clearerr(one) == 0ULL && fn_feof(one) == 0ULL, 2114);

        /* A small buffer takes the line in pieces; a byte at a time works; pushback works. */
        g_test_input = "abcdef\nxy\n";
        g_test_input_pos = 0U;
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);
        fg[1] = 3ULL;
        CHECK(fn_fgets(fg) != 0ULL && strcmp(ib, "ab") == 0, 2115);
        CHECK(fn_fgets(fg) != 0ULL && strcmp(ib, "cd") == 0, 2116);
        CHECK(fn_fgets(fg) != 0ULL && strcmp(ib, "ef") == 0, 2117);
        CHECK(fn_fgets(fg) != 0ULL && strcmp(ib, "\n") == 0, 2118);
        CHECK(fn_fgetc(one) == (uint64_t)'x', 2119);
        uint64_t ug[2] = { (uint64_t)'q', in_s };
        CHECK(fn_ungetc(ug) == (uint64_t)'q', 2120);
        CHECK(fn_getc(one) == (uint64_t)'q' && fn_getc(one) == (uint64_t)'y' &&
              fn_getc(one) == (uint64_t)'\n', 2121);
        CHECK(fn_fgetc(one) == (uint64_t)(int64_t)-1 && fn_feof(one) != 0ULL, 2122);

        /* fread crosses line boundaries. */
        g_test_input = "12345\n67\n";
        g_test_input_pos = 0U;
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);
        memset(ib, 0, sizeof(ib));
        uint64_t fr[4] = { (uint64_t)(uintptr_t)ib, 1ULL, 5ULL, in_s };
        CHECK(fn_fread(fr) == 5ULL && memcmp(ib, "12345", 5U) == 0, 2123);
        fr[2] = 8ULL;
        CHECK(fn_fread(fr) == 4ULL && memcmp(ib, "\n67\n", 4U) == 0 && fn_feof(one) != 0ULL, 2124);

        /* A platform with no console input reports an error, not an empty file. */
        g_test_hooks.console_read = NULL;
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);
        *en = 0;
        fg[1] = 16ULL;
        CHECK(fn_fgets(fg) == 0ULL && fn_ferror(one) != 0ULL && fn_feof(one) == 0ULL && *en != 0, 2125);
        g_test_hooks.console_read = test_console_read;
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);
    }

    /* Imports a stock MinGW GUI program makes that the shim lacked: found by
     * running one, which faulted at the first unresolved call. */
    {
        size_t ucount = 0U;
        const win32_export_entry_t *utbl = win32_user32_exports(&ucount);
        size_t mcount2 = 0U;
        const win32_export_entry_t *mtbl2 = win32_msvcrt_exports(&mcount2);
        const win32_api_fn_t fn_lca = find_api(utbl, ucount, "LoadCursorA");
        const win32_api_fn_t fn_lcw = find_api(utbl, ucount, "LoadCursorW");
        const win32_api_fn_t fn_mbl = find_api(mtbl2, mcount2, "_ismbblead");
        CHECK(fn_lca != NULL && fn_lcw != NULL && fn_mbl != NULL, 2130);

        /* The stock cursors come back as stable, distinct, non-NULL handles. */
        uint64_t lc[2] = { 0ULL, 32512ULL };   /* IDC_ARROW */
        const uint64_t arrow = fn_lca(lc);
        lc[1] = 32513ULL;                       /* IDC_IBEAM */
        const uint64_t ibeam = fn_lca(lc);
        lc[1] = 32512ULL;
        CHECK(arrow != 0ULL && ibeam != 0ULL && arrow != ibeam && fn_lca(lc) == arrow &&
              fn_lcw(lc) == arrow, 2131);
        /* Anything else is refused: no cursor resources are loaded, and a
         * made-up handle would be a fake success. */
        lc[1] = 5ULL;
        CHECK(fn_lca(lc) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2132);
        lc[1] = (uint64_t)(uintptr_t)"mycursor";
        CHECK(fn_lca(lc) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2133);
        lc[0] = 0x400000ULL;                    /* a module's own cursor resource */
        lc[1] = 101ULL;
        CHECK(fn_lca(lc) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2134);

        /* No byte leads a double-byte character in the single-byte code page in use. */
        uint64_t mb[1] = { 0x81ULL };
        CHECK(fn_mbl(mb) == 0ULL, 2135);
        mb[0] = (uint64_t)'A';
        CHECK(fn_mbl(mb) == 0ULL, 2136);

        /* _acmdln is the command line the guest was started with. */
        char **acmdln = (char **)win32_msvcrt_lookup_data("msvcrt.dll", "_acmdln");
        CHECK(acmdln != NULL && *acmdln != NULL && strcmp(*acmdln, "extra.exe arg") == 0, 2137);
    }

    /* scanf family: string, stream and va_list sources over one engine. */
    {
        size_t scount = 0U;
        const win32_export_entry_t *stbl = win32_msvcrt_exports(&scount);
        const win32_api_fn_t fn_sscanf = find_api(stbl, scount, "sscanf");
        const win32_api_fn_t fn_scanf = find_api(stbl, scount, "scanf");
        const win32_api_fn_t fn_fscanf = find_api(stbl, scount, "fscanf");
        const win32_api_fn_t fn_vsscanf = find_api(stbl, scount, "vsscanf");
        const win32_api_fn_t fn_iob2 = find_api(stbl, scount, "__iob_func");
        CHECK(fn_sscanf != NULL && fn_scanf != NULL && fn_fscanf != NULL && fn_vsscanf != NULL &&
              fn_iob2 != NULL, 2140);

        int32_t i1 = 0, i2 = 0, n = -1;
        uint32_t ux = 0U;
        char word[16];
        uint64_t a[12];
        memset(a, 0, sizeof(a));
        memset(word, 0, sizeof(word));
        a[0] = (uint64_t)(uintptr_t)"  -42 0x1F hello rest";
        a[1] = (uint64_t)(uintptr_t)"%d %x %5s%n";
        a[2] = (uint64_t)(uintptr_t)&i1;
        a[3] = (uint64_t)(uintptr_t)&ux;
        a[4] = (uint64_t)(uintptr_t)word;
        a[5] = (uint64_t)(uintptr_t)&n;
        CHECK((int64_t)fn_sscanf(a) == 3 && i1 == -42 && ux == 0x1FU &&
              strcmp(word, "hello") == 0 && n == 16, 2141);

        /* %i picks the base from the prefix; '*' skips without assigning. */
        a[0] = (uint64_t)(uintptr_t)"010 077 0x10";
        a[1] = (uint64_t)(uintptr_t)"%i %*i %i";
        a[2] = (uint64_t)(uintptr_t)&i1;
        a[3] = (uint64_t)(uintptr_t)&i2;
        CHECK((int64_t)fn_sscanf(a) == 2 && i1 == 8 && i2 == 16, 2142);

        /* Scan sets, %c with a width, and a literal match. */
        char cs[8];
        char set[8];
        memset(cs, 0, sizeof(cs));
        memset(set, 0, sizeof(set));
        a[0] = (uint64_t)(uintptr_t)"abc:key=val";
        a[1] = (uint64_t)(uintptr_t)"%3c:%[^=]=";
        a[2] = (uint64_t)(uintptr_t)cs;
        a[3] = (uint64_t)(uintptr_t)set;
        CHECK((int64_t)fn_sscanf(a) == 2 && memcmp(cs, "abc", 3U) == 0 && strcmp(set, "key") == 0, 2143);

        /* Floats: %f stores a float, %lf a double. */
        float fv = 0.0f;
        double dv = 0.0;
        a[0] = (uint64_t)(uintptr_t)"1.5 -2.25e2";
        a[1] = (uint64_t)(uintptr_t)"%f %lf";
        a[2] = (uint64_t)(uintptr_t)&fv;
        a[3] = (uint64_t)(uintptr_t)&dv;
        CHECK((int64_t)fn_sscanf(a) == 2 && fv == 1.5f && dv == -225.0, 2144);

        /* A mismatch stops at the count so far; empty input is EOF. */
        a[0] = (uint64_t)(uintptr_t)"7 x";
        a[1] = (uint64_t)(uintptr_t)"%d %d";
        a[2] = (uint64_t)(uintptr_t)&i1;
        a[3] = (uint64_t)(uintptr_t)&i2;
        i2 = 99;
        CHECK((int64_t)fn_sscanf(a) == 1 && i1 == 7 && i2 == 99, 2145);
        a[0] = (uint64_t)(uintptr_t)"   ";
        CHECK((int64_t)fn_sscanf(a) == -1, 2146);

        /* 64-bit and short sizes. */
        int64_t big = 0;
        int16_t sh = 0;
        a[0] = (uint64_t)(uintptr_t)"-9000000000 70000";
        a[1] = (uint64_t)(uintptr_t)"%lld %hd";
        a[2] = (uint64_t)(uintptr_t)&big;
        a[3] = (uint64_t)(uintptr_t)&sh;
        CHECK((int64_t)fn_sscanf(a) == 2 && big == -9000000000LL && sh == (int16_t)70000, 2147);

        /* vsscanf reads its pointers from a Win64 va_list (8-byte slots). */
        uint64_t va[2] = { (uint64_t)(uintptr_t)&i1, (uint64_t)(uintptr_t)&i2 };
        uint64_t v[3] = { (uint64_t)(uintptr_t)"5,6", (uint64_t)(uintptr_t)"%d,%d",
                          (uint64_t)(uintptr_t)va };
        CHECK((int64_t)fn_vsscanf(v) == 2 && i1 == 5 && i2 == 6, 2148);

        /* scanf and fscanf(stdin) read the console across lines. */
        g_test_input = "12 34\nname\n";
        g_test_input_pos = 0U;
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);
        a[0] = (uint64_t)(uintptr_t)"%d%d";
        a[1] = (uint64_t)(uintptr_t)&i1;
        a[2] = (uint64_t)(uintptr_t)&i2;
        CHECK((int64_t)fn_scanf(a) == 2 && i1 == 12 && i2 == 34, 2149);
        memset(word, 0, sizeof(word));
        a[0] = fn_iob2(NULL);
        a[1] = (uint64_t)(uintptr_t)"%15s";
        a[2] = (uint64_t)(uintptr_t)word;
        CHECK((int64_t)fn_fscanf(a) == 1 && strcmp(word, "name") == 0, 2150);
        a[1] = (uint64_t)(uintptr_t)"%d";
        a[2] = (uint64_t)(uintptr_t)&i1;
        CHECK((int64_t)fn_fscanf(a) == -1, 2151);
        win32_msvcrt_reset(&rt);
        win32_kernel32_reset(&rt);

        /* printf family on the same formatter: buffers get the C99 length. */
        const win32_api_fn_t fn_snprintf = find_api(stbl, scount, "snprintf");
        const win32_api_fn_t fn_sprintf = find_api(stbl, scount, "sprintf");
        const win32_api_fn_t fn_vsnprintf = find_api(stbl, scount, "vsnprintf");
        const win32_api_fn_t fn_printf = find_api(stbl, scount, "printf");
        CHECK(fn_snprintf != NULL && fn_sprintf != NULL && fn_vsnprintf != NULL && fn_printf != NULL, 2152);
        char pb[16];
        memset(pb, 'Z', sizeof(pb));
        uint64_t sp[12];
        memset(sp, 0, sizeof(sp));
        sp[0] = (uint64_t)(uintptr_t)pb;
        sp[1] = 8ULL;
        sp[2] = (uint64_t)(uintptr_t)"%s=%d";
        sp[3] = (uint64_t)(uintptr_t)"width";
        sp[4] = (uint64_t)(uint32_t)-77;
        CHECK((int64_t)fn_snprintf(sp) == 9 && strcmp(pb, "width=-") == 0, 2153);
        sp[1] = 0ULL;
        pb[0] = 'Q';
        CHECK((int64_t)fn_snprintf(sp) == 9 && pb[0] == 'Q', 2154);
        sp[1] = (uint64_t)(uintptr_t)"%x/%u";
        sp[2] = 255ULL;
        sp[3] = 7ULL;
        CHECK((int64_t)fn_sprintf(sp) == 4 && strcmp(pb, "ff/7") == 0, 2155);
        uint64_t vslots[1] = { 42ULL };
        uint64_t vs[4] = { (uint64_t)(uintptr_t)pb, sizeof(pb), (uint64_t)(uintptr_t)"n%d",
                           (uint64_t)(uintptr_t)vslots };
        CHECK((int64_t)fn_vsnprintf(vs) == 3 && strcmp(pb, "n42") == 0, 2156);
        g_console_capture_len = 0U;
        memset(g_console_capture, 0, sizeof(g_console_capture));
        sp[0] = (uint64_t)(uintptr_t)"p%c\n";
        sp[1] = (uint64_t)'!';
        CHECK((int64_t)fn_printf(sp) == 3 && g_console_capture_len == 3U &&
              memcmp(g_console_capture, "p!\n", 3U) == 0 && !g_console_capture_stderr, 2157);
    }

    /* user32 message queue: input routed by hit test, capture and focus;
     * filtered removal; virtual keys translated to characters. */
    {
        size_t ucount = 0U;
        const win32_export_entry_t *utbl = win32_user32_exports(&ucount);
        const win32_api_fn_t fn_rc = find_api(utbl, ucount, "RegisterClassA");
        const win32_api_fn_t fn_rcx = find_api(utbl, ucount, "RegisterClassExA");
        const win32_api_fn_t fn_cw = find_api(utbl, ucount, "CreateWindowExA");
        const win32_api_fn_t fn_sw = find_api(utbl, ucount, "ShowWindow");
        const win32_api_fn_t fn_peek = find_api(utbl, ucount, "PeekMessageA");
        const win32_api_fn_t fn_get = find_api(utbl, ucount, "GetMessageA");
        const win32_api_fn_t fn_tm = find_api(utbl, ucount, "TranslateMessage");
        const win32_api_fn_t fn_li = find_api(utbl, ucount, "LoadIconA");
        CHECK(fn_rc != NULL && fn_rcx != NULL && fn_cw != NULL && fn_sw != NULL && fn_peek != NULL &&
              fn_get != NULL && fn_tm != NULL && fn_li != NULL, 2160);
        win32_user32_gdi_reset(&rt);

        /* RegisterClassExA checks cbSize and shares the class table. */
        WIN32_WNDCLASSEXA wcx;
        memset(&wcx, 0, sizeof(wcx));
        wcx.cbSize = 48U;
        wcx.lpfnWndProc = (uint64_t)(uintptr_t)test_wndproc;
        wcx.lpszClassName = "probeX";
        uint64_t one[1] = { (uint64_t)(uintptr_t)&wcx };
        CHECK(fn_rcx(one) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 2161);
        wcx.cbSize = (uint32_t)sizeof(wcx);
        CHECK(fn_rcx(one) != 0ULL, 2162);
        WIN32_WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = (uint64_t)(uintptr_t)test_wndproc;
        wc.lpszClassName = "PROBEX";
        one[0] = (uint64_t)(uintptr_t)&wc;
        CHECK(fn_rc(one) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_CLASS_EXISTS, 2163);

        /* Stock icons only. */
        uint64_t li[2] = { 0ULL, 32512ULL };
        CHECK(fn_li(li) != 0ULL, 2164);
        li[1] = 7ULL;
        CHECK(fn_li(li) == 0ULL && win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2165);

        /* Two overlapping visible windows; B is created last, so on top. */
        uint64_t cw[12];
        memset(cw, 0, sizeof(cw));
        cw[1] = (uint64_t)(uintptr_t)"probeX";
        cw[3] = 0x80000000ULL | WIN32_WS_VISIBLE;   /* WS_POPUP: no frame, so client area = window */
        cw[4] = 10ULL; cw[5] = 10ULL; cw[6] = 200ULL; cw[7] = 100ULL;
        const uint64_t ha = fn_cw(cw);
        cw[4] = 100ULL; cw[5] = 50ULL; cw[6] = 200ULL; cw[7] = 100ULL;
        const uint64_t hb = fn_cw(cw);
        CHECK(ha != 0ULL && hb != 0ULL && ha != hb, 2166);

        WIN32_MSG m;
        uint64_t pk[5] = { (uint64_t)(uintptr_t)&m, 0ULL, 0ULL, 0ULL, 1ULL };
        /* Drain the initial paints. */
        while (fn_peek(pk) != 0ULL) { }

        /* A click where both overlap goes to B, in B's client coordinates. */
        g_test_events_n = 0U;
        test_push_event(WIN32_WM_LBUTTONDOWN, 1ULL, test_point(120, 60));
        test_push_event(WIN32_WM_MOUSEMOVE, 1ULL, test_point(5, 5));  /* captured by B */
        test_push_event(WIN32_WM_LBUTTONUP, 0ULL, test_point(6, 6));
        test_push_event(WIN32_WM_LBUTTONDOWN, 1ULL, test_point(20, 20)); /* only A */
        g_test_hooks.poll_input = test_poll_input;
        CHECK(fn_peek(pk) != 0ULL && m.hwnd == hb && m.message == WIN32_WM_LBUTTONDOWN &&
              m.lParam == test_point(20, 10), 2167);
        CHECK(fn_peek(pk) != 0ULL && m.hwnd == hb && m.message == WIN32_WM_MOUSEMOVE &&
              m.lParam == test_point(-95, -45), 2168);
        CHECK(fn_peek(pk) != 0ULL && m.hwnd == hb && m.message == WIN32_WM_LBUTTONUP, 2169);
        CHECK(fn_peek(pk) != 0ULL && m.hwnd == ha && m.message == WIN32_WM_LBUTTONDOWN &&
              m.lParam == test_point(10, 10), 2170);

        /* The click raised and focused A: keys go there. */
        g_test_events_n = 0U;
        g_test_events_pos = 0U;
        test_push_event(WIN32_WM_LBUTTONUP, 0ULL, test_point(20, 20));
        test_push_event(WIN32_WM_KEYDOWN, 0x41ULL, 0LL);   /* 'A' */

        /* A filtered peek skips the earlier button message and takes the first key. */
        pk[2] = WIN32_WM_KEYFIRST;
        pk[3] = WIN32_WM_KEYLAST;
        CHECK(fn_peek(pk) != 0ULL && m.hwnd == ha && m.message == WIN32_WM_KEYDOWN && m.wParam == 0x41ULL, 2171);
        pk[2] = 0ULL;
        pk[3] = 0ULL;
        CHECK(fn_peek(pk) != 0ULL && m.message == WIN32_WM_LBUTTONUP, 2172);

        /* Translation uses the shift, control and caps lock state as of the
         * last routed key, so each key is routed and translated in turn. */
        win32_user32_gdi_reset(&rt);
        CHECK(fn_rcx((uint64_t[]){ (uint64_t)(uintptr_t)&wcx }) != 0ULL, 2173);
        cw[4] = 0ULL; cw[5] = 0ULL;
        const uint64_t hc = fn_cw(cw);
        CHECK(hc != 0ULL, 2174);
        while (fn_peek(pk) != 0ULL) { }
        static const struct { uint32_t msg; uint64_t vk; uint32_t want; } keys[] = {
            { WIN32_WM_KEYDOWN, 0x41ULL, 'a' },
            { WIN32_WM_KEYDOWN, 0x10ULL, 0U },
            { WIN32_WM_KEYDOWN, 0x42ULL, 'B' },
            { WIN32_WM_KEYDOWN, 0x32ULL, '@' },
            { WIN32_WM_KEYUP,   0x10ULL, 0U },
            { WIN32_WM_KEYDOWN, 0xBDULL, '-' },
            { WIN32_WM_KEYDOWN, 0x14ULL, 0U },   /* caps lock on */
            { WIN32_WM_KEYDOWN, 0x43ULL, 'C' },
            { WIN32_WM_KEYDOWN, 0x0DULL, '\r' },
            { WIN32_WM_KEYDOWN, 0x70ULL, 0U },
        };
        for (size_t k = 0U; k < sizeof(keys) / sizeof(keys[0]); ++k) {
            g_test_events_n = 0U;
            g_test_events_pos = 0U;
            test_push_event(keys[k].msg, keys[k].vk, 0LL);
            CHECK(fn_peek(pk) != 0ULL && m.hwnd == hc && m.message == keys[k].msg &&
                  m.wParam == keys[k].vk, 2175);
            const uint64_t tm[1] = { (uint64_t)(uintptr_t)&m };
            const uint64_t translated = fn_tm(tm);
            if (keys[k].want == 0U) {
                CHECK(translated == 0ULL && fn_peek(pk) == 0ULL, 2176);
            } else {
                CHECK(translated != 0ULL && fn_peek(pk) != 0ULL && m.message == WIN32_WM_CHAR &&
                      m.wParam == keys[k].want, 2177);
            }
        }

        /* Hidden windows take no clicks; a click on the desktop goes nowhere. */
        const uint64_t hide[2] = { hc, (uint64_t)WIN32_SW_HIDE };
        (void)fn_sw(hide);
        g_test_events_n = 0U;
        g_test_events_pos = 0U;
        test_push_event(WIN32_WM_LBUTTONDOWN, 1ULL, test_point(5, 5));
        test_push_event(WIN32_WM_KEYDOWN, 0x41ULL, 0LL);
        CHECK(fn_peek(pk) == 0ULL, 2178);

        /* GetMessage with an empty queue and no wait hook ends the loop with WM_QUIT. */
        memset(&m, 0xAB, sizeof(m));
        const uint64_t gm[4] = { (uint64_t)(uintptr_t)&m, 0ULL, 0ULL, 0ULL };
        CHECK(fn_get(gm) == 0ULL && m.message == WIN32_WM_QUIT && m.wParam == 0ULL && m.hwnd == 0ULL, 2179);
        /* With a wait hook, GetMessage waits for the event it then returns. */
        g_test_events_n = 0U;
        g_test_events_pos = 0U;
        (void)fn_sw((uint64_t[]){ hc, 5ULL });
        while (fn_peek(pk) != 0ULL) { }
        g_test_wait_event = 1;
        g_test_hooks.wait_input = test_wait_input;
        CHECK(fn_get(gm) == 1ULL && m.message == WIN32_WM_KEYDOWN && m.hwnd == hc && m.wParam == 0x58ULL, 2180);
        CHECK(fn_get(gm) == 0ULL && m.message == WIN32_WM_QUIT, 2181);
        g_test_hooks.wait_input = NULL;
        g_test_hooks.poll_input = NULL;
        win32_user32_gdi_reset(&rt);
    }

    /* ---- DeleteFileA, FlushFileBuffers and CREATE_NEW ---- */
    {
        const win32_platform_hooks_t saved = g_test_hooks;
        memset(g_mem_files, 0, sizeof(g_mem_files));
        g_mem_syncs = 0U;
        g_mem_delete_error = WIN32_ERROR_SUCCESS;
        g_mem_reads = 0U;
        g_mem_writes = 0U;
        g_mem_write_max = SIZE_MAX;
        g_mem_write_error = WIN32_ERROR_SUCCESS;
        const win32_api_fn_t fn_delete = find_api(tbl, count, "DeleteFileA");
        const win32_api_fn_t fn_flush = find_api(tbl, count, "FlushFileBuffers");
        CHECK(fn_delete != NULL && fn_flush != NULL, 2200);
        const char *const path = "D:\\A.TXT";
        const uint64_t del[1] = { (uint64_t)(uintptr_t)path };
        const uint64_t del_same[1] = { (uint64_t)(uintptr_t)"d://a.txt" };
        uint64_t open_args[7] = { (uint64_t)(uintptr_t)path, WIN32_GENERIC_READ,
                                  WIN32_FILE_SHARE_READ | WIN32_FILE_SHARE_WRITE | WIN32_FILE_SHARE_DELETE,
                                  0ULL, WIN32_OPEN_EXISTING, 0ULL, 0ULL };
        uint64_t h[1];

        /* Without the hooks both calls are not supported. */
        CHECK(fn_delete(del) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2201);
        g_test_hooks.file_read = mem_file_read;
        (void)mem_file_create(NULL, path);
        h[0] = fn_createfile(open_args);
        CHECK(h[0] != WIN32_INVALID_HANDLE_VALUE, 2202);
        CHECK(fn_flush(h) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2203);
        g_test_hooks.file_create = mem_file_create;
        g_test_hooks.file_sync = mem_file_sync;
        g_test_hooks.file_delete = mem_file_delete;
        g_test_hooks.file_write = mem_file_write;

        /* FlushFileBuffers: a disk file reaches the hook, nothing else does. */
        CHECK(fn_flush(h) == WIN32_TRUE && g_mem_syncs == 1U &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2204);
        const uint64_t console[1] = { h_stdout };
        CHECK(fn_flush(console) == WIN32_FALSE && g_mem_syncs == 1U &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2205);

        /* An open handle blocks the delete, under any spelling of the path. */
        CHECK(fn_delete(del) == WIN32_FALSE && mem_find(path) >= 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_SHARING_VIOLATION, 2206);
        CHECK(fn_delete(del_same) == WIN32_FALSE && mem_find(path) >= 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_SHARING_VIOLATION, 2207);
        CHECK(fn_close(h) == WIN32_TRUE, 2208);
        CHECK(fn_flush(h) == WIN32_FALSE && g_mem_syncs == 1U &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_HANDLE, 2209);

        /* A hook error is passed on and the file stays. */
        g_mem_delete_error = WIN32_ERROR_NOT_READY;
        CHECK(fn_delete(del) == WIN32_FALSE && mem_find(path) >= 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_READY, 2210);
        g_mem_delete_error = WIN32_ERROR_SUCCESS;

        CHECK(fn_delete(del) == WIN32_TRUE && mem_find(path) < 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2211);
        CHECK(fn_createfile(open_args) == WIN32_INVALID_HANDLE_VALUE &&
              win32_get_last_error(&rt) == WIN32_ERROR_FILE_NOT_FOUND, 2212);
        CHECK(fn_delete(del) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_FILE_NOT_FOUND, 2213);

        /* CREATE_NEW after the delete; what a new file cannot honor fails. */
        open_args[4] = WIN32_CREATE_NEW;
        open_args[5] = 0x1ULL; /* FILE_ATTRIBUTE_READONLY */
        CHECK(fn_createfile(open_args) == WIN32_INVALID_HANDLE_VALUE && mem_find(path) < 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2214);
        open_args[5] = WIN32_FILE_ATTRIBUTE_NORMAL;
        h[0] = fn_createfile(open_args);
        CHECK(h[0] != WIN32_INVALID_HANDLE_VALUE && mem_find(path) >= 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2215);
        CHECK(fn_close(h) == WIN32_TRUE, 2216);
        CHECK(fn_createfile(open_args) == WIN32_INVALID_HANDLE_VALUE &&
              win32_get_last_error(&rt) == WIN32_ERROR_FILE_EXISTS, 2217);

        const uint64_t null_path[1] = { 0ULL };
        const uint64_t empty_path[1] = { (uint64_t)(uintptr_t)"" };
        CHECK(fn_delete(null_path) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 2218);
        CHECK(fn_delete(empty_path) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_INVALID_PARAMETER, 2219);
        char long_path[300];
        memset(long_path, 'a', sizeof(long_path) - 1U);
        long_path[sizeof(long_path) - 1U] = '\0';
        const uint64_t del_long[1] = { (uint64_t)(uintptr_t)long_path };
        CHECK(fn_delete(del_long) == WIN32_FALSE &&
              win32_get_last_error(&rt) == WIN32_ERROR_FILENAME_EXCED_RANGE, 2220);

        /* The write hook of the fake disk, flag by flag, and what it wrote
         * read back through CreateFileA and ReadFile. */
        const char *const wr = "D:\\W.BIN";
        const uint8_t *const abcdef = (const uint8_t *)"abcdef";
        size_t done = 0U;
        uint32_t (*const put)(void *, const char *, uint64_t, const uint8_t *, size_t, uint32_t, size_t *) =
            g_test_hooks.file_write;
        CHECK(put(NULL, wr, 0ULL, abcdef, 3U, 0U, &done) == WIN32_ERROR_FILE_NOT_FOUND &&
              mem_find(wr) < 0, 2240);
        CHECK(put(NULL, wr, 0ULL, abcdef, 3U, WIN32_HOOK_WRITE_CREATE, &done) == WIN32_ERROR_SUCCESS &&
              mem_holds(wr, "abc", 3U), 2241);
        CHECK(put(NULL, wr, 0ULL, abcdef, 1U, WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_EXCL, &done) ==
              WIN32_ERROR_FILE_EXISTS && mem_holds(wr, "abc", 3U), 2242);
        CHECK(mem_file_create(NULL, "d:\\w.bin") == WIN32_ERROR_FILE_EXISTS &&
              mem_holds(wr, "abc", 3U), 2243);
        CHECK(put(NULL, wr, 1ULL, abcdef + 5, 1U, 0U, &done) == WIN32_ERROR_SUCCESS &&
              mem_holds(wr, "afc", 3U), 2244);
        CHECK(put(NULL, wr, 0ULL, abcdef + 3, 2U, WIN32_HOOK_WRITE_APPEND, &done) == WIN32_ERROR_SUCCESS &&
              mem_holds(wr, "afcde", 5U), 2245);
        /* Shrink first, so the gap covers old bytes and must be zeroed. */
        CHECK(put(NULL, wr, 0ULL, abcdef, 1U, WIN32_HOOK_WRITE_TRUNC, &done) == WIN32_ERROR_SUCCESS &&
              mem_holds(wr, "a", 1U), 2246);
        CHECK(put(NULL, wr, 4ULL, abcdef + 1, 1U, 0U, &done) == WIN32_ERROR_SUCCESS &&
              mem_holds(wr, "a\0\0\0b", 5U), 2247);
        CHECK(put(NULL, wr, MEM_FILE_BYTES, abcdef, 1U, WIN32_HOOK_WRITE_TRUNC, &done) ==
              WIN32_ERROR_NOT_ENOUGH_MEMORY && mem_holds(wr, "a\0\0\0b", 5U), 2248);
        open_args[0] = (uint64_t)(uintptr_t)wr;
        open_args[4] = WIN32_OPEN_EXISTING;
        h[0] = fn_createfile(open_args);
        CHECK(h[0] != WIN32_INVALID_HANDLE_VALUE, 2249);
        uint8_t got[8];
        uint32_t got_n = 0U;
        const uint64_t rd[5] = { h[0], (uint64_t)(uintptr_t)got, sizeof(got),
                                 (uint64_t)(uintptr_t)&got_n, 0ULL };
        CHECK(fn_readfile(rd) == WIN32_TRUE && got_n == 5U && memcmp(got, "a\0\0\0b", 5U) == 0, 2250);
        CHECK(fn_close(h) == WIN32_TRUE, 2251);
        size_t real_size = 0U;
        memset(got, 0xEE, sizeof(got));
        CHECK(mem_file_read(NULL, wr, got, 1U, &real_size) == WIN32_ERROR_SUCCESS &&
              real_size == 5U && got[0] == 'a' && got[1] == 0xEEU, 2252);

        /* ---- CreateFileA for writing, and WriteFile to a file ---- */
        const win32_api_fn_t fn_write = find_api(tbl, count, "WriteFile");
        CHECK(fn_write != NULL, 2260);
        const char *const nf = "D:\\N.BIN";
        const uint32_t rw = WIN32_GENERIC_READ | WIN32_GENERIC_WRITE;
        const uint32_t all = WIN32_FILE_SHARE_READ | WIN32_FILE_SHARE_WRITE | WIN32_FILE_SHARE_DELETE;
#define T_OPEN(p, acc, shr, disp) \
        fn_createfile((uint64_t[]){ (uint64_t)(uintptr_t)(p), (acc), (shr), 0ULL, (disp), 0ULL, 0ULL })
#define T_WRITE(handle, bytes, len) \
        fn_write((uint64_t[]){ (handle), (uint64_t)(uintptr_t)(bytes), (len), (uint64_t)(uintptr_t)&n, 0ULL })
#define T_READ(handle) \
        fn_readfile((uint64_t[]){ (handle), (uint64_t)(uintptr_t)got, sizeof(got), (uint64_t)(uintptr_t)&n, 0ULL })
#define T_CLOSE(handle) fn_close((uint64_t[]){ (handle) })
#define T_FAILS(handle, code) \
        ((handle) == WIN32_INVALID_HANDLE_VALUE && win32_get_last_error(&rt) == (code))
        uint32_t n = 0U;
        for (int i = 0; i < MEM_FILES; ++i) {
            g_mem_files[i].exists = 0;
        }
        g_mem_writes = 0U;

        /* No file_write hook: write access fails first, whatever the disposition. */
        g_test_hooks.file_write = NULL;
        for (uint32_t disp = WIN32_CREATE_NEW; disp <= WIN32_TRUNCATE_EXISTING; ++disp) {
            CHECK(T_FAILS(T_OPEN(nf, WIN32_GENERIC_WRITE, all, disp), WIN32_ERROR_NOT_SUPPORTED) &&
                  mem_find(nf) < 0, 2261);
        }
        CHECK(T_FAILS(T_OPEN(nf, WIN32_FILE_APPEND_DATA, all, WIN32_OPEN_ALWAYS), WIN32_ERROR_NOT_SUPPORTED) &&
              mem_find(nf) < 0, 2262);
        g_test_hooks.file_write = mem_file_write;

        /* Truncating needs FILE_WRITE_DATA, and says so before looking. */
        for (uint32_t disp = WIN32_CREATE_ALWAYS; disp <= WIN32_TRUNCATE_EXISTING; disp += 3U) {
            CHECK(T_FAILS(T_OPEN(nf, WIN32_GENERIC_READ, all, disp), WIN32_ERROR_ACCESS_DENIED), 2263);
            CHECK(T_FAILS(T_OPEN(nf, WIN32_FILE_APPEND_DATA, all, disp), WIN32_ERROR_ACCESS_DENIED), 2264);
        }
        CHECK(g_mem_writes == 0U, 2265);
        CHECK(T_FAILS(T_OPEN(nf, rw, all, WIN32_TRUNCATE_EXISTING), WIN32_ERROR_FILE_NOT_FOUND) &&
              mem_find(nf) < 0 && g_mem_writes == 1U && g_mem_write_flags == WIN32_HOOK_WRITE_TRUNC, 2266);
        CHECK(T_FAILS(T_OPEN(nf, rw, all, WIN32_OPEN_EXISTING), WIN32_ERROR_FILE_NOT_FOUND) &&
              mem_find(nf) < 0, 2267);

        /* Creating: last error SUCCESS; read-only access goes to file_create. */
        g_mem_writes = 0U;
        uint64_t a = T_OPEN(nf, WIN32_GENERIC_READ, all, WIN32_OPEN_ALWAYS);
        CHECK(a != WIN32_INVALID_HANDLE_VALUE && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS &&
              mem_holds(nf, "", 0U) && g_mem_writes == 0U, 2268);
        CHECK(T_WRITE(a, "x", 1U) == WIN32_FALSE && n == 0U && g_mem_writes == 0U &&
              win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 2269);
        CHECK(T_CLOSE(a) == WIN32_TRUE, 2270);
        g_mem_files[mem_find(nf)].exists = 0;
        static const uint32_t creating[] = { WIN32_CREATE_NEW, WIN32_CREATE_ALWAYS, WIN32_OPEN_ALWAYS };
        for (size_t i = 0U; i < 3U; ++i) {
            a = T_OPEN(nf, rw, all, creating[i]);
            CHECK(a != WIN32_INVALID_HANDLE_VALUE && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS &&
                  mem_holds(nf, "", 0U), 2271);
            CHECK(g_mem_write_size == 0U && g_mem_write_offset == 0ULL &&
                  g_mem_write_flags == (WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_EXCL), 2272);
            CHECK(T_CLOSE(a) == WIN32_TRUE, 2273);
            if (i < 2U) {
                g_mem_files[mem_find(nf)].exists = 0;
            }
        }

        /* Two handles share the file; each has its own position. */
        a = T_OPEN(nf, rw, all, WIN32_OPEN_ALWAYS);
        CHECK(a != WIN32_INVALID_HANDLE_VALUE &&
              win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2274);
        CHECK(T_WRITE(a, "abc", 3U) == WIN32_TRUE && n == 3U && mem_holds(nf, "abc", 3U) &&
              g_mem_write_flags == 0U && g_mem_write_offset == 0ULL &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2275);
        uint64_t b = T_OPEN("d:/n.bin", WIN32_GENERIC_READ, all, WIN32_OPEN_EXISTING);
        CHECK(T_READ(b) == WIN32_TRUE && n == 3U && memcmp(got, "abc", 3U) == 0, 2276);
        CHECK(T_WRITE(a, "de", 2U) == WIN32_TRUE && n == 2U && g_mem_write_offset == 3ULL, 2277);
        CHECK(T_READ(b) == WIN32_TRUE && n == 2U && memcmp(got, "de", 2U) == 0, 2278);
        CHECK(T_READ(a) == WIN32_TRUE && n == 0U, 2279);
        CHECK(T_FAILS(T_OPEN(nf, rw, all, WIN32_CREATE_NEW), WIN32_ERROR_FILE_EXISTS) &&
              mem_holds(nf, "abcde", 5U), 2280);

        /* Truncating reads nothing, empties the shared file, moves no position. */
        g_mem_reads = 0U;
        uint64_t c = T_OPEN(nf, WIN32_GENERIC_WRITE, all, WIN32_TRUNCATE_EXISTING);
        CHECK(c != WIN32_INVALID_HANDLE_VALUE && win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS &&
              mem_holds(nf, "", 0U) && g_mem_reads == 0U && g_mem_write_offset == 0ULL &&
              g_mem_write_size == 0U && g_mem_write_flags == WIN32_HOOK_WRITE_TRUNC, 2281);
        CHECK(T_READ(c) == WIN32_FALSE && win32_get_last_error(&rt) == WIN32_ERROR_ACCESS_DENIED, 2282);
        CHECK(T_READ(b) == WIN32_TRUE && n == 0U, 2283);
        CHECK(T_WRITE(a, "Z", 1U) == WIN32_TRUE && n == 1U && mem_holds(nf, "\0\0\0\0\0Z", 6U), 2284);
        CHECK(T_READ(b) == WIN32_TRUE && n == 1U && got[0] == 'Z', 2285);
        CHECK(T_CLOSE(b) == WIN32_TRUE, 2286);
        b = T_OPEN(nf, WIN32_GENERIC_READ, all, WIN32_OPEN_EXISTING);
        CHECK(T_READ(b) == WIN32_TRUE && n == 6U && memcmp(got, "\0\0\0\0\0Z", 6U) == 0 &&
              g_mem_reads == 0U, 2287);
        CHECK(T_CLOSE(b) == WIN32_TRUE && T_CLOSE(c) == WIN32_TRUE && T_CLOSE(a) == WIN32_TRUE, 2288);
        a = T_OPEN(nf, rw, all, WIN32_CREATE_ALWAYS);
        CHECK(a != WIN32_INVALID_HANDLE_VALUE && mem_holds(nf, "", 0U) && g_mem_reads == 0U &&
              win32_get_last_error(&rt) == WIN32_ERROR_ALREADY_EXISTS, 2289);

        /* FILE_APPEND_DATA alone always writes at the end. */
        b = T_OPEN(nf, WIN32_FILE_APPEND_DATA, all, WIN32_OPEN_EXISTING);
        CHECK(T_WRITE(b, "12", 2U) == WIN32_TRUE && n == 2U &&
              g_mem_write_flags == WIN32_HOOK_WRITE_APPEND, 2290);
        CHECK(T_WRITE(a, "abc", 3U) == WIN32_TRUE && g_mem_write_flags == 0U && mem_holds(nf, "abc", 3U), 2291);
        CHECK(T_WRITE(b, "34", 2U) == WIN32_TRUE && mem_holds(nf, "abc34", 5U), 2292);
        CHECK(T_CLOSE(b) == WIN32_TRUE, 2293);

        /* A short write succeeds with its count; a partial error reports both. */
        g_mem_write_max = 2U;
        CHECK(T_WRITE(a, "WXYZ", 4U) == WIN32_TRUE && n == 2U && mem_holds(nf, "abcWX", 5U) &&
              win32_get_last_error(&rt) == WIN32_ERROR_SUCCESS, 2294);
        g_mem_write_error = WIN32_ERROR_NOT_READY;
        CHECK(T_WRITE(a, "QRST", 4U) == WIN32_FALSE && n == 2U && g_mem_write_offset == 5ULL &&
              mem_holds(nf, "abcWXQR", 7U) && win32_get_last_error(&rt) == WIN32_ERROR_NOT_READY, 2295);
        g_mem_write_max = 0U;
        CHECK(T_WRITE(a, "no", 2U) == WIN32_FALSE && n == 0U && mem_holds(nf, "abcWXQR", 7U), 2296);
        b = T_OPEN(nf, WIN32_GENERIC_READ, all, WIN32_OPEN_EXISTING);
        CHECK(T_READ(b) == WIN32_TRUE && n == 7U && memcmp(got, "abcWXQR", 7U) == 0, 2297);
        CHECK(T_CLOSE(b) == WIN32_TRUE, 2298);

        /* A failed disposition: the hook's error, no handle, the file as it was. */
        g_mem_write_error = WIN32_ERROR_PATH_NOT_FOUND;
        CHECK(T_FAILS(T_OPEN(nf, rw, all, WIN32_CREATE_ALWAYS), WIN32_ERROR_PATH_NOT_FOUND) &&
              mem_holds(nf, "abcWXQR", 7U), 2299);
        CHECK(T_FAILS(T_OPEN("D:\\O.BIN", rw, all, WIN32_CREATE_NEW), WIN32_ERROR_PATH_NOT_FOUND) &&
              mem_find("D:\\O.BIN") < 0, 2300);
        CHECK(T_FAILS(T_OPEN("D:\\O.BIN", rw, all, WIN32_TRUNCATE_EXISTING), WIN32_ERROR_PATH_NOT_FOUND), 2301);
        g_mem_write_error = WIN32_ERROR_SUCCESS;
        g_mem_write_max = SIZE_MAX;
        CHECK(T_WRITE(a, "!", 1U) == WIN32_TRUE && mem_holds(nf, "abcWXQR!", 8U), 2302);
        CHECK(T_FAILS(fn_createfile((uint64_t[]){ (uint64_t)(uintptr_t)nf, rw, all, 0ULL,
                          WIN32_CREATE_ALWAYS, 0x1ULL, 0ULL }), WIN32_ERROR_NOT_SUPPORTED) &&
              mem_holds(nf, "abcWXQR!", 8U), 2303);
        CHECK(T_CLOSE(a) == WIN32_TRUE, 2304);

        /* Write sharing, checked both ways and before the hook. */
        g_mem_writes = 0U;
        a = T_OPEN(nf, WIN32_GENERIC_READ, WIN32_FILE_SHARE_READ, WIN32_OPEN_EXISTING);
        CHECK(T_FAILS(T_OPEN(nf, WIN32_GENERIC_WRITE, all, WIN32_TRUNCATE_EXISTING),
                      WIN32_ERROR_SHARING_VIOLATION), 2305);
        CHECK(T_CLOSE(a) == WIN32_TRUE, 2306);
        a = T_OPEN(nf, WIN32_FILE_APPEND_DATA, all, WIN32_OPEN_EXISTING);
        CHECK(T_FAILS(T_OPEN(nf, WIN32_GENERIC_READ, WIN32_FILE_SHARE_READ, WIN32_OPEN_EXISTING),
                      WIN32_ERROR_SHARING_VIOLATION), 2307);
        CHECK(T_CLOSE(a) == WIN32_TRUE && g_mem_writes == 0U && mem_holds(nf, "abcWXQR!", 8U), 2308);

        /* No memory means no hook call. */
        a = T_OPEN(nf, rw, all, WIN32_OPEN_EXISTING);
        const size_t pool_at = rt.pool->offset;
        rt.pool->offset = rt.pool->capacity;
        static uint8_t big[MEM_FILE_BYTES + 8U];
        memset(big, 'k', sizeof(big));
        CHECK(T_WRITE(a, big, 100U) == WIN32_FALSE && n == 0U && g_mem_writes == 0U &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_ENOUGH_MEMORY, 2309);
        CHECK(T_FAILS(T_OPEN("D:\\O.BIN", rw, all, WIN32_OPEN_ALWAYS), WIN32_ERROR_NOT_ENOUGH_MEMORY) &&
              g_mem_writes == 0U && mem_find("D:\\O.BIN") < 0, 2310);
        rt.pool->offset = pool_at;

        /* Growing the shared buffer keeps what was in it. */
        b = T_OPEN(nf, WIN32_FILE_APPEND_DATA, all, WIN32_OPEN_EXISTING);
        c = T_OPEN(nf, WIN32_GENERIC_READ, all, WIN32_OPEN_EXISTING);
        CHECK(T_WRITE(b, big, 100U) == WIN32_TRUE && n == 100U, 2318);
        CHECK(T_READ(c) == WIN32_TRUE && n == 8U && memcmp(got, "abcWXQR!", 8U) == 0, 2319);
        CHECK(T_CLOSE(b) == WIN32_TRUE && T_CLOSE(c) == WIN32_TRUE, 2320);

        /* Backend disk limit propagation when the file exceeds mock disk capacity; zero bytes always succeed. */
        CHECK(T_WRITE(a, big, MEM_FILE_BYTES - 2U) == WIN32_TRUE && n == MEM_FILE_BYTES - 2U, 2311);
        CHECK(T_WRITE(a, "12", 2U) == WIN32_TRUE && n == 2U && g_mem_write_size == 2U &&
              g_mem_files[mem_find(nf)].size == MEM_FILE_BYTES, 2312);
        g_mem_writes = 0U;
        CHECK(T_WRITE(a, "5", 1U) == WIN32_FALSE && n == 0U &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_ENOUGH_MEMORY, 2313);
        g_mem_writes = 0U;
        CHECK(T_WRITE(a, "", 0U) == WIN32_TRUE && n == 0U && g_mem_writes == 0U, 2314);
        CHECK(memcmp(g_mem_files[mem_find(nf)].data, big, MEM_FILE_BYTES - 2U) == 0 &&
              memcmp(g_mem_files[mem_find(nf)].data + MEM_FILE_BYTES - 2U, "12", 2U) == 0, 2315);
        CHECK(T_CLOSE(a) == WIN32_TRUE, 2316);
        CHECK(mem_file_create(NULL, path) == WIN32_ERROR_SUCCESS, 2317);
#undef T_OPEN
#undef T_WRITE
#undef T_READ
#undef T_CLOSE
#undef T_FAILS

        /* Only the delete hook missing. */
        g_test_hooks.file_delete = NULL;
        CHECK(fn_delete(del) == WIN32_FALSE && mem_find(path) >= 0 &&
              win32_get_last_error(&rt) == WIN32_ERROR_NOT_SUPPORTED, 2221);
        g_test_hooks.file_delete = mem_file_delete;
        const int crt = crt_files_test(&rt);
        CHECK(crt == 0, crt);
        g_test_hooks = saved;
        const int memory = memory_test(&rt);
        CHECK(memory == 0, memory);
    }

    /* Export table sizes: kernel32, then with user32, gdi32, msvcrt and media/net. */
    size_t user32_count = 0U, gdi32_count = 0U, msvcrt_count = 0U, text_count = 0U, more_count = 0U, mn_count = 0U;
    (void)win32_user32_exports(&user32_count);
    (void)win32_user32_text_exports(&text_count);
    (void)win32_gdi32_exports(&gdi32_count);
    (void)win32_msvcrt_exports(&msvcrt_count);
    (void)win32_more_exports(&more_count);
    (void)win32_media_net_exports(&mn_count);
    const size_t total_exports = count + user32_count + text_count + gdi32_count + msvcrt_count + more_count + mn_count;

    CHECK(count >= 154U, 2230);
    CHECK(total_exports >= 500U, 2231);

    printf("KERNEL32_EXTRA_TEST=PASS apis=%zu exports=%zu\n", count, total_exports);
    return 0;
}