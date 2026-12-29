/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "user32_internal.h"
#include "kernel32_extra.h"

#define K32X_PROCESS_ID 4242U
#define K32X_THREAD_ID  4243U
#define K32X_TLS_SLOTS  64U
#define K32X_CMDLINE_W_CAP 1024U
#define K32X_WIDE_TMP_CAP 128U
#define K32X_ENV_BLOCK_CAP 512U
#define K32X_PATH_MAX      260U
#define K32X_CONSOLE_SCRATCH 256U
#define K32X_CONSOLE_MODE_MASK 0x000002FFU
#define K32X_CONSOLE_LINE_ECHO 0x00000006U /* ENABLE_LINE_INPUT, ENABLE_ECHO_INPUT */
#define K32X_DEFAULT_CONSOLE_MODE \
    (WIN32_ENABLE_PROCESSED_OUTPUT | WIN32_ENABLE_WRAP_AT_EOL_OUTPUT)
#define K32X_MODULE_HANDLE_BASE 0x4B3332444C4C0000ULL

static uint64_t g_tls_used_mask;
static uint64_t g_tls_values[K32X_TLS_SLOTS];
static uint16_t g_cmdline_w[K32X_CMDLINE_W_CAP];
static uint64_t g_tick_ms;  /* virtual fallback clock, see k32x_now_ms */
static uint64_t g_pointer_cookie;

static win32_api_fn_t g_heap_alloc_fn;
static win32_api_fn_t g_heap_realloc_fn;
static win32_api_fn_t g_heap_free_fn;

/* Global/Local memory objects. Fixed allocations are identified by their
 * pointer; moveable allocations by a synthetic handle, so Lock/Unlock/Free
 * can validate the object and track the lock count instead of succeeding
 * on any non-null value. */
#define K32X_GLOBAL_HANDLE_BASE 0x4B3332474C4F0000ULL
#define K32X_MAX_GLOBAL_BLOCKS  128U

typedef struct {
    uint64_t ptr;
    uint64_t size;
    uint32_t lock_count;
    uint8_t  active;
    uint8_t  moveable;
} k32x_global_entry_t;

static k32x_global_entry_t g_global_blocks[K32X_MAX_GLOBAL_BLOCKS];

typedef struct {
    const char *dll_name;
    const char *path;
    uint64_t    handle;
    uint32_t    load_count; /* explicit LoadLibrary references */
    uint8_t     import_ref; /* bound through the PE import table */
    uint8_t     pinned;     /* always loaded, cannot unload */
} k32x_module_t;

static k32x_module_t g_modules[] = {
    { "kernel32.dll", "C:\\Windows\\System32\\kernel32.dll",
      K32X_MODULE_HANDLE_BASE + 0ULL, 0U, 0U, 1U },
    { "user32.dll",   "C:\\Windows\\System32\\user32.dll",
      K32X_MODULE_HANDLE_BASE + 1ULL, 0U, 0U, 0U },
    { "gdi32.dll",    "C:\\Windows\\System32\\gdi32.dll",
      K32X_MODULE_HANDLE_BASE + 2ULL, 0U, 0U, 0U },
    { "msvcrt.dll",   "C:\\Windows\\System32\\msvcrt.dll",
      K32X_MODULE_HANDLE_BASE + 3ULL, 0U, 0U, 0U },
    { "advapi32.dll", "C:\\Windows\\System32\\advapi32.dll",
      K32X_MODULE_HANDLE_BASE + 4ULL, 0U, 0U, 0U },
    { "imm32.dll",    "C:\\Windows\\System32\\imm32.dll",
      K32X_MODULE_HANDLE_BASE + 5ULL, 0U, 0U, 0U },
    { "ole32.dll",    "C:\\Windows\\System32\\ole32.dll",
      K32X_MODULE_HANDLE_BASE + 6ULL, 0U, 0U, 0U },
    { "comdlg32.dll", "C:\\Windows\\System32\\comdlg32.dll",
      K32X_MODULE_HANDLE_BASE + 7ULL, 0U, 0U, 0U },
    { "comctl32.dll", "C:\\Windows\\System32\\comctl32.dll",
      K32X_MODULE_HANDLE_BASE + 8ULL, 0U, 0U, 0U },
    { "shlwapi.dll",  "C:\\Windows\\System32\\shlwapi.dll",
      K32X_MODULE_HANDLE_BASE + 9ULL, 0U, 0U, 0U },
    { "shell32.dll",  "C:\\Windows\\System32\\shell32.dll",
      K32X_MODULE_HANDLE_BASE + 10ULL, 0U, 0U, 0U },
    { "msvcp60.dll",  "C:\\Windows\\System32\\msvcp60.dll",
      K32X_MODULE_HANDLE_BASE + 11ULL, 0U, 0U, 0U },
    { "msimg32.dll",  "C:\\Windows\\System32\\msimg32.dll",
      K32X_MODULE_HANDLE_BASE + 12ULL, 0U, 0U, 0U },
    { "winmm.dll",    "C:\\Windows\\System32\\winmm.dll",
      K32X_MODULE_HANDLE_BASE + 13ULL, 0U, 0U, 0U },
    { "ws2_32.dll",   "C:\\Windows\\System32\\ws2_32.dll",
      K32X_MODULE_HANDLE_BASE + 14ULL, 0U, 0U, 0U },
    { "winhttp.dll",  "C:\\Windows\\System32\\winhttp.dll",
      K32X_MODULE_HANDLE_BASE + 15ULL, 0U, 0U, 0U },
    { "opengl32.dll", "C:\\Windows\\System32\\opengl32.dll",
      K32X_MODULE_HANDLE_BASE + 16ULL, 0U, 0U, 0U },
    { "gdiplus.dll",  "C:\\Windows\\System32\\gdiplus.dll",
      K32X_MODULE_HANDLE_BASE + 17ULL, 0U, 0U, 0U }
};
#define K32X_MODULE_COUNT (sizeof(g_modules) / sizeof(g_modules[0]))

typedef struct {
    const char *name;
    const char *value;
} k32x_env_entry_t;

static const k32x_env_entry_t g_env_entries[] = {
    { "PATH",       "C:\\Windows\\System32" },
    { "SystemRoot", "C:\\Windows" }
};
#define K32X_ENV_ENTRY_COUNT (sizeof(g_env_entries) / sizeof(g_env_entries[0]))

static uint16_t g_env_block[K32X_ENV_BLOCK_CAP];
static char g_cwd[K32X_PATH_MAX];
static char g_drive_cwd[26][K32X_PATH_MAX];
static uint64_t g_console_in_mode = K32X_DEFAULT_CONSOLE_MODE;
static uint64_t g_console_out_mode = K32X_DEFAULT_CONSOLE_MODE;
static uint32_t g_error_mode;


static win32_api_fn_t k32x_base_export(const char *name)
{
    size_t count = 0U;
    const win32_export_entry_t *tbl = win32_kernel32_exports(&count);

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

static int k32x_module_index_by_handle(uint64_t handle);
static int k32x_module_loaded(int idx);

/* File name for a module handle, or NULL when the handle is not a loaded
 * module. NULL/exe handle gives the executable name the runtime knows. */
static const char *k32x_module_file_name(const win32_runtime_t *rt,
                                         uint64_t module)
{
    if (rt == NULL || rt->peb == NULL) {
        return NULL;
    }
    if (module == 0ULL || module == rt->peb->ImageBaseAddress) {
        return rt->module_name;
    }
    const int idx = k32x_module_index_by_handle(module);
    if (idx < 0 || !k32x_module_loaded(idx)) {
        return NULL;
    }
    return g_modules[idx].path;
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

/* Strict UTF-8 to UTF-16LE decoder (handles 1..4 byte sequences and surrogate
 * pairs; invalid or truncated sequences emit U+FFFD). Returns number of
 * UTF-16 code units written, not counting the NUL terminator. */
static size_t k32x_utf8_to_utf16(const char *src, size_t src_len,
                                 uint16_t *dst, size_t dst_cap, int *out_truncated)
{
    size_t i = 0U, out = 0U;
    int trunc = 0;
    if (dst_cap == 0U) {
        if (out_truncated != NULL) *out_truncated = (src_len > 0U);
        return 0U;
    }
    while (i < src_len) {
        const uint8_t b0 = (uint8_t)src[i];
        uint32_t cp = 0xFFFDU;
        size_t step = 1U;
        if (b0 < 0x80U) {
            cp = b0;
        } else if ((b0 & 0xE0U) == 0xC0U && i + 1U < src_len) {
            const uint8_t b1 = (uint8_t)src[i + 1U];
            if ((b1 & 0xC0U) == 0x80U && b0 >= 0xC2U) {
                cp = ((uint32_t)(b0 & 0x1FU) << 6) | (uint32_t)(b1 & 0x3FU);
                step = 2U;
            }
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < src_len) {
            const uint8_t b1 = (uint8_t)src[i + 1U];
            const uint8_t b2 = (uint8_t)src[i + 2U];
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
                const uint32_t v = ((uint32_t)(b0 & 0x0FU) << 12) |
                                   ((uint32_t)(b1 & 0x3FU) << 6) |
                                   (uint32_t)(b2 & 0x3FU);
                if (v >= 0x800U && (v < 0xD800U || v > 0xDFFFU)) {
                    cp = v;
                    step = 3U;
                }
            }
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < src_len) {
            const uint8_t b1 = (uint8_t)src[i + 1U];
            const uint8_t b2 = (uint8_t)src[i + 2U];
            const uint8_t b3 = (uint8_t)src[i + 3U];
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
                const uint32_t v = ((uint32_t)(b0 & 0x07U) << 18) |
                                   ((uint32_t)(b1 & 0x3FU) << 12) |
                                   ((uint32_t)(b2 & 0x3FU) << 6) |
                                   (uint32_t)(b3 & 0x3FU);
                if (v >= 0x10000U && v <= 0x10FFFFU) {
                    cp = v;
                    step = 4U;
                }
            }
        }
        const size_t need = (cp > 0xFFFFU) ? 2U : 1U;
        if (out + need >= dst_cap) {
            trunc = 1;
            break;
        }
        if (cp > 0xFFFFU) {
            const uint32_t u = cp - 0x10000U;
            dst[out++] = (uint16_t)(0xD800U + (u >> 10));
            dst[out++] = (uint16_t)(0xDC00U + (u & 0x3FFU));
        } else {
            dst[out++] = (uint16_t)cp;
        }
        i += step;
    }
    dst[out] = 0U;
    if (out_truncated != NULL) *out_truncated = trunc;
    return out;
}

static uint64_t k32x_copy_wide_from_ansi(win32_runtime_t *rt, const char *src,
                                         uint16_t *dst, uint32_t cap)
{
    if (dst == NULL || cap == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    int truncated = 0;
    const size_t written = k32x_utf8_to_utf16(src, w32_strlen(src), dst, (size_t)cap, &truncated);
    win32_set_last_error(rt, truncated ? WIN32_ERROR_INSUFFICIENT_BUFFER : WIN32_ERROR_SUCCESS);
    return truncated ? (uint64_t)cap : (uint64_t)written;
}

/* Convert a UTF-16 string to a bounded ASCII buffer. Non-ASCII code units use
 * the required '?' fallback so malformed or non-ASCII names cannot escape. */
static size_t k32x_wide_to_ascii(const uint16_t *src, char *dst, size_t cap)
{
    size_t i = 0U;

    if (dst == NULL || cap == 0U) {
        return 0U;
    }
    if (src != NULL) {
        while (src[i] != 0U && (i + 1U) < cap) {
            const uint16_t wc = src[i];
            dst[i] = (wc <= 0x7FU) ? (char)wc : '?';
            ++i;
        }
    }
    dst[i] = '\0';
    return i;
}

static int k32x_dll_name_matches(const char *input, const char *dll_name)
{
    const char *base = input;

    if (input == NULL || dll_name == NULL) {
        return 0;
    }
    for (const char *p = input; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }

    const size_t base_len = w32_strlen(base);
    const size_t dll_len = w32_strlen(dll_name);
    if (base_len == dll_len) {
        return w32_strieq(base, dll_name);
    }
    if (dll_len > 4U && base_len == dll_len - 4U) {
        for (size_t i = 0U; i < base_len; ++i) {
            if (w32_tolower(base[i]) != w32_tolower(dll_name[i])) {
                return 0;
            }
        }
        return w32_strieq(dll_name + base_len, ".dll");
    }
    return 0;
}

static int k32x_dir_is_system32(const char *input, size_t dir_len)
{
    static const char system32[] = "C:\\Windows\\System32";

    if (dir_len != sizeof(system32) - 1U) {
        return 0;
    }
    for (size_t i = 0U; i < dir_len; ++i) {
        const char c = (input[i] == '/') ? '\\' : w32_tolower(input[i]);
        if (c != w32_tolower(system32[i])) {
            return 0;
        }
    }
    return 1;
}

/* Registered modules are the system copies: a bare name matches, and so
 * does the System32 path, but C:\evil\kernel32.dll is a different file
 * this layer cannot load, not the registered module. */
static int k32x_module_name_matches(const char *input,
                                    const k32x_module_t *module)
{
    const char *base = input;

    for (const char *p = input; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    if (base != input &&
        !k32x_dir_is_system32(input, (size_t)(base - input - 1))) {
        return 0;
    }
    return k32x_dll_name_matches(base, module->dll_name);
}

static int k32x_module_index_by_name(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return -1;
    }
    for (size_t i = 0U; i < K32X_MODULE_COUNT; ++i) {
        if (k32x_module_name_matches(name, &g_modules[i])) {
            return (int)i;
        }
    }
    return -1;
}

static int k32x_module_index_by_handle(uint64_t handle)
{
    for (size_t i = 0U; i < K32X_MODULE_COUNT; ++i) {
        if (g_modules[i].handle == handle) {
            return (int)i;
        }
    }
    return -1;
}

static int k32x_module_loaded(int idx)
{
    return g_modules[idx].pinned != 0U ||
           g_modules[idx].load_count > 0U ||
           g_modules[idx].import_ref != 0U;
}

uint64_t win32_module_loaded_handle(const char *name)
{
    const int idx = k32x_module_index_by_name(name);

    if (idx < 0 || !k32x_module_loaded(idx)) {
        return 0ULL;
    }
    return g_modules[idx].handle;
}

void win32_module_note_import(const char *dll_name)
{
    const int idx = k32x_module_index_by_name(dll_name);

    if (idx >= 0) {
        g_modules[idx].import_ref = 1U;
    }
}

static void k32x_cwd_ensure_init(void)
{
    if (g_cwd[0] == '\0') {
        g_cwd[0] = 'D';
        g_cwd[1] = ':';
        g_cwd[2] = '\\';
        g_cwd[3] = '\0';
        g_drive_cwd['D' - 'A'][0] = 'D';
        g_drive_cwd['D' - 'A'][1] = ':';
        g_drive_cwd['D' - 'A'][2] = '\\';
        g_drive_cwd['D' - 'A'][3] = '\0';
    }
}

static const char *k32x_cwd(void)
{
    k32x_cwd_ensure_init();
    return g_cwd;
}

static void k32x_env_put_char(size_t *pos, uint16_t wc)
{
    if ((*pos + 1U) < K32X_ENV_BLOCK_CAP) {
        g_env_block[*pos] = wc;
        *pos += 1U;
    }
}

static void k32x_build_environment(void)
{
    size_t pos = 0U;

    k32x_cwd_ensure_init();
    for (size_t d = 0U; d < 26U; ++d) {
        if (g_drive_cwd[d][0] == '\0') {
            continue;
        }
        const char *val = g_drive_cwd[d];
        const size_t need = 4U + w32_strlen(val) + 1U;
        if (pos + need + 1U >= K32X_ENV_BLOCK_CAP) {
            break;
        }
        k32x_env_put_char(&pos, (uint16_t)'=');
        k32x_env_put_char(&pos, (uint16_t)('A' + (char)d));
        k32x_env_put_char(&pos, (uint16_t)':');
        k32x_env_put_char(&pos, (uint16_t)'=');
        for (size_t i = 0U; val[i] != '\0'; ++i) {
            k32x_env_put_char(&pos, (uint16_t)(uint8_t)val[i]);
        }
        k32x_env_put_char(&pos, 0U);
    }
    for (size_t e = 0U; e < K32X_ENV_ENTRY_COUNT; ++e) {
        const char *name = g_env_entries[e].name;
        const char *value = g_env_entries[e].value;
        for (size_t i = 0U; name[i] != '\0'; ++i) {
            k32x_env_put_char(&pos, (uint16_t)(uint8_t)name[i]);
        }
        k32x_env_put_char(&pos, (uint16_t)'=');
        for (size_t i = 0U; value[i] != '\0'; ++i) {
            k32x_env_put_char(&pos, (uint16_t)(uint8_t)value[i]);
        }
        k32x_env_put_char(&pos, 0U);
    }
    k32x_env_put_char(&pos, 0U);
    if (pos < K32X_ENV_BLOCK_CAP) {
        g_env_block[pos] = 0U;
    }
}

static const char *k32x_lookup_env_value_a(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0U; i < K32X_ENV_ENTRY_COUNT; ++i) {
        if (w32_strieq(name, g_env_entries[i].name)) {
            return g_env_entries[i].value;
        }
    }
    if (name[0] == '=' && name[1] != '\0' && name[2] == ':' && name[3] == '\0') {
        const char c = w32_tolower(name[1]);
        if (c >= 'a' && c <= 'z') {
            k32x_cwd_ensure_init();
            const char *val = g_drive_cwd[(size_t)(c - 'a')];
            return val[0] != '\0' ? val : NULL;
        }
    }
    return NULL;
}

static const char *k32x_lookup_env_value_w(const uint16_t *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t e = 0U; e < K32X_ENV_ENTRY_COUNT; ++e) {
        size_t i = 0U;
        for (;;) {
            const uint16_t wc = name[i];
            const char c = g_env_entries[e].name[i];
            if (wc == 0U || c == '\0') {
                if (wc == 0U && c == '\0') {
                    return g_env_entries[e].value;
                }
                break;
            }
            if (wc > 0x7FU) {
                break;
            }
            if (w32_tolower((char)wc) != w32_tolower(c)) {
                break;
            }
            ++i;
        }
    }
    if (name[0] == (uint16_t)'=' && name[1] <= 0x7FU &&
        name[2] == (uint16_t)':' && name[3] == 0U) {
        const char c = w32_tolower((char)name[1]);
        if (c >= 'a' && c <= 'z') {
            k32x_cwd_ensure_init();
            const char *val = g_drive_cwd[(size_t)(c - 'a')];
            return val[0] != '\0' ? val : NULL;
        }
    }
    return NULL;
}

static int k32x_is_console_handle(uint64_t handle)
{
    return win32_kernel32_handle_file_type(handle) == WIN32_FILE_TYPE_CHAR;
}

static int k32x_std_handle_equals(uint64_t handle, uint32_t std_id)
{
    const win32_api_fn_t fn = k32x_base_export("GetStdHandle");
    uint64_t args[1];

    if (fn == NULL) {
        return 0;
    }
    args[0] = (uint64_t)std_id;
    return fn(args) == handle;
}

static int k32x_console_output_target(win32_runtime_t *rt, uint64_t handle, int *is_stderr)
{
    if (!k32x_is_console_handle(handle)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0;
    }
    if (k32x_std_handle_equals(handle, WIN32_STD_INPUT_HANDLE)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0;
    }
    *is_stderr = k32x_std_handle_equals(handle, WIN32_STD_ERROR_HANDLE) ? 1 : 0;
    return 1;
}

static void k32x_console_emit(win32_runtime_t *rt, int is_stderr, const char *data, size_t len)
{
    if (rt != NULL && rt->hooks != NULL && rt->hooks->console_write != NULL &&
        data != NULL && len > 0U) {
        rt->hooks->console_write(rt->hooks->ctx, is_stderr, data, len);
    }
}

static int k32x_console_has_sink(win32_runtime_t *rt)
{
    return rt != NULL && rt->hooks != NULL && rt->hooks->console_write != NULL;
}

static int k32x_console_input_target(win32_runtime_t *rt, uint64_t handle)
{
    if (!k32x_is_console_handle(handle) ||
        !k32x_std_handle_equals(handle, WIN32_STD_INPUT_HANDLE)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0;
    }
    return 1;
}

static uint64_t k32x_GetCurrentProcessId(const uint64_t *args)
{
    (void)args;
    return (uint64_t)K32X_PROCESS_ID;
}

static uint64_t k32x_GetCurrentThreadId(const uint64_t *args)
{
    (void)args;
    win32_runtime_t *rt = win32_runtime_active();
    if (rt != NULL && rt->hooks != NULL && rt->hooks->thread_current_id != NULL) {
        return (uint64_t)rt->hooks->thread_current_id(rt->hooks->ctx);
    }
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

static uint64_t k32x_GetVersion(const uint64_t *args)
{
    (void)args;
    return 0x0ECE0205ULL;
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
    const char *file_name = k32x_module_file_name(rt, module);
    if (file_name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    return k32x_copy_ansi(rt, file_name, dst, cap);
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
    const char *file_name = k32x_module_file_name(rt, module);
    if (file_name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    return k32x_copy_wide_from_ansi(rt, file_name, dst, cap);
}

static uint64_t k32x_GetCommandLineW(const uint64_t *args)
{
    (void)args;
    const win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->cmdline_ptr == NULL) {
        return 0ULL;
    }
    (void)k32x_utf8_to_utf16(rt->cmdline_ptr, w32_strlen(rt->cmdline_ptr),
                             g_cmdline_w, K32X_CMDLINE_W_CAP, NULL);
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

/* Monotonic milliseconds. With a platform clock this is real time and
 * consecutive reads may return the same value, as on Windows. Without one
 * (host tests) each read advances the virtual clock by 1 ms so delay loops
 * still terminate deterministically. */
static uint64_t k32x_now_ms(void)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (rt != NULL && rt->hooks != NULL && rt->hooks->tick_ms != NULL)
        return rt->hooks->tick_ms(rt->hooks->ctx);
    return ++g_tick_ms;
}

uint64_t win32_guest_now_ms(void)
{
    return k32x_now_ms();
}

static uint64_t k32x_GetTickCount(const uint64_t *args)
{
    (void)args;
    return (uint64_t)(uint32_t)k32x_now_ms();
}

static uint64_t k32x_GetTickCount64(const uint64_t *args)
{
    (void)args;
    return k32x_now_ms();
}

/* One thread, no scheduler. With a platform clock, Sleep really blocks:
 * through the sleep hook when present, else by waiting for the tick clock
 * to reach the deadline. Without a clock it moves the virtual clock. */
void win32_guest_sleep_ms(uint32_t ms)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (rt != NULL && rt->hooks != NULL && rt->hooks->sleep_ms != NULL) {
        rt->hooks->sleep_ms(rt->hooks->ctx, ms);
    } else if (rt != NULL && rt->hooks != NULL && rt->hooks->tick_ms != NULL) {
        const uint64_t deadline = k32x_now_ms() + ms;
        while (k32x_now_ms() < deadline) { }
    } else {
        g_tick_ms += ms;
    }
}

static uint64_t k32x_Sleep(const uint64_t *args)
{
    win32_guest_sleep_ms((uint32_t)args[0]);
    return 0ULL;
}

static uint64_t g_unhandled_filter;

/* Remembered and returned to the next caller; no exception is ever routed to it. */
static uint64_t k32x_SetUnhandledExceptionFilter(const uint64_t *args)
{
    const uint64_t previous = g_unhandled_filter;
    g_unhandled_filter = args[0];
    return previous;
}

/* No double-byte code page is supported, so no byte starts a pair. */
static uint64_t k32x_IsDBCSLeadByteEx(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

#define K32X_CP_UTF8 65001U

/* The ANSI and OEM code pages are UTF-8, as in a Windows program whose
 * manifest asks for it: text drawn or printed through an A function keeps
 * its Arabic. CP_ACP, CP_OEMCP, CP_MACCP and CP_THREAD_ACP are 0 to 3. */
static int k32x_is_utf8(uint32_t codepage) { return codepage == K32X_CP_UTF8 || codepage <= 3U; }

/* Decodes one UTF-8 sequence from the len bytes at s into *cp and returns its
 * length. A byte that does not begin a valid sequence (a stray continuation, an
 * overlong form, a surrogate, above U+10FFFF, or a cut-off tail) is U+FFFD and
 * counts as one byte, so decoding always advances. */
static size_t k32x_utf8_decode(const uint8_t *s, size_t len, uint32_t *cp)
{
    const uint8_t b = s[0];
    size_t need;
    uint32_t value, minimum;

    if (b < 0x80U) {
        *cp = b;
        return 1U;
    }
    if (b >= 0xC2U && b <= 0xDFU) { need = 1U; value = b & 0x1FU; minimum = 0x80U; }
    else if (b >= 0xE0U && b <= 0xEFU) { need = 2U; value = b & 0x0FU; minimum = 0x800U; }
    else if (b >= 0xF0U && b <= 0xF4U) { need = 3U; value = b & 0x07U; minimum = 0x10000U; }
    else { *cp = 0xFFFDU; return 1U; }
    if (len < need + 1U) {
        *cp = 0xFFFDU;
        return 1U;
    }
    for (size_t i = 1U; i <= need; ++i) {
        if ((s[i] & 0xC0U) != 0x80U) {
            *cp = 0xFFFDU;
            return 1U;
        }
        value = (value << 6) | (uint32_t)(s[i] & 0x3FU);
    }
    if (value < minimum || value > 0x10FFFFU || (value >= 0xD800U && value <= 0xDFFFU)) {
        *cp = 0xFFFDU;
        return 1U;
    }
    *cp = value;
    return need + 1U;
}

/* MultiByteToWideChar(codepage, flags, src, src_bytes, dst, dst_units).
 * UTF-8 is decoded properly; every other code page is read as Latin-1. A
 * negative src_bytes means "up to and including the NUL". With dst_units 0 it
 * returns the size needed; a buffer that is too small returns 0 and writes
 * nothing past it. */
static uint64_t k32x_MultiByteToWideChar(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t codepage = (uint32_t)args[0];
    const uint8_t *src = (const uint8_t *)(uintptr_t)args[2];
    int32_t src_bytes = (int32_t)args[3];
    uint16_t *dst = (uint16_t *)(uintptr_t)args[4];
    const int32_t dst_units = (int32_t)args[5];
    size_t used = 0U, pos = 0U;

    if (src == NULL || src_bytes == 0 || dst_units < 0 || (dst_units > 0 && dst == NULL)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (src_bytes < 0) {
        src_bytes = (int32_t)(w32_strlen((const char *)src) + 1U);
    }
    while (pos < (size_t)src_bytes) {
        uint32_t cp;
        size_t units;

        if (k32x_is_utf8(codepage)) {
            pos += k32x_utf8_decode(src + pos, (size_t)src_bytes - pos, &cp);
        } else {
            cp = src[pos++];
        }
        units = cp >= 0x10000U ? 2U : 1U;
        if (dst_units > 0) {
            if (used + units > (size_t)dst_units) {
                win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
                return 0ULL;
            }
            if (units == 2U) {
                dst[used] = (uint16_t)(0xD800U + ((cp - 0x10000U) >> 10));
                dst[used + 1U] = (uint16_t)(0xDC00U + ((cp - 0x10000U) & 0x3FFU));
            } else {
                dst[used] = (uint16_t)cp;
            }
        }
        used += units;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)used;
}

/* WideCharToMultiByte(codepage, flags, src, src_units, dst, dst_bytes,
 * default_char, used_default). UTF-8 is encoded properly (a lone surrogate
 * becomes U+FFFD); other code pages are Latin-1, and a character above U+00FF
 * becomes the default character, '?' unless one is given. */
/* The code point at src[*pos]; half a surrogate pair is U+FFFD. */
static uint32_t k32x_next_code_point(const uint16_t *src, size_t units, size_t *pos)
{
    const uint32_t cp = src[(*pos)++];
    if (cp >= 0xD800U && cp <= 0xDBFFU && *pos < units &&
        src[*pos] >= 0xDC00U && src[*pos] <= 0xDFFFU) {
        return 0x10000U + ((cp - 0xD800U) << 10) + ((uint32_t)src[(*pos)++] - 0xDC00U);
    }
    return (cp >= 0xD800U && cp <= 0xDFFFU) ? 0xFFFDU : cp;
}

static size_t k32x_utf8(uint32_t cp, uint8_t bytes[4])
{
    if (cp < 0x80U) {
        bytes[0] = (uint8_t)cp;
        return 1U;
    }
    const size_t n = cp < 0x800U ? 2U : cp < 0x10000U ? 3U : 4U;
    static const uint8_t lead[5] = { 0U, 0U, 0xC0U, 0xE0U, 0xF0U };
    bytes[0] = (uint8_t)(lead[n] | (cp >> (6U * (n - 1U))));
    for (size_t i = 1U; i < n; ++i) {
        bytes[i] = (uint8_t)(0x80U | ((cp >> (6U * (n - 1U - i))) & 0x3FU));
    }
    return n;
}

static uint64_t k32x_WideCharToMultiByte(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t codepage = (uint32_t)args[0];
    const uint16_t *src = (const uint16_t *)(uintptr_t)args[2];
    int32_t src_units = (int32_t)args[3];
    uint8_t *dst = (uint8_t *)(uintptr_t)args[4];
    const int32_t dst_bytes = (int32_t)args[5];
    const char *default_char = (const char *)(uintptr_t)args[6];
    uint32_t *used_default = (uint32_t *)(uintptr_t)args[7];
    size_t used = 0U, pos = 0U;

    if (src == NULL || src_units == 0 || dst_bytes < 0 || (dst_bytes > 0 && dst == NULL)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (used_default != NULL) {
        *used_default = 0U;
    }
    if (src_units < 0) {
        src_units = 0;
        while (src[src_units] != 0U) {
            ++src_units;
        }
        ++src_units;
    }
    while (pos < (size_t)src_units) {
        uint8_t bytes[4];
        size_t n;
        const uint32_t cp = k32x_next_code_point(src, (size_t)src_units, &pos);
        if (k32x_is_utf8(codepage)) {
            n = k32x_utf8(cp, bytes);
        } else if (cp < 0x100U) {
            bytes[0] = (uint8_t)cp;
            n = 1U;
        } else {
            bytes[0] = default_char != NULL ? (uint8_t)default_char[0] : (uint8_t)'?';
            n = 1U;
            if (used_default != NULL) {
                *used_default = 1U;
            }
        }
        if (dst_bytes > 0) {
            if (used + n > (size_t)dst_bytes) {
                win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
                return 0ULL;
            }
            memcpy(dst + used, bytes, n);
        }
        used += n;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)used;
}

static uint64_t k32x_GetSystemTimeAsFileTime(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    WIN32_FILETIME *ft = (WIN32_FILETIME *)(uintptr_t)args[0];
    if (ft == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    /* 100 ns intervals from 1601-01-01. Wall clock when the platform has
     * one; otherwise the Unix epoch plus monotonic time, which is wrong as
     * a date but still moves forward at the right rate. */
    uint64_t unix_ms = 0ULL;
    if (rt != NULL && rt->hooks != NULL && rt->hooks->unix_ms != NULL)
        unix_ms = rt->hooks->unix_ms(rt->hooks->ctx);
    if (unix_ms == 0ULL) unix_ms = k32x_now_ms();
    const uint64_t value = 116444736000000000ULL + (unix_ms * 10000ULL);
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
    /* Same monotonic clock as GetTickCount, scaled to the 10 MHz frequency
     * QueryPerformanceFrequency reports. Resolution is the platform tick. */
    *out_value = k32x_now_ms() * 10000ULL;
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
    return K32X_CP_UTF8;
}

static uint64_t k32x_GetOEMCP(const uint64_t *args)
{
    (void)args;
    return K32X_CP_UTF8;
}

static uint64_t k32x_GetConsoleCP(const uint64_t *args)
{
    (void)args;
    return K32X_CP_UTF8;
}

static uint64_t k32x_GetConsoleOutputCP(const uint64_t *args)
{
    (void)args;
    return K32X_CP_UTF8;
}

static uint64_t k32x_IsDebuggerPresent(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static k32x_global_entry_t *k32x_global_lookup(uint64_t value)
{
    if (value > K32X_GLOBAL_HANDLE_BASE &&
        value <= K32X_GLOBAL_HANDLE_BASE + K32X_MAX_GLOBAL_BLOCKS) {
        k32x_global_entry_t *entry =
            &g_global_blocks[value - K32X_GLOBAL_HANDLE_BASE - 1ULL];
        return (entry->active != 0U && entry->moveable != 0U) ? entry : NULL;
    }
    for (size_t i = 0U; i < K32X_MAX_GLOBAL_BLOCKS; ++i) {
        if (g_global_blocks[i].active != 0U &&
            g_global_blocks[i].moveable == 0U &&
            g_global_blocks[i].ptr == value) {
            return &g_global_blocks[i];
        }
    }
    return NULL;
}

static uint64_t k32x_global_alloc_impl(const uint64_t *args,
                                       uint32_t known_flags)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t flags = (uint32_t)args[0];
    const uint64_t bytes = args[1];

    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if ((flags & ~known_flags) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    size_t slot = K32X_MAX_GLOBAL_BLOCKS;
    for (size_t i = 0U; i < K32X_MAX_GLOBAL_BLOCKS; ++i) {
        if (g_global_blocks[i].active == 0U) {
            slot = i;
            break;
        }
    }
    if (slot == K32X_MAX_GLOBAL_BLOCKS) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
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
    const uint64_t ptr = g_heap_alloc_fn(heap_args);
    if (ptr == 0ULL) {
        return 0ULL; /* HeapAlloc set the error */
    }
    g_global_blocks[slot].ptr = ptr;
    g_global_blocks[slot].size = bytes;
    g_global_blocks[slot].lock_count = 0U;
    g_global_blocks[slot].active = 1U;
    g_global_blocks[slot].moveable =
        (flags & WIN32_GMEM_MOVEABLE) != 0U ? 1U : 0U;
    return g_global_blocks[slot].moveable != 0U
        ? K32X_GLOBAL_HANDLE_BASE + (uint64_t)slot + 1ULL
        : ptr;
}

static uint64_t k32x_GlobalAlloc(const uint64_t *args)
{
    return k32x_global_alloc_impl(args,
        WIN32_GMEM_MOVEABLE | WIN32_GMEM_NOCOMPACT | WIN32_GMEM_NODISCARD |
        WIN32_GMEM_ZEROINIT | WIN32_GMEM_DISCARDABLE |
        WIN32_GMEM_NOT_BANKED | WIN32_GMEM_DDESHARE);
}

static uint64_t k32x_LocalAlloc(const uint64_t *args)
{
    return k32x_global_alloc_impl(args,
        WIN32_LMEM_MOVEABLE | WIN32_LMEM_NOCOMPACT | WIN32_LMEM_NODISCARD |
        WIN32_LMEM_ZEROINIT | WIN32_LMEM_DISCARDABLE | WIN32_LMEM_DDESHARE);
}

static uint64_t k32x_global_realloc_impl(const uint64_t *args,
                                         uint32_t known_flags)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t value = args[0];
    const uint64_t bytes = args[1];
    const uint32_t flags = (uint32_t)args[2];

    if (rt == NULL || rt->peb == NULL || value == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    /* GMEM_MODIFY attribute conversion is not modeled; reject it instead
     * of silently keeping the old attributes. */
    if ((flags & ~known_flags) != 0U ||
        (flags & WIN32_GMEM_MODIFY) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    k32x_global_entry_t *entry = k32x_global_lookup(value);
    if (entry == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if (entry->moveable != 0U && entry->lock_count > 0U) {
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
        entry->ptr,
        bytes
    };
    const uint64_t new_ptr = g_heap_realloc_fn(heap_args);
    if (new_ptr == 0ULL) {
        return 0ULL; /* HeapReAlloc set the error, block unchanged */
    }
    entry->ptr = new_ptr;
    entry->size = bytes;
    return entry->moveable != 0U ? value : new_ptr;
}

static uint64_t k32x_GlobalReAlloc(const uint64_t *args)
{
    return k32x_global_realloc_impl(args,
        WIN32_GMEM_MOVEABLE | WIN32_GMEM_ZEROINIT | WIN32_GMEM_MODIFY |
        WIN32_GMEM_DISCARDABLE);
}

static uint64_t k32x_LocalReAlloc(const uint64_t *args)
{
    return k32x_global_realloc_impl(args,
        WIN32_LMEM_MOVEABLE | WIN32_LMEM_ZEROINIT | WIN32_LMEM_MODIFY |
        WIN32_LMEM_DISCARDABLE);
}

static uint64_t k32x_global_free_impl(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t value = args[0];

    if (value == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return 0ULL;
    }
    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return value;
    }
    k32x_global_entry_t *entry = k32x_global_lookup(value);
    if (entry == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return value;
    }
    k32x_resolve_heap_exports();
    if (g_heap_free_fn == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        return value;
    }
    const uint64_t heap_args[3] = { rt->peb->ProcessHeap, 0ULL, entry->ptr };
    if (g_heap_free_fn(heap_args) != WIN32_TRUE) {
        return value; /* HeapFree set the error */
    }
    entry->ptr = 0ULL;
    entry->size = 0ULL;
    entry->lock_count = 0U;
    entry->active = 0U;
    entry->moveable = 0U;
    return 0ULL;
}

static uint64_t k32x_GlobalFree(const uint64_t *args)
{
    return k32x_global_free_impl(args);
}

static uint64_t k32x_LocalFree(const uint64_t *args)
{
    return k32x_global_free_impl(args);
}

static uint64_t k32x_global_lock_impl(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    k32x_global_entry_t *entry = k32x_global_lookup(args[0]);

    if (entry == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if (entry->moveable != 0U) {
        ++entry->lock_count;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return entry->ptr;
}

static uint64_t k32x_GlobalLock(const uint64_t *args)
{
    return k32x_global_lock_impl(args);
}

static uint64_t k32x_LocalLock(const uint64_t *args)
{
    return k32x_global_lock_impl(args);
}

static uint64_t k32x_global_unlock_impl(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    k32x_global_entry_t *entry = k32x_global_lookup(args[0]);

    if (entry == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (entry->moveable == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    if (entry->lock_count == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_LOCKED);
        return WIN32_FALSE;
    }
    --entry->lock_count;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    /* FALSE with NO_ERROR means the count reached zero. */
    return entry->lock_count > 0U ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_GlobalUnlock(const uint64_t *args)
{
    return k32x_global_unlock_impl(args);
}

static uint64_t k32x_LocalUnlock(const uint64_t *args)
{
    return k32x_global_unlock_impl(args);
}

/* RTL_CRITICAL_SECTION layout (x64, 40 bytes). State lives in the guest
 * struct, as on Windows, so recursion/ownership are real and observable.
 * LockCount -2 is our deleted sentinel: entering a deleted section fails
 * instead of silently succeeding. */
#define K32X_CS_SIZE            40U
#define K32X_CS_LOCK_COUNT      8U
#define K32X_CS_RECURSION_COUNT 12U
#define K32X_CS_OWNING_THREAD   16U
#define K32X_CS_SPIN_COUNT      32U
#define K32X_CS_DELETED         (-2)
#define K32X_CRITICAL_SECTION_NO_DEBUG_INFO 0x01000000U

static int32_t k32x_cs_read32(const uint8_t *cs, size_t off)
{
    int32_t v;
    memcpy(&v, cs + off, sizeof(v));
    return v;
}

static void k32x_cs_write32(uint8_t *cs, size_t off, int32_t v)
{
    memcpy(cs + off, &v, sizeof(v));
}

static uint64_t k32x_cs_read64(const uint8_t *cs, size_t off)
{
    uint64_t v;
    memcpy(&v, cs + off, sizeof(v));
    return v;
}

static void k32x_cs_write64(uint8_t *cs, size_t off, uint64_t v)
{
    memcpy(cs + off, &v, sizeof(v));
}

static int k32x_cs_init(uint8_t *cs, uint64_t spin_count)
{
    win32_runtime_t *rt = win32_runtime_active();

    if (cs == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0;
    }
    memset(cs, 0, K32X_CS_SIZE);
    k32x_cs_write32(cs, K32X_CS_LOCK_COUNT, -1);
    k32x_cs_write64(cs, K32X_CS_SPIN_COUNT, spin_count);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return 1;
}

static uint64_t k32x_InitializeCriticalSection(const uint64_t *args)
{
    (void)k32x_cs_init((uint8_t *)(uintptr_t)args[0], 0ULL);
    return 0ULL;
}

static uint64_t k32x_InitializeCriticalSectionAndSpinCount(const uint64_t *args)
{
    return k32x_cs_init((uint8_t *)(uintptr_t)args[0], args[1])
        ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_InitializeCriticalSectionEx(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();

    if ((args[2] & ~K32X_CRITICAL_SECTION_NO_DEBUG_INFO) != 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    return k32x_cs_init((uint8_t *)(uintptr_t)args[0], args[1])
        ? WIN32_TRUE : WIN32_FALSE;
}

/* Single-threaded runtime: the only possible owner is this thread. A
 * section owned by another id is forged/corrupt state; fail honestly
 * instead of pretending to wait. */
static int k32x_cs_enter(uint8_t *cs)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t owner = k32x_cs_read64(cs, K32X_CS_OWNING_THREAD);
    int32_t recursion;

    if (k32x_cs_read32(cs, K32X_CS_LOCK_COUNT) == K32X_CS_DELETED ||
        (owner != 0ULL && owner != (uint64_t)K32X_THREAD_ID)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0;
    }
    recursion = k32x_cs_read32(cs, K32X_CS_RECURSION_COUNT) + 1;
    k32x_cs_write64(cs, K32X_CS_OWNING_THREAD, (uint64_t)K32X_THREAD_ID);
    k32x_cs_write32(cs, K32X_CS_RECURSION_COUNT, recursion);
    k32x_cs_write32(cs, K32X_CS_LOCK_COUNT, recursion - 1);
    return 1;
}

static uint64_t k32x_EnterCriticalSection(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint8_t *cs = (uint8_t *)(uintptr_t)args[0];

    if (cs == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    (void)k32x_cs_enter(cs);
    return 0ULL;
}

static uint64_t k32x_TryEnterCriticalSection(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint8_t *cs = (uint8_t *)(uintptr_t)args[0];

    if (cs == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    return k32x_cs_enter(cs) ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_LeaveCriticalSection(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint8_t *cs = (uint8_t *)(uintptr_t)args[0];
    int32_t recursion;

    if (cs == NULL ||
        k32x_cs_read32(cs, K32X_CS_LOCK_COUNT) == K32X_CS_DELETED ||
        k32x_cs_read64(cs, K32X_CS_OWNING_THREAD) != (uint64_t)K32X_THREAD_ID ||
        k32x_cs_read32(cs, K32X_CS_RECURSION_COUNT) <= 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    recursion = k32x_cs_read32(cs, K32X_CS_RECURSION_COUNT) - 1;
    k32x_cs_write32(cs, K32X_CS_RECURSION_COUNT, recursion);
    k32x_cs_write32(cs, K32X_CS_LOCK_COUNT, recursion - 1);
    if (recursion == 0) {
        k32x_cs_write64(cs, K32X_CS_OWNING_THREAD, 0ULL);
    }
    return 0ULL;
}

static uint64_t k32x_DeleteCriticalSection(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint8_t *cs = (uint8_t *)(uintptr_t)args[0];

    if (cs == NULL ||
        k32x_cs_read64(cs, K32X_CS_OWNING_THREAD) != 0ULL ||
        k32x_cs_read32(cs, K32X_CS_RECURSION_COUNT) != 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    memset(cs, 0, K32X_CS_SIZE);
    k32x_cs_write32(cs, K32X_CS_LOCK_COUNT, K32X_CS_DELETED);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return 0ULL;
}

static uint64_t k32x_SetCriticalSectionSpinCount(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    uint8_t *cs = (uint8_t *)(uintptr_t)args[0];
    uint64_t previous;

    if (cs == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    previous = k32x_cs_read64(cs, K32X_CS_SPIN_COUNT);
    k32x_cs_write64(cs, K32X_CS_SPIN_COUNT, args[1]);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return previous & 0xFFFFFFFFULL;
}

static uint64_t k32x_pointer_cookie(void)
{
    if (g_pointer_cookie == 0ULL) {
        win32_runtime_t *rt = win32_runtime_active();
        uint64_t seed = (rt != NULL && rt->peb != NULL)
            ? (uint64_t)(uintptr_t)rt->peb
            : 0x4B3332454E430000ULL;
        seed ^= k32x_now_ms() + 0x9E3779B97F4A7C15ULL;
        seed *= 0xBF58476D1CE4E5B9ULL;
        seed ^= seed >> 27U;
        g_pointer_cookie = seed != 0ULL ? seed : 1ULL;
    }
    return g_pointer_cookie;
}

static uint64_t k32x_EncodePointer(const uint64_t *args)
{
    const uint64_t cookie = k32x_pointer_cookie();
    const unsigned rot = (unsigned)(cookie & 63ULL);
    uint64_t v = args[0] ^ cookie;

    if (rot != 0U) {
        v = (v << rot) | (v >> (64U - rot));
    }
    return v;
}

static uint64_t k32x_DecodePointer(const uint64_t *args)
{
    const uint64_t cookie = k32x_pointer_cookie();
    const unsigned rot = (unsigned)(cookie & 63ULL);
    uint64_t v = args[0];

    if (rot != 0U) {
        v = (v >> rot) | (v << (64U - rot));
    }
    return v ^ cookie;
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


/* ---- Atom tables -------------------------------------------------------
 * Local and global tables are separate. String atoms live in
 * 0xC000..0xFFFF, names are at most 255 bytes, lookup is case-insensitive
 * and the first-added case is preserved. Integer atoms (1..0xBFFF, via
 * MAKEINTATOM or "#1234") are never stored and have no reference count.
 * Fixed capacity: a full table fails with NOT_ENOUGH_MEMORY instead of
 * inventing an atom. Wide names go through the same ASCII/'?' narrowing
 * as the rest of this file. */
#define K32X_ATOM_NAME_MAX    255U
#define K32X_ATOM_TABLE_CAP   128U
#define K32X_ATOM_STRING_BASE 0xC000U
#define K32X_ATOM_INT_MAX     0xBFFFU

typedef struct {
    char     name[K32X_ATOM_NAME_MAX + 1U];
    uint32_t ref_count;
    uint8_t  active;
} k32x_atom_entry_t;

static k32x_atom_entry_t g_local_atoms[K32X_ATOM_TABLE_CAP];
static k32x_atom_entry_t g_global_atoms[K32X_ATOM_TABLE_CAP];

static char k32x_atom_fold(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int k32x_atom_name_eq(const char *a, const char *b)
{
    size_t i = 0U;
    for (;;) {
        if (k32x_atom_fold(a[i]) != k32x_atom_fold(b[i])) {
            return 0;
        }
        if (a[i] == '\0') {
            return 1;
        }
        ++i;
    }
}

static int k32x_atom_find_slot(const k32x_atom_entry_t *table, const char *name)
{
    for (uint32_t i = 0U; i < K32X_ATOM_TABLE_CAP; ++i) {
        if (table[i].active != 0U && k32x_atom_name_eq(table[i].name, name)) {
            return (int)i;
        }
    }
    return -1;
}

/* "#1234" form: 1 = integer atom, -1 = integer form out of range,
 * 0 = ordinary string. */
static int k32x_atom_int_form(const char *name, uint32_t *out_atom)
{
    uint32_t value = 0U;

    if (name[0] != '#' || name[1] == '\0') {
        return 0;
    }
    for (size_t i = 1U; name[i] != '\0'; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return 0;
        }
        if (value <= 100000U) {
            value = value * 10U + (uint32_t)(name[i] - '0');
        }
    }
    if (value == 0U || value > K32X_ATOM_INT_MAX) {
        return -1;
    }
    *out_atom = value;
    return 1;
}

/* Normalize an Add/Find argument. Returns 1 with a string in name,
 * 2 with an integer atom, 0 when invalid. Scans are bounded at the
 * 255-byte limit so an unterminated guest string cannot run away. */
static int k32x_atom_normalize(uint64_t arg, int wide, char *name,
                               uint32_t *out_atom)
{
    size_t len = 0U;

    if (arg == 0ULL) {
        return 0;
    }
    if (arg <= (uint64_t)K32X_ATOM_INT_MAX) {
        *out_atom = (uint32_t)arg;   /* MAKEINTATOM */
        return 2;
    }
    if (arg <= 0xFFFFULL) {
        return 0;                    /* MAKEINTATOM out of range */
    }
    if (wide) {
        const uint16_t *src = (const uint16_t *)(uintptr_t)arg;
        while (len <= K32X_ATOM_NAME_MAX && src[len] != 0U) {
            ++len;
        }
        if (len == 0U || len > K32X_ATOM_NAME_MAX) {
            return 0;
        }
        for (size_t i = 0U; i < len; ++i) {
            name[i] = (src[i] <= 0x7FU) ? (char)src[i] : '?';
        }
    } else {
        const char *src = (const char *)(uintptr_t)arg;
        while (len <= K32X_ATOM_NAME_MAX && src[len] != '\0') {
            ++len;
        }
        if (len == 0U || len > K32X_ATOM_NAME_MAX) {
            return 0;
        }
        memcpy(name, src, len);
    }
    name[len] = '\0';
    const int form = k32x_atom_int_form(name, out_atom);
    if (form < 0) {
        return 0;
    }
    return (form == 1) ? 2 : 1;
}

static uint64_t k32x_atom_add(k32x_atom_entry_t *table, const uint64_t *args,
                              int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    char name[K32X_ATOM_NAME_MAX + 1U];
    uint32_t int_atom = 0U;
    const int kind = k32x_atom_normalize(args[0], wide, name, &int_atom);

    if (kind == 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (kind == 2) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)int_atom;
    }
    int idx = k32x_atom_find_slot(table, name);
    if (idx >= 0) {
        if (table[idx].ref_count == 0xFFFFFFFFU) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
            return 0ULL;
        }
        table[idx].ref_count += 1U;
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)(K32X_ATOM_STRING_BASE + (uint32_t)idx);
    }
    for (uint32_t i = 0U; i < K32X_ATOM_TABLE_CAP; ++i) {
        if (table[i].active == 0U) {
            memcpy(table[i].name, name, w32_strlen(name) + 1U);
            table[i].ref_count = 1U;
            table[i].active = 1U;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return (uint64_t)(K32X_ATOM_STRING_BASE + i);
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
    return 0ULL;
}

static uint64_t k32x_atom_find(const k32x_atom_entry_t *table,
                               const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    char name[K32X_ATOM_NAME_MAX + 1U];
    uint32_t int_atom = 0U;
    const int kind = k32x_atom_normalize(args[0], wide, name, &int_atom);

    if (kind == 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (kind == 2) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)int_atom;
    }
    const int idx = k32x_atom_find_slot(table, name);
    if (idx < 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_NAME);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(K32X_ATOM_STRING_BASE + (uint32_t)idx);
}

static uint64_t k32x_atom_delete(k32x_atom_entry_t *table,
                                 const uint64_t *args, int is_global)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t atom = (uint32_t)args[0] & 0xFFFFU;

    if (atom >= 1U && atom <= K32X_ATOM_INT_MAX) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return 0ULL;   /* integer atom: no effect */
    }
    if (atom >= K32X_ATOM_STRING_BASE) {
        const uint32_t idx = atom - K32X_ATOM_STRING_BASE;
        if (idx < K32X_ATOM_TABLE_CAP && table[idx].active != 0U) {
            if (table[idx].ref_count > 0U) {
                table[idx].ref_count -= 1U;
            }
            if (table[idx].ref_count == 0U) {
                table[idx].active = 0U;
                table[idx].name[0] = '\0';
            }
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return 0ULL;
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
    /* DeleteAtom returns the atom on failure; GlobalDeleteAtom always 0. */
    return is_global ? 0ULL : (uint64_t)atom;
}

static uint64_t k32x_atom_get_name(const k32x_atom_entry_t *table,
                                   const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t atom = (uint32_t)args[0] & 0xFFFFU;
    const int32_t size = (int32_t)args[2];
    char int_name[8];
    const char *src = NULL;

    if (args[1] == 0ULL || size <= 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (atom >= 1U && atom <= K32X_ATOM_INT_MAX) {
        char digits[6];
        size_t n = 0U;
        uint32_t v = atom;
        while (v != 0U) {
            digits[n++] = (char)('0' + (v % 10U));
            v /= 10U;
        }
        int_name[0] = '#';
        for (size_t i = 0U; i < n; ++i) {
            int_name[1U + i] = digits[n - 1U - i];
        }
        int_name[1U + n] = '\0';
        src = int_name;
    } else if (atom >= K32X_ATOM_STRING_BASE) {
        const uint32_t idx = atom - K32X_ATOM_STRING_BASE;
        if (idx < K32X_ATOM_TABLE_CAP && table[idx].active != 0U) {
            src = table[idx].name;
        }
    }
    if (src == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_NAME);
        return 0ULL;
    }
    const size_t len = w32_strlen(src);
    const size_t cap = (size_t)size;
    const size_t copy_len = (len >= cap) ? (cap - 1U) : len;
    if (wide) {
        uint16_t *dst = (uint16_t *)(uintptr_t)args[1];
        for (size_t i = 0U; i < copy_len; ++i) {
            dst[i] = (uint16_t)(uint8_t)src[i];
        }
        dst[copy_len] = 0U;
    } else {
        char *dst = (char *)(uintptr_t)args[1];
        memcpy(dst, src, copy_len);
        dst[copy_len] = '\0';
    }
    win32_set_last_error(rt, (len >= cap) ? WIN32_ERROR_INSUFFICIENT_BUFFER
                                          : WIN32_ERROR_SUCCESS);
    return (uint64_t)copy_len;
}

static uint64_t k32x_AddAtomA(const uint64_t *args) { return k32x_atom_add(g_local_atoms, args, 0); }
static uint64_t k32x_AddAtomW(const uint64_t *args) { return k32x_atom_add(g_local_atoms, args, 1); }
static uint64_t k32x_DeleteAtom(const uint64_t *args) { return k32x_atom_delete(g_local_atoms, args, 0); }
static uint64_t k32x_FindAtomA(const uint64_t *args) { return k32x_atom_find(g_local_atoms, args, 0); }
static uint64_t k32x_FindAtomW(const uint64_t *args) { return k32x_atom_find(g_local_atoms, args, 1); }
static uint64_t k32x_GetAtomNameA(const uint64_t *args) { return k32x_atom_get_name(g_local_atoms, args, 0); }
static uint64_t k32x_GetAtomNameW(const uint64_t *args) { return k32x_atom_get_name(g_local_atoms, args, 1); }
static uint64_t k32x_GlobalAddAtomA(const uint64_t *args) { return k32x_atom_add(g_global_atoms, args, 0); }
static uint64_t k32x_GlobalAddAtomW(const uint64_t *args) { return k32x_atom_add(g_global_atoms, args, 1); }
static uint64_t k32x_GlobalDeleteAtom(const uint64_t *args) { return k32x_atom_delete(g_global_atoms, args, 1); }
static uint64_t k32x_GlobalFindAtomA(const uint64_t *args) { return k32x_atom_find(g_global_atoms, args, 0); }
static uint64_t k32x_GlobalFindAtomW(const uint64_t *args) { return k32x_atom_find(g_global_atoms, args, 1); }
static uint64_t k32x_GlobalGetAtomNameA(const uint64_t *args) { return k32x_atom_get_name(g_global_atoms, args, 0); }
static uint64_t k32x_GlobalGetAtomNameW(const uint64_t *args) { return k32x_atom_get_name(g_global_atoms, args, 1); }

/* ---- lstr string functions ---------------------------------------------
 * NULL source is treated as empty, NULL destination fails with
 * INVALID_PARAMETER and returns NULL. lstrlen(NULL) is 0. lstrcmp with a
 * NULL side sorts NULL before any string. lstrcpyn count includes the
 * terminating null, so it copies at most count-1 characters.
 * Case-insensitive compare folds ASCII A-Z only; full locale ordering
 * (CompareString) is not claimed. */
static uint32_t k32x_lstr_unit(const void *s, size_t i, int wide)
{
    return wide ? (uint32_t)((const uint16_t *)s)[i]
                : (uint32_t)((const uint8_t *)s)[i];
}

static void k32x_lstr_put(void *d, size_t i, int wide, uint32_t v)
{
    if (wide) {
        ((uint16_t *)d)[i] = (uint16_t)v;
    } else {
        ((uint8_t *)d)[i] = (uint8_t)v;
    }
}

static size_t k32x_lstr_len(const void *s, int wide)
{
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (k32x_lstr_unit(s, n, wide) != 0U) {
        ++n;
    }
    return n;
}

static uint64_t k32x_lstrlen_impl(const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)k32x_lstr_len((const void *)(uintptr_t)args[0], wide);
}

static uint64_t k32x_lstrcpy_impl(const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *dst = (void *)(uintptr_t)args[0];
    const void *src = (const void *)(uintptr_t)args[1];

    if (dst == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t len = k32x_lstr_len(src, wide);
    for (size_t i = 0U; i < len; ++i) {
        k32x_lstr_put(dst, i, wide, k32x_lstr_unit(src, i, wide));
    }
    k32x_lstr_put(dst, len, wide, 0U);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return args[0];
}

static uint64_t k32x_lstrcpyn_impl(const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *dst = (void *)(uintptr_t)args[0];
    const void *src = (const void *)(uintptr_t)args[1];
    const int32_t count = (int32_t)args[2];

    if (dst == NULL || count <= 0) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t len = k32x_lstr_len(src, wide);
    const size_t cap = (size_t)count - 1U;   /* count includes the null */
    const size_t copy_len = (len < cap) ? len : cap;
    for (size_t i = 0U; i < copy_len; ++i) {
        k32x_lstr_put(dst, i, wide, k32x_lstr_unit(src, i, wide));
    }
    k32x_lstr_put(dst, copy_len, wide, 0U);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return args[0];
}

static uint64_t k32x_lstrcat_impl(const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *dst = (void *)(uintptr_t)args[0];
    const void *src = (const void *)(uintptr_t)args[1];

    if (dst == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t dst_len = k32x_lstr_len(dst, wide);
    const size_t src_len = k32x_lstr_len(src, wide);
    for (size_t i = 0U; i < src_len; ++i) {
        k32x_lstr_put(dst, dst_len + i, wide, k32x_lstr_unit(src, i, wide));
    }
    k32x_lstr_put(dst, dst_len + src_len, wide, 0U);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return args[0];
}

static uint64_t k32x_lstrcmp_impl(const uint64_t *args, int wide, int fold)
{
    win32_runtime_t *rt = win32_runtime_active();
    const void *a = (const void *)(uintptr_t)args[0];
    const void *b = (const void *)(uintptr_t)args[1];

    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    if (a == NULL || b == NULL) {
        if (a == b) {
            return 0ULL;
        }
        return (uint64_t)(int64_t)((a == NULL) ? -1 : 1);
    }
    for (size_t i = 0U;; ++i) {
        uint32_t ca = k32x_lstr_unit(a, i, wide);
        uint32_t cb = k32x_lstr_unit(b, i, wide);
        if (fold) {
            if (ca >= (uint32_t)'A' && ca <= (uint32_t)'Z') {
                ca = ca - (uint32_t)'A' + (uint32_t)'a';
            }
            if (cb >= (uint32_t)'A' && cb <= (uint32_t)'Z') {
                cb = cb - (uint32_t)'A' + (uint32_t)'a';
            }
        }
        if (ca != cb) {
            return (uint64_t)((int64_t)ca - (int64_t)cb);
        }
        if (ca == 0U) {
            return 0ULL;
        }
    }
}

static uint64_t k32x_lstrlenA(const uint64_t *args) { return k32x_lstrlen_impl(args, 0); }
static uint64_t k32x_lstrlenW(const uint64_t *args) { return k32x_lstrlen_impl(args, 1); }
static uint64_t k32x_lstrcpyA(const uint64_t *args) { return k32x_lstrcpy_impl(args, 0); }
static uint64_t k32x_lstrcpyW(const uint64_t *args) { return k32x_lstrcpy_impl(args, 1); }
static uint64_t k32x_lstrcpynA(const uint64_t *args) { return k32x_lstrcpyn_impl(args, 0); }
static uint64_t k32x_lstrcpynW(const uint64_t *args) { return k32x_lstrcpyn_impl(args, 1); }
static uint64_t k32x_lstrcatA(const uint64_t *args) { return k32x_lstrcat_impl(args, 0); }
static uint64_t k32x_lstrcatW(const uint64_t *args) { return k32x_lstrcat_impl(args, 1); }
static uint64_t k32x_lstrcmpA(const uint64_t *args) { return k32x_lstrcmp_impl(args, 0, 0); }
static uint64_t k32x_lstrcmpW(const uint64_t *args) { return k32x_lstrcmp_impl(args, 1, 0); }
static uint64_t k32x_lstrcmpiA(const uint64_t *args) { return k32x_lstrcmp_impl(args, 0, 1); }
static uint64_t k32x_lstrcmpiW(const uint64_t *args) { return k32x_lstrcmp_impl(args, 1, 1); }


/* ---- Batch #1: dynamic loading, environment, console and handle type ---- */

static uint64_t k32x_LoadLibraryA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const char *name = (const char *)(uintptr_t)args[0];
    int idx;

    if (name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    idx = k32x_module_index_by_name(name);
    if (idx < 0) {
        const uint64_t disk_h = win32_load_disk_dll(rt, name);
        if (disk_h != 0ULL) {
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return disk_h;
        }
        win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
        return 0ULL;
    }
    if (g_modules[idx].load_count < 0xFFFFFFFFU) {
        ++g_modules[idx].load_count;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return g_modules[idx].handle;
}

static uint64_t k32x_LoadLibraryW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint16_t *name = (const uint16_t *)(uintptr_t)args[0];
    char ascii[K32X_WIDE_TMP_CAP];
    uint64_t call_args[1];

    if (name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t name_len = k32x_wide_to_ascii(name, ascii, sizeof(ascii));
    if (name[name_len] != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
        return 0ULL;
    }
    call_args[0] = (uint64_t)(uintptr_t)ascii;
    return k32x_LoadLibraryA(call_args);
}

static uint64_t k32x_FreeLibrary(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t module = args[0];
    int idx;

    if (module == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (rt != NULL && rt->peb != NULL && module == rt->peb->ImageBaseAddress) {
        /* The executable is not a DLL and cannot be freed. */
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (win32_is_disk_dll_handle(module)) {
        (void)win32_free_disk_dll(rt, module);
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    idx = k32x_module_index_by_handle(module);
    if (idx < 0 || !k32x_module_loaded(idx)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (g_modules[idx].load_count > 0U) {
        --g_modules[idx].load_count;
    }
    /* Pinned/import-bound modules stay loaded: static compat code cannot
     * be unmapped, so those references are never dropped. */
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_GetProcAddress(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t module = args[0];
    const uint64_t proc_arg = args[1];
    const char *dll_name = NULL;
    const char *func_name = NULL;
    uint64_t ordinal = 0ULL;
    int resolve_error = 0;
    void *thunk = NULL;

    if (rt == NULL || rt->peb == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (module == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if (proc_arg == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }

    if (module == rt->peb->ImageBaseAddress) {
        /* No export table is modeled for the executable; do not
         * substitute DLL exports for it. */
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        return 0ULL;
    }
    if (win32_is_disk_dll_handle(module)) {
        if (proc_arg <= 0xFFFFULL) {
            ordinal = proc_arg;
        } else {
            func_name = (const char *)(uintptr_t)proc_arg;
        }
        void *proc = win32_disk_dll_proc(rt, module, func_name, (uint32_t)ordinal);
        win32_set_last_error(rt, proc != NULL ? WIN32_ERROR_SUCCESS : WIN32_ERROR_PROC_NOT_FOUND);
        return (uint64_t)(uintptr_t)proc;
    }
    {
        const int idx = k32x_module_index_by_handle(module);
        if (idx < 0 || !k32x_module_loaded(idx)) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
            return 0ULL;
        }
        dll_name = g_modules[idx].dll_name;
    }

    if (proc_arg <= 0xFFFFULL) {
        ordinal = proc_arg;
    } else {
        func_name = (const char *)(uintptr_t)proc_arg;
    }

    thunk = win32_resolve_import(rt, dll_name, func_name, ordinal, &resolve_error);
    if (thunk == NULL || resolve_error != 0) {
        win32_set_last_error(rt, WIN32_ERROR_PROC_NOT_FOUND);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(uintptr_t)thunk;
}

static uint64_t k32x_GetEnvironmentStringsW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    (void)args;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(uintptr_t)g_env_block;
}

static uint64_t k32x_FreeEnvironmentStringsW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint16_t *block = (const uint16_t *)(uintptr_t)args[0];

    if (block == NULL || block != g_env_block) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_GetEnvironmentVariableA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const char *name = (const char *)(uintptr_t)args[0];
    char *buf = (char *)(uintptr_t)args[1];
    const uint32_t size = (uint32_t)args[2];
    const char *value;
    size_t value_len;
    size_t required;

    if (name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (buf == NULL && size != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    value = k32x_lookup_env_value_a(name);
    if (value == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_ENVVAR_NOT_FOUND);
        return 0ULL;
    }

    value_len = w32_strlen(value);
    required = value_len + 1U;
    if (buf == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)required;
    }
    if ((size_t)size < required) {
        win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
        return (uint64_t)required;
    }
    memcpy(buf, value, required);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)value_len;
}

static uint64_t k32x_GetEnvironmentVariableW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint16_t *name = (const uint16_t *)(uintptr_t)args[0];
    uint16_t *buf = (uint16_t *)(uintptr_t)args[1];
    const uint32_t size = (uint32_t)args[2];
    const char *value;
    size_t value_len;
    size_t required;

    if (name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (buf == NULL && size != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    value = k32x_lookup_env_value_w(name);
    if (value == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_ENVVAR_NOT_FOUND);
        return 0ULL;
    }

    value_len = w32_strlen(value);
    required = value_len + 1U;
    if (buf == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)required;
    }
    if ((size_t)size < required) {
        win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
        return (uint64_t)required;
    }
    for (size_t i = 0U; i < required; ++i) {
        buf[i] = (uint16_t)(uint8_t)value[i];
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)value_len;
}


/* ---- environment expansion and system directories ----------------------
 * Unknown or empty %NAME% is left unexpanded. An unmatched % and the
 * rest of the string are copied literally. Expansion is single-pass:
 * percent signs inside a substituted value are not expanded again.
 * Directory paths match the module table and env entries above.
 * GetSystemWindowsDirectory is the same single shared install here;
 * no SysWOW64 directory is claimed. */
static const k32x_env_entry_t *k32x_find_env_span(const void *src,
                                                  size_t start,
                                                  size_t len,
                                                  int wide)
{
    if (len == 0U) {
        return NULL;
    }
    for (size_t e = 0U; e < K32X_ENV_ENTRY_COUNT; ++e) {
        const char *name = g_env_entries[e].name;
        size_t i = 0U;
        if (w32_strlen(name) != len) {
            continue;
        }
        while (i < len) {
            const uint32_t unit = k32x_lstr_unit(src, start + i, wide);
            if (unit > 0x7FU ||
                w32_tolower((char)unit) != w32_tolower(name[i])) {
                break;
            }
            ++i;
        }
        if (i == len) {
            return &g_env_entries[e];
        }
    }
    return NULL;
}

static size_t k32x_expand_pass(const void *src, void *dst, int wide)
{
    size_t i = 0U;
    size_t pos = 0U;

    while (k32x_lstr_unit(src, i, wide) != 0U) {
        if (k32x_lstr_unit(src, i, wide) != (uint32_t)'%') {
            if (dst != NULL) {
                k32x_lstr_put(dst, pos, wide, k32x_lstr_unit(src, i, wide));
            }
            ++pos;
            ++i;
            continue;
        }
        size_t close = i + 1U;
        while (k32x_lstr_unit(src, close, wide) != 0U &&
               k32x_lstr_unit(src, close, wide) != (uint32_t)'%') {
            ++close;
        }
        if (k32x_lstr_unit(src, close, wide) == 0U) {
            while (k32x_lstr_unit(src, i, wide) != 0U) {
                if (dst != NULL) {
                    k32x_lstr_put(dst, pos, wide,
                                  k32x_lstr_unit(src, i, wide));
                }
                ++pos;
                ++i;
            }
            break;
        }
        const k32x_env_entry_t *entry =
            k32x_find_env_span(src, i + 1U, close - i - 1U, wide);
        if (entry != NULL) {
            for (size_t k = 0U; entry->value[k] != '\0'; ++k) {
                if (dst != NULL) {
                    k32x_lstr_put(dst, pos, wide,
                                  (uint32_t)(uint8_t)entry->value[k]);
                }
                ++pos;
            }
        } else {
            for (size_t k = i; k <= close; ++k) {
                if (dst != NULL) {
                    k32x_lstr_put(dst, pos, wide,
                                  k32x_lstr_unit(src, k, wide));
                }
                ++pos;
            }
        }
        i = close + 1U;
    }
    if (dst != NULL) {
        k32x_lstr_put(dst, pos, wide, 0U);
    }
    return pos;
}

static uint64_t k32x_expand_env_impl(const uint64_t *args, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    const void *src = (const void *)(uintptr_t)args[0];
    void *dst = (void *)(uintptr_t)args[1];
    const uint32_t size = (uint32_t)args[2];

    if (src == NULL || (dst == NULL && size != 0U)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t required = k32x_expand_pass(src, NULL, wide) + 1U;
    if (dst == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)required;
    }
    if ((size_t)size < required) {
        win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
        return (uint64_t)required;
    }
    (void)k32x_expand_pass(src, dst, wide);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)required;
}

static uint64_t k32x_directory_impl(const uint64_t *args, int wide,
                                    const char *path)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *buf = (void *)(uintptr_t)args[0];
    const uint32_t size = (uint32_t)args[1];
    const size_t len = w32_strlen(path);
    const size_t required = len + 1U;

    if (buf == NULL && size != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if (buf == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)required;
    }
    if ((size_t)size < required) {
        win32_set_last_error(rt, WIN32_ERROR_INSUFFICIENT_BUFFER);
        return (uint64_t)required;
    }
    for (size_t i = 0U; i < required; ++i) {
        k32x_lstr_put(buf, i, wide, (uint32_t)(uint8_t)path[i]);
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)len;
}

static uint64_t k32x_ExpandEnvironmentStringsA(const uint64_t *args) { return k32x_expand_env_impl(args, 0); }
static uint64_t k32x_ExpandEnvironmentStringsW(const uint64_t *args) { return k32x_expand_env_impl(args, 1); }
static uint64_t k32x_GetSystemDirectoryA(const uint64_t *args) { return k32x_directory_impl(args, 0, "C:\\Windows\\System32"); }
static uint64_t k32x_GetSystemDirectoryW(const uint64_t *args) { return k32x_directory_impl(args, 1, "C:\\Windows\\System32"); }
static uint64_t k32x_GetWindowsDirectoryA(const uint64_t *args) { return k32x_directory_impl(args, 0, "C:\\Windows"); }
static uint64_t k32x_GetWindowsDirectoryW(const uint64_t *args) { return k32x_directory_impl(args, 1, "C:\\Windows"); }
static uint64_t k32x_GetSystemWindowsDirectoryA(const uint64_t *args) { return k32x_directory_impl(args, 0, "C:\\Windows"); }
static uint64_t k32x_GetSystemWindowsDirectoryW(const uint64_t *args) { return k32x_directory_impl(args, 1, "C:\\Windows"); }
static int k32x_path_char_invalid(unsigned char ch)
{
    return ch < 0x20U || ch == '<' || ch == '>' || ch == '"' ||
           ch == '|' || ch == '?' || ch == '*' || ch == ':';
}

static int k32x_append_path_segments(const char *src, char *out, size_t cap,
                                     size_t *out_len, uint32_t *out_err)
{
    const char *p = src;
    while (*p != '\0') {
        while (*p == '\\' || *p == '/') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *seg = p;
        size_t seg_len = 0U;
        while (*p != '\0' && *p != '\\' && *p != '/') {
            if (k32x_path_char_invalid((unsigned char)*p)) {
                *out_err = WIN32_ERROR_INVALID_NAME;
                return 0;
            }
            ++p;
            ++seg_len;
        }
        if (seg_len == 1U && seg[0] == '.') {
            continue;
        }
        if (seg_len == 2U && seg[0] == '.' && seg[1] == '.') {
            /* Never pop past "<DRIVE>:\" (length 3). */
            if (*out_len > 3U) {
                size_t n = *out_len;
                while (n > 3U && out[n - 1U] != '\\') {
                    --n;
                }
                *out_len = (n > 3U) ? (n - 1U) : 3U;
                out[*out_len] = '\0';
            }
            continue;
        }
        const size_t need_sep = (*out_len > 3U) ? 1U : 0U;
        if (*out_len + need_sep + seg_len >= cap) {
            *out_err = WIN32_ERROR_FILENAME_EXCED_RANGE;
            return 0;
        }
        if (need_sep != 0U) {
            out[*out_len] = '\\';
            *out_len += 1U;
        }
        memcpy(out + *out_len, seg, seg_len);
        *out_len += seg_len;
        out[*out_len] = '\0';
    }
    return 1;
}

static int k32x_resolve_dir_path(const char *input, char *out, size_t cap,
                                 uint32_t *out_err)
{
    char drive;
    const char *base = "";
    const char *rest = input;

    if (input == NULL || input[0] == '\0' || cap < 4U) {
        *out_err = WIN32_ERROR_INVALID_NAME;
        return 0;
    }
    k32x_cwd_ensure_init();

    const char c0 = w32_tolower(input[0]);
    if (c0 >= 'a' && c0 <= 'z' && input[1] == ':') {
        drive = (char)('A' + (c0 - 'a'));
        rest = input + 2;
        if (rest[0] == '\\' || rest[0] == '/') {
            base = "";
            ++rest;
        } else {
            const char *dcwd = g_drive_cwd[(size_t)(drive - 'A')];
            base = (dcwd[0] != '\0' && dcwd[1] == ':' && dcwd[2] == '\\')
                       ? (dcwd + 3) : "";
        }
    } else if (input[0] == '\\' || input[0] == '/') {
        if (input[1] == '\\' || input[1] == '/') {
            *out_err = WIN32_ERROR_INVALID_NAME;
            return 0;
        }
        drive = g_cwd[0];
        base = "";
        rest = input + 1;
    } else {
        drive = g_cwd[0];
        base = (g_cwd[0] != '\0' && g_cwd[1] == ':' && g_cwd[2] == '\\')
                   ? (g_cwd + 3) : "";
        rest = input;
    }

    out[0] = drive;
    out[1] = ':';
    out[2] = '\\';
    out[3] = '\0';
    size_t len = 3U;

    if (base[0] != '\0' &&
        !k32x_append_path_segments(base, out, cap, &len, out_err)) {
        return 0;
    }
    if (!k32x_append_path_segments(rest, out, cap, &len, out_err)) {
        return 0;
    }
    *out_err = WIN32_ERROR_SUCCESS;
    return 1;
}

static uint64_t k32x_set_current_directory_impl(const char *input)
{
    win32_runtime_t *rt = win32_runtime_active();
    char resolved[K32X_PATH_MAX];
    uint32_t err = WIN32_ERROR_INVALID_NAME;
    win32_path_info_t info;

    if (!k32x_resolve_dir_path(input, resolved, sizeof(resolved), &err)) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }

    err = win32_path_info(resolved, &info);
    if (err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    if ((info.attributes & WIN32_FILE_ATTRIBUTE_DIRECTORY) == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_DIRECTORY);
        return WIN32_FALSE;
    }

    const size_t n = w32_strlen(resolved) + 1U;
    memcpy(g_cwd, resolved, n);
    if (resolved[0] >= 'A' && resolved[0] <= 'Z') {
        memcpy(g_drive_cwd[(size_t)(resolved[0] - 'A')], resolved, n);
    }
    k32x_build_environment();
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_GetCurrentDirectoryA(const uint64_t *args)
{
    const uint64_t swapped[2] = { args[1], args[0] };
    return k32x_directory_impl(swapped, 0, k32x_cwd());
}

static uint64_t k32x_GetCurrentDirectoryW(const uint64_t *args)
{
    const uint64_t swapped[2] = { args[1], args[0] };
    return k32x_directory_impl(swapped, 1, k32x_cwd());
}

static uint64_t k32x_SetCurrentDirectoryA(const uint64_t *args)
{
    const char *path = (const char *)(uintptr_t)args[0];
    if (path == NULL || path[0] == '\0') {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_NAME);
        return WIN32_FALSE;
    }
    return k32x_set_current_directory_impl(path);
}

static uint64_t k32x_SetErrorMode(const uint64_t *args)
{
    const uint32_t prev = g_error_mode;
    g_error_mode = (uint32_t)args[0];
    return (uint64_t)prev;
}

static uint64_t k32x_SetCurrentDirectoryW(const uint64_t *args)
{
    const uint16_t *wide = (const uint16_t *)(uintptr_t)args[0];
    char utf8[K32X_PATH_MAX * 3U + 1U];

    if (wide == NULL || wide[0] == 0U) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_NAME);
        return WIN32_FALSE;
    }
    size_t wlen = 0U;
    while (wlen < K32X_PATH_MAX && wide[wlen] != 0U) {
        ++wlen;
    }
    if (wlen >= K32X_PATH_MAX) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_FILENAME_EXCED_RANGE);
        return WIN32_FALSE;
    }
    (void)u32_text_in(args[0], 1, -1, utf8, sizeof(utf8));
    return k32x_set_current_directory_impl(utf8);
}

static uint64_t k32x_GetModuleHandleW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint16_t *name = (const uint16_t *)(uintptr_t)args[0];
    char ascii[K32X_WIDE_TMP_CAP];
    const char *base;
    int idx;

    if (rt == NULL || rt->peb == NULL) {
        return 0ULL;
    }
    if (name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return rt->peb->ImageBaseAddress;
    }

    const size_t name_len = k32x_wide_to_ascii(name, ascii, sizeof(ascii));
    if (name[name_len] != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
        return 0ULL;
    }
    base = ascii;
    for (const char *p = ascii; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    if (w32_strieq(ascii, rt->module_name) || w32_strieq(base, rt->module_name)) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return rt->peb->ImageBaseAddress;
    }
    idx = k32x_module_index_by_name(ascii);
    if (idx >= 0 && k32x_module_loaded(idx)) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return g_modules[idx].handle;
    }
    win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
    return 0ULL;
}

static uint64_t k32x_GetFileType(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t type = win32_kernel32_handle_file_type(args[0]);

    if (type == WIN32_FILE_TYPE_UNKNOWN) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
    } else {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    }
    return (uint64_t)type;
}

static uint64_t k32x_GetConsoleMode(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    uint32_t *mode = (uint32_t *)(uintptr_t)args[1];

    if (mode == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (!k32x_is_console_handle(handle)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (k32x_std_handle_equals(handle, WIN32_STD_INPUT_HANDLE)) {
        *mode = (uint32_t)g_console_in_mode;
    } else {
        *mode = (uint32_t)g_console_out_mode;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_SetConsoleMode(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    const uint32_t mode = (uint32_t)args[1];

    if (!k32x_is_console_handle(handle)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if ((mode & ~K32X_CONSOLE_MODE_MASK) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (k32x_std_handle_equals(handle, WIN32_STD_INPUT_HANDLE)) {
        if ((mode & K32X_CONSOLE_LINE_ECHO) != K32X_CONSOLE_LINE_ECHO) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
            return WIN32_FALSE;
        }
        g_console_in_mode = (uint64_t)mode;
    } else {
        g_console_out_mode = (uint64_t)mode;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_ReadConsoleA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    char *buf = (char *)(uintptr_t)args[1];
    const uint32_t chars = (uint32_t)args[2];
    uint32_t *out_read = (uint32_t *)(uintptr_t)args[3];
    size_t got = 0U;
    (void)args[4];

    if (out_read != NULL) {
        *out_read = 0U;
    }
    if (!k32x_console_input_target(rt, handle)) {
        return WIN32_FALSE;
    }
    if (buf == NULL && chars != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (chars == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    const uint32_t err = win32_console_read_line(rt, buf, (size_t)chars, &got);
    if (err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    if (out_read != NULL) {
        *out_read = (uint32_t)got;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_ReadConsoleW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    uint16_t *buf = (uint16_t *)(uintptr_t)args[1];
    const uint32_t chars = (uint32_t)args[2];
    uint32_t *out_read = (uint32_t *)(uintptr_t)args[3];
    char scratch[K32X_CONSOLE_SCRATCH];
    size_t got = 0U;
    (void)args[4];

    if (out_read != NULL) {
        *out_read = 0U;
    }
    if (!k32x_console_input_target(rt, handle)) {
        return WIN32_FALSE;
    }
    if (buf == NULL && chars != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (chars == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    /* One line at most; a chars larger than scratch returns scratch-full
     * and the pending buffer keeps the remainder for the next call. */
    const size_t cap = ((size_t)chars < sizeof(scratch)) ? (size_t)chars : sizeof(scratch);
    const uint32_t err = win32_console_read_line(rt, scratch, cap, &got);
    if (err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    uint16_t wide_tmp[K32X_CONSOLE_SCRATCH + 1U];
    const size_t units = k32x_utf8_to_utf16(scratch, got, wide_tmp, K32X_CONSOLE_SCRATCH + 1U, NULL);
    const size_t emit = (units < (size_t)chars) ? units : (size_t)chars;
    for (size_t i = 0U; i < emit; ++i) {
        buf[i] = wide_tmp[i];
    }
    if (out_read != NULL) {
        *out_read = (uint32_t)emit;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_WriteConsoleA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    const char *buf = (const char *)(uintptr_t)args[1];
    const uint32_t chars = (uint32_t)args[2];
    uint32_t *out_written = (uint32_t *)(uintptr_t)args[3];
    int is_stderr = 0;
    (void)args[4];

    if (out_written != NULL) {
        *out_written = 0U;
    }
    if (!k32x_console_output_target(rt, handle, &is_stderr)) {
        return WIN32_FALSE;
    }
    if (buf == NULL && chars != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (chars > 0U && !k32x_console_has_sink(rt)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    k32x_console_emit(rt, is_stderr, buf, (size_t)chars);
    if (out_written != NULL) {
        *out_written = chars;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_WriteConsoleW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    const uint16_t *buf = (const uint16_t *)(uintptr_t)args[1];
    const uint32_t chars = (uint32_t)args[2];
    uint32_t *out_written = (uint32_t *)(uintptr_t)args[3];
    char scratch[K32X_CONSOLE_SCRATCH];
    size_t done = 0U;
    int is_stderr = 0;
    (void)args[4];

    if (out_written != NULL) {
        *out_written = 0U;
    }
    if (!k32x_console_output_target(rt, handle, &is_stderr)) {
        return WIN32_FALSE;
    }
    if (buf == NULL && chars != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (chars > 0U && !k32x_console_has_sink(rt)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }

    /* The console takes UTF-8, as GetConsoleOutputCP says. */
    while (done < chars) {
        size_t used = 0U;
        while (done < chars && used + 4U <= sizeof(scratch)) {
            used += k32x_utf8(k32x_next_code_point(buf, chars, &done), (uint8_t *)scratch + used);
        }
        k32x_console_emit(rt, is_stderr, scratch, used);
    }
    if (out_written != NULL) {
        *out_written = chars;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

/* Win32 x64 MEMORY_BASIC_INFORMATION, including PartitionId and padding. */
#define K32X_PAGE_NOACCESS 0x01U
#define K32X_PAGE_EXECUTE_READWRITE 0x40U
#define K32X_MEM_COMMIT 0x1000U
#define K32X_MEM_RESERVE 0x2000U
#define K32X_MEM_FREE 0x10000U
#define K32X_MEM_PRIVATE 0x20000U
#define K32X_MEM_IMAGE 0x01000000U

typedef struct {
    uint64_t base_address;
    uint64_t allocation_base;
    uint32_t allocation_protect;
    uint16_t partition_id;
    uint16_t padding1;
    uint64_t region_size;
    uint32_t state;
    uint32_t protect;
    uint32_t type;
    uint32_t padding2;
} k32x_memory_basic_information_t;

_Static_assert(sizeof(k32x_memory_basic_information_t) == 48U,
               "MEMORY_BASIC_INFORMATION x64 layout");

static int k32x_range_inside(uint64_t addr, uint64_t size,
                             uint64_t base, uint64_t length)
{
    if (!base || !length || addr < base || !size) return 0;
    const uint64_t offset = addr - base;
    return offset < length && size <= length - offset;
}

static uint64_t k32x_VirtualProtect(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (!rt || !args) return WIN32_FALSE;
    const uint64_t addr = args[0];
    const uint64_t size = args[1];
    const uint32_t protect = (uint32_t)args[2];
    uint32_t *old_protect = (uint32_t *)(uintptr_t)args[3];
    int inside = 0;
    uint64_t alloc_base = 0ULL;
    uint32_t alloc_type = K32X_MEM_PRIVATE;

    if (rt->image.image_base)
        inside = k32x_range_inside(addr, size,
                 (uint64_t)(uintptr_t)rt->image.image_base,
                 (uint64_t)rt->image.image_size);
    if (inside) {
        alloc_base = (uint64_t)(uintptr_t)rt->image.image_base;
        alloc_type = K32X_MEM_IMAGE;
    } else if (rt->pool && rt->pool->base) {
        inside = k32x_range_inside(addr, size,
                 (uint64_t)(uintptr_t)rt->pool->base,
                 (uint64_t)rt->pool->capacity);
        alloc_base = (uint64_t)(uintptr_t)rt->pool->base;
    }

    if (!addr || !size || !old_protect || size > UINT64_MAX - addr ||
        args[2] > UINT32_MAX || !win32_protect_valid(protect) || !inside) {
        win32_set_last_error(rt, 87U);
        return WIN32_FALSE;
    }
    if ((protect & 0x700U) != 0U || !rt->hooks ||
        !rt->hooks->protect_memory) {
        win32_set_last_error(rt, 50U); /* ERROR_NOT_SUPPORTED */
        return WIN32_FALSE;
    }
    const uint64_t page_base = addr & ~0xFFFULL;
    const uint64_t page_end = (addr + size + 0xFFFULL) & ~0xFFFULL;
    win32_protect_range_t range;
    range.base = page_base;
    range.size = page_end - page_base;
    range.allocation_base = alloc_base;
    range.protect = protect;
    range.allocation_protect = K32X_PAGE_EXECUTE_READWRITE;
    range.state = K32X_MEM_COMMIT;
    range.type = alloc_type;
    uint32_t old = K32X_PAGE_EXECUTE_READWRITE;
    win32_protect_range_t tracked;
    if (win32_protect_track_find(addr, &tracked)) {
        if (tracked.state != K32X_MEM_COMMIT) {
            win32_set_last_error(rt, 487U);
            return WIN32_FALSE;
        }
        old = tracked.protect;
        range.allocation_base = tracked.allocation_base;
        range.allocation_protect = tracked.allocation_protect;
        range.type = tracked.type;
    }
    if (page_end <= page_base ||
        !win32_protect_track_mergeable(&range)) {
        win32_set_last_error(rt, 50U);
        return WIN32_FALSE;
    }
    const uint32_t err = rt->hooks->protect_memory(
        rt->hooks->ctx, page_base, page_end - page_base, protect);
    if (err != 0U) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    win32_protect_track_record(&range);
    *old_protect = old;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_VirtualQuery(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (!rt || !args) return 0ULL;
    const uint64_t addr = args[0];
    k32x_memory_basic_information_t *mbi =
        (k32x_memory_basic_information_t *)(uintptr_t)args[1];
    if (!mbi || args[2] < sizeof(*mbi)) {
        win32_set_last_error(rt, 87U);
        return 0ULL;
    }
    memset(mbi, 0, sizeof(*mbi));
    mbi->base_address = addr & ~0xFFFULL;

    win32_protect_range_t tracked;
    if (win32_protect_track_find(addr, &tracked)) {
        mbi->allocation_base = tracked.allocation_base;
        mbi->allocation_protect = tracked.allocation_protect;
        mbi->region_size =
            tracked.base + tracked.size - mbi->base_address;
        mbi->state = tracked.state;
        mbi->protect = tracked.protect;
        mbi->type = tracked.type;
    } else if (rt->image.image_base &&
        k32x_range_inside(addr, 1ULL,
            (uint64_t)(uintptr_t)rt->image.image_base,
            (uint64_t)rt->image.image_size)) {
        const uint64_t base = (uint64_t)(uintptr_t)rt->image.image_base;
        const uint64_t length = (uint64_t)rt->image.image_size;
        mbi->allocation_base = base;
        mbi->allocation_protect = K32X_PAGE_EXECUTE_READWRITE;
        mbi->region_size = length - (mbi->base_address - base);
        mbi->state = K32X_MEM_COMMIT;
        mbi->protect = K32X_PAGE_EXECUTE_READWRITE;
        mbi->type = K32X_MEM_IMAGE;
    } else if (rt->pool && rt->pool->base &&
        k32x_range_inside(addr, 1ULL,
            (uint64_t)(uintptr_t)rt->pool->base,
            (uint64_t)rt->pool->capacity)) {
        const uint64_t base = (uint64_t)(uintptr_t)rt->pool->base;
        const uint64_t length = (uint64_t)rt->pool->capacity;
        mbi->allocation_base = base;
        mbi->allocation_protect = K32X_PAGE_EXECUTE_READWRITE;
        mbi->region_size = length - (mbi->base_address - base);
        mbi->state = K32X_MEM_COMMIT;
        mbi->protect = K32X_PAGE_EXECUTE_READWRITE;
        mbi->type = K32X_MEM_PRIVATE;
    } else {
        mbi->region_size = 0x1000ULL;
        mbi->state = K32X_MEM_FREE;
        mbi->protect = K32X_PAGE_NOACCESS;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return sizeof(*mbi);
}

uint32_t win32_path_info(const char *path, win32_path_info_t *out)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (path == NULL || path[0] == '\0') return WIN32_ERROR_PATH_NOT_FOUND;
    if (rt == NULL || rt->hooks == NULL || rt->hooks->path_info == NULL) return WIN32_ERROR_NOT_SUPPORTED;
    memset(out, 0, sizeof(*out));
    return rt->hooks->path_info(rt->hooks->ctx, path, out);
}

uint32_t win32_make_directory(const char *path)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->hooks == NULL || rt->hooks->dir_create == NULL) return WIN32_ERROR_NOT_SUPPORTED;
    return rt->hooks->dir_create(rt->hooks->ctx, path);
}

/* ---- Directory enumeration (FindFirst/Next/Close) & path normalization ---- */
#define K32X_FIND_SLOTS      16U
#define K32X_FIND_HANDLE_BASE 0x46494E4400000000ULL

typedef struct {
    uint32_t dwFileAttributes;
    WIN32_FILETIME ftCreationTime;
    WIN32_FILETIME ftLastAccessTime;
    WIN32_FILETIME ftLastWriteTime;
    uint32_t nFileSizeHigh;
    uint32_t nFileSizeLow;
    uint32_t dwReserved0;
    uint32_t dwReserved1;
    char     cFileName[260];
    char     cAlternateFileName[14];
} k32x_find_data_a_t;

typedef struct {
    uint32_t dwFileAttributes;
    WIN32_FILETIME ftCreationTime;
    WIN32_FILETIME ftLastAccessTime;
    WIN32_FILETIME ftLastWriteTime;
    uint32_t nFileSizeHigh;
    uint32_t nFileSizeLow;
    uint32_t dwReserved0;
    uint32_t dwReserved1;
    uint16_t cFileName[260];
    uint16_t cAlternateFileName[14];
} k32x_find_data_w_t;

_Static_assert(sizeof(k32x_find_data_a_t) == 320U, "WIN32_FIND_DATAA size");
_Static_assert(sizeof(k32x_find_data_w_t) == 592U, "WIN32_FIND_DATAW size");

typedef struct {
    int      active;
    uint32_t index;
    char     dir[260];
    char     pattern[260];
} k32x_find_state_t;

static k32x_find_state_t g_finds[K32X_FIND_SLOTS];

static int k32x_wild_match(const char *pat, const char *name)
{
    if (pat[0] == '\0') return 0;
    if (w32_streq(pat, "*.*")) return 1;
    const char *p = pat, *s = name, *star_p = NULL, *star_s = NULL;
    while (*s != '\0') {
        if (*p == '*') {
            star_p = ++p;
            star_s = s;
        } else if (*p == '?' || w32_tolower(*p) == w32_tolower(*s)) {
            ++p;
            ++s;
        } else if (star_p != NULL) {
            p = star_p;
            s = ++star_s;
        } else {
            return 0;
        }
    }
    while (*p == '*') ++p;
    return *p == '\0';
}

static void k32x_fill_find_a(const win32_path_info_t *info, k32x_find_data_a_t *out)
{
    memset(out, 0, sizeof(*out));
    out->dwFileAttributes = info->attributes;
    out->nFileSizeHigh = (uint32_t)(info->size >> 32);
    out->nFileSizeLow = (uint32_t)(info->size & 0xFFFFFFFFULL);
    w32_strlcpy(out->cFileName, info->name, sizeof(out->cFileName));
}

static void k32x_fill_find_w(const win32_path_info_t *info, k32x_find_data_w_t *out)
{
    memset(out, 0, sizeof(*out));
    out->dwFileAttributes = info->attributes;
    out->nFileSizeHigh = (uint32_t)(info->size >> 32);
    out->nFileSizeLow = (uint32_t)(info->size & 0xFFFFFFFFULL);
    (void)k32x_utf8_to_utf16(info->name, w32_strlen(info->name),
                             out->cFileName, 260U, NULL);
}

static uint32_t k32x_find_step(k32x_find_state_t *st, win32_path_info_t *out)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->hooks == NULL || rt->hooks->dir_entry == NULL) {
        return WIN32_ERROR_NOT_SUPPORTED;
    }
    for (;;) {
        const uint32_t err = rt->hooks->dir_entry(rt->hooks->ctx, st->dir, st->index, out);
        if (err != WIN32_ERROR_SUCCESS) return err;
        ++st->index;
        if (k32x_wild_match(st->pattern, out->name)) return WIN32_ERROR_SUCCESS;
    }
}

static uint64_t k32x_find_open(const char *spec, void *data, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (spec == NULL || spec[0] == '\0' || data == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->dir_entry == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    uint32_t slot = 0U;
    while (slot < K32X_FIND_SLOTS && g_finds[slot].active) ++slot;
    if (slot >= K32X_FIND_SLOTS) {
        win32_set_last_error(rt, WIN32_ERROR_TOO_MANY_OPEN_FILES);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    k32x_find_state_t *st = &g_finds[slot];
    size_t sep = 0U;
    int has_sep = 0;
    for (size_t i = 0U; spec[i] != '\0'; ++i) {
        if (spec[i] == '\\' || spec[i] == '/') {
            sep = i;
            has_sep = 1;
        }
    }
    if (has_sep) {
        const size_t dlen = (sep == 0U || (sep == 2U && spec[1] == ':')) ? (sep + 1U) : sep;
        if (dlen >= sizeof(st->dir)) {
            win32_set_last_error(rt, WIN32_ERROR_FILENAME_EXCED_RANGE);
            return WIN32_INVALID_HANDLE_VALUE;
        }
        memcpy(st->dir, spec, dlen);
        st->dir[dlen] = '\0';
        w32_strlcpy(st->pattern, spec + sep + 1U, sizeof(st->pattern));
    } else {
        w32_strlcpy(st->dir, "D:\\", sizeof(st->dir));
        w32_strlcpy(st->pattern, spec, sizeof(st->pattern));
    }
    st->index = 0U;
    win32_path_info_t info;
    const uint32_t err = k32x_find_step(st, &info);
    if (err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, err == WIN32_ERROR_NO_MORE_FILES ? WIN32_ERROR_FILE_NOT_FOUND : err);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    st->active = 1;
    if (wide) k32x_fill_find_w(&info, (k32x_find_data_w_t *)data);
    else k32x_fill_find_a(&info, (k32x_find_data_a_t *)data);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return K32X_FIND_HANDLE_BASE | (uint64_t)slot;
}

static uint64_t k32x_find_next(uint64_t handle, void *data, int wide)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t slot = handle & 0xFFFFULL;
    if (data == NULL || (handle & ~0xFFFFULL) != K32X_FIND_HANDLE_BASE ||
        slot >= K32X_FIND_SLOTS || !g_finds[slot].active) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    win32_path_info_t info;
    const uint32_t err = k32x_find_step(&g_finds[slot], &info);
    win32_set_last_error(rt, err);
    if (err != WIN32_ERROR_SUCCESS) return WIN32_FALSE;
    if (wide) k32x_fill_find_w(&info, (k32x_find_data_w_t *)data);
    else k32x_fill_find_a(&info, (k32x_find_data_a_t *)data);
    return WIN32_TRUE;
}

static uint64_t k32x_FindFirstFileA(const uint64_t *args)
{
    return k32x_find_open((const char *)(uintptr_t)args[0], (void *)(uintptr_t)args[1], 0);
}

static uint64_t k32x_FindFirstFileW(const uint64_t *args)
{
    char spec[260U * 3U + 1U];
    if (args[0] == 0ULL || args[1] == 0ULL) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    (void)u32_text_in(args[0], 1, -1, spec, sizeof(spec));
    return k32x_find_open(spec, (void *)(uintptr_t)args[1], 1);
}

static uint64_t k32x_FindNextFileA(const uint64_t *args)
{
    return k32x_find_next(args[0], (void *)(uintptr_t)args[1], 0);
}

static uint64_t k32x_FindNextFileW(const uint64_t *args)
{
    return k32x_find_next(args[0], (void *)(uintptr_t)args[1], 1);
}

static uint64_t k32x_FindClose(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t handle = args[0];
    const uint64_t slot = handle & 0xFFFFULL;
    if ((handle & ~0xFFFFULL) != K32X_FIND_HANDLE_BASE ||
        slot >= K32X_FIND_SLOTS || !g_finds[slot].active) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    g_finds[slot].active = 0;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static size_t k32x_normalize_path(const char *src, char *out, size_t cap)
{
    char parts[32][64];
    size_t depth = 0U, i = 0U;
    char drive = 'D';
    if (((src[0] >= 'A' && src[0] <= 'Z') || (src[0] >= 'a' && src[0] <= 'z')) &&
        src[1] == ':') {
        drive = (src[0] >= 'a') ? (char)(src[0] - 'a' + 'A') : src[0];
        i = 2U;
    }
    while (src[i] == '\\' || src[i] == '/') ++i;
    while (src[i] != '\0') {
        char seg[64];
        size_t n = 0U;
        while (src[i] != '\0' && src[i] != '\\' && src[i] != '/') {
            if (n + 1U < sizeof(seg)) seg[n++] = src[i];
            ++i;
        }
        seg[n] = '\0';
        while (src[i] == '\\' || src[i] == '/') ++i;
        if (n == 0U || (n == 1U && seg[0] == '.')) continue;
        if (n == 2U && seg[0] == '.' && seg[1] == '.') {
            if (depth > 0U) --depth;
            continue;
        }
        if (depth < 32U) w32_strlcpy(parts[depth++], seg, sizeof(parts[0]));
    }
    size_t pos = 0U;
    if (cap >= 4U) {
        out[pos++] = drive;
        out[pos++] = ':';
        out[pos++] = '\\';
    }
    for (size_t k = 0U; k < depth && pos + 1U < cap; ++k) {
        if (k > 0U && pos + 1U < cap) out[pos++] = '\\';
        for (size_t j = 0U; parts[k][j] != '\0' && pos + 1U < cap; ++j)
            out[pos++] = parts[k][j];
    }
    if (cap > 0U) out[pos] = '\0';
    return pos;
}

static uint64_t k32x_GetFullPathNameA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const char *src = (const char *)(uintptr_t)args[0];
    const uint32_t cap = (uint32_t)args[1];
    char *dst = (char *)(uintptr_t)args[2];
    char **file_part = (char **)(uintptr_t)args[3];
    char norm[260];
    if (src == NULL || src[0] == '\0') {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    const size_t len = k32x_normalize_path(src, norm, sizeof(norm));
    if (dst == NULL || cap <= len) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)(len + 1U);
    }
    memcpy(dst, norm, len + 1U);
    if (file_part != NULL) {
        char *last = NULL;
        for (size_t i = 0U; i < len; ++i) {
            if (dst[i] == '\\') last = dst + i + 1U;
        }
        *file_part = (last != NULL && *last != '\0') ? last : NULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)len;
}

static uint64_t k32x_GetFullPathNameW(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t cap = (uint32_t)args[1];
    uint16_t *dst = (uint16_t *)(uintptr_t)args[2];
    uint16_t **file_part = (uint16_t **)(uintptr_t)args[3];
    char src_u8[260U * 3U + 1U];
    char norm[260];
    uint16_t wide[260];
    if (args[0] == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    (void)u32_text_in(args[0], 1, -1, src_u8, sizeof(src_u8));
    if (src_u8[0] == '\0') {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    (void)k32x_normalize_path(src_u8, norm, sizeof(norm));
    const size_t len = k32x_utf8_to_utf16(norm, w32_strlen(norm), wide, 260U, NULL);
    if (dst == NULL || cap <= len) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return (uint64_t)(len + 1U);
    }
    memcpy(dst, wide, (len + 1U) * sizeof(uint16_t));
    if (file_part != NULL) {
        uint16_t *last = NULL;
        for (size_t i = 0U; i < len; ++i) {
            if (dst[i] == (uint16_t)'\\') last = dst + i + 1U;
        }
        *file_part = (last != NULL && *last != 0U) ? last : NULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)len;
}

static uint64_t k32x_CreateDirectoryA(const uint64_t *args)
{
    const char *path = (const char *)(uintptr_t)args[0];
    uint32_t err = WIN32_ERROR_INVALID_PARAMETER;
    if (path != NULL && path[0] != '\0') {
        size_t n = 0U;
        while (n < 260U && path[n] != '\0') ++n;
        err = n < 260U ? win32_make_directory(path) : WIN32_ERROR_FILENAME_EXCED_RANGE;
    }
    win32_set_last_error(win32_runtime_active(), err);
    return err == WIN32_ERROR_SUCCESS ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_CreateDirectoryW(const uint64_t *args)
{
    char path[260U * 3U + 1U];
    uint32_t err = WIN32_ERROR_INVALID_PARAMETER;
    if (args[0] != 0ULL) {
        const uint16_t *wide = (const uint16_t *)(uintptr_t)args[0];
        size_t n = 0U;
        while (n < 260U && wide[n] != 0U) ++n;
        if (n == 0U) {
            err = WIN32_ERROR_PATH_NOT_FOUND;
        } else if (n < 260U) {
            (void)u32_text_in(args[0], 1, -1, path, sizeof(path));
            err = win32_make_directory(path);
        } else {
            err = WIN32_ERROR_FILENAME_EXCED_RANGE;
        }
    }
    win32_set_last_error(win32_runtime_active(), err);
    return err == WIN32_ERROR_SUCCESS ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_RemoveDirectoryA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const char *path = (const char *)(uintptr_t)args[0];
    uint32_t err = WIN32_ERROR_INVALID_PARAMETER;
    if (path != NULL && path[0] != '\0') {
        size_t n = 0U;
        while (n < 260U && path[n] != '\0') ++n;
        if (n >= 260U) {
            err = WIN32_ERROR_FILENAME_EXCED_RANGE;
        } else if (rt == NULL || rt->hooks == NULL || rt->hooks->dir_remove == NULL) {
            err = WIN32_ERROR_NOT_SUPPORTED;
        } else {
            err = rt->hooks->dir_remove(rt->hooks->ctx, path);
        }
    }
    win32_set_last_error(rt, err);
    return err == WIN32_ERROR_SUCCESS ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_RemoveDirectoryW(const uint64_t *args)
{
    char path[260U * 3U + 1U];
    if (args[0] == 0ULL) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    (void)u32_text_in(args[0], 1, -1, path, sizeof(path));
    const uint64_t a[1] = { (uint64_t)(uintptr_t)path };
    return k32x_RemoveDirectoryA(a);
}

static uint64_t k32x_MoveFileA(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const char *src = (const char *)(uintptr_t)args[0];
    const char *dst = (const char *)(uintptr_t)args[1];
    uint32_t err = WIN32_ERROR_INVALID_PARAMETER;
    if (src != NULL && src[0] != '\0' && dst != NULL && dst[0] != '\0') {
        size_t n1 = 0U, n2 = 0U;
        while (n1 < 260U && src[n1] != '\0') ++n1;
        while (n2 < 260U && dst[n2] != '\0') ++n2;
        if (n1 >= 260U || n2 >= 260U) {
            err = WIN32_ERROR_FILENAME_EXCED_RANGE;
        } else if (rt == NULL || rt->hooks == NULL || rt->hooks->file_move == NULL) {
            err = WIN32_ERROR_NOT_SUPPORTED;
        } else {
            err = rt->hooks->file_move(rt->hooks->ctx, src, dst);
        }
    }
    win32_set_last_error(rt, err);
    return err == WIN32_ERROR_SUCCESS ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_MoveFileW(const uint64_t *args)
{
    char src[260U * 3U + 1U];
    char dst[260U * 3U + 1U];
    if (args[0] == 0ULL || args[1] == 0ULL) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    (void)u32_text_in(args[0], 1, -1, src, sizeof(src));
    (void)u32_text_in(args[1], 1, -1, dst, sizeof(dst));
    const uint64_t a[2] = { (uint64_t)(uintptr_t)src, (uint64_t)(uintptr_t)dst };
    return k32x_MoveFileA(a);
}

static uint64_t k32x_GetFileAttributesA(const uint64_t *args)
{
    const char *src = (const char *)(uintptr_t)args[0];
    win32_path_info_t info;
    uint32_t err = WIN32_ERROR_INVALID_PARAMETER;
    if (src != NULL) {
        size_t n = 0U;
        while (n < 260U && src[n] != '\0') ++n;
        err = n < 260U ? win32_path_info(src, &info) : WIN32_ERROR_FILENAME_EXCED_RANGE;
    }
    win32_set_last_error(win32_runtime_active(), err);
    return err == WIN32_ERROR_SUCCESS ? info.attributes : 0xFFFFFFFFULL;
}

static uint64_t k32x_GetLogicalDrives(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    (void)args;
    if (rt == NULL || rt->hooks == NULL || rt->hooks->drive_mask == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return 0ULL;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)rt->hooks->drive_mask(rt->hooks->ctx);
}

static uint64_t k32x_drive_type_for(const char *root)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->hooks == NULL || rt->hooks->drive_mask == NULL) {
        return 0ULL; /* DRIVE_UNKNOWN */
    }
    if (root == NULL || root[0] == '\0') {
        return 0ULL; /* DRIVE_UNKNOWN */
    }
    const char c = root[0];
    unsigned bit = 32U;
    if (c >= 'A' && c <= 'Z') bit = (unsigned)(c - 'A');
    else if (c >= 'a' && c <= 'z') bit = (unsigned)(c - 'a');
    if (bit >= 26U || root[1] != ':' ||
        (root[2] != '\0' && !((root[2] == '\\' || root[2] == '/') && root[3] == '\0'))) {
        return 1ULL; /* DRIVE_NO_ROOT_DIR */
    }
    const uint32_t mask = rt->hooks->drive_mask(rt->hooks->ctx);
    return (mask & (1U << bit)) != 0U ? 3ULL /* DRIVE_FIXED */ : 1ULL /* DRIVE_NO_ROOT_DIR */;
}

static uint64_t k32x_GetDriveTypeA(const uint64_t *args)
{
    return k32x_drive_type_for((const char *)(uintptr_t)args[0]);
}

static uint64_t k32x_GetDriveTypeW(const uint64_t *args)
{
    char root[8];
    if (args[0] == 0ULL) return 0ULL;
    (void)u32_text_in(args[0], 1, -1, root, sizeof(root));
    return k32x_drive_type_for(root);
}

typedef struct {
    uint32_t dwLength;
    uint32_t dwMemoryLoad;
    uint64_t ullTotalPhys;
    uint64_t ullAvailPhys;
    uint64_t ullTotalPageFile;
    uint64_t ullAvailPageFile;
    uint64_t ullTotalVirtual;
    uint64_t ullAvailVirtual;
    uint64_t ullAvailExtendedVirtual;
} k32x_memory_status_ex_t;

static uint64_t k32x_GlobalMemoryStatusEx(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    k32x_memory_status_ex_t *ms = (k32x_memory_status_ex_t *)(uintptr_t)args[0];
    if (ms == NULL || ms->dwLength < sizeof(*ms)) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->mem_info == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    uint64_t total = 0ULL, avail = 0ULL;
    rt->hooks->mem_info(rt->hooks->ctx, &total, &avail);
    if (avail > total) avail = total;
    ms->dwMemoryLoad = total != 0ULL ? (uint32_t)(((total - avail) * 100ULL) / total) : 0U;
    ms->ullTotalPhys = total;
    ms->ullAvailPhys = avail;
    ms->ullTotalPageFile = total;
    ms->ullAvailPageFile = avail;
    ms->ullTotalVirtual = 0x00007FFFFFFF0000ULL;
    ms->ullAvailVirtual = avail;
    ms->ullAvailExtendedVirtual = 0ULL;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32x_copy_file_impl(const char *src, const char *dst, int fail_if_exists)
{
    win32_runtime_t *rt = win32_runtime_active();
    if (src == NULL || src[0] == '\0' || dst == NULL || dst[0] == '\0') {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (rt == NULL || rt->hooks == NULL || rt->hooks->file_write == NULL ||
        (rt->hooks->file_read_at == NULL && rt->hooks->file_read == NULL)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    uint32_t open_flags = WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_TRUNC;
    if (fail_if_exists) open_flags |= WIN32_HOOK_WRITE_EXCL;

    if (rt->hooks->file_read_at != NULL) {
        uint8_t buf[4096];
        uint64_t off = 0ULL;
        size_t got = 0U, done = 0U;
        uint32_t err = rt->hooks->file_read_at(rt->hooks->ctx, src, 0ULL, buf, sizeof(buf), &got);
        if (err != WIN32_ERROR_SUCCESS) {
            win32_set_last_error(rt, err);
            return WIN32_FALSE;
        }
        err = rt->hooks->file_write(rt->hooks->ctx, dst, 0ULL, buf, got, open_flags, &done);
        if (err != WIN32_ERROR_SUCCESS || done != got) {
            win32_set_last_error(rt, err != WIN32_ERROR_SUCCESS ? err : WIN32_ERROR_DISK_FULL);
            return WIN32_FALSE;
        }
        off += got;
        while (got == sizeof(buf)) {
            got = 0U;
            err = rt->hooks->file_read_at(rt->hooks->ctx, src, off, buf, sizeof(buf), &got);
            if (err != WIN32_ERROR_SUCCESS) {
                win32_set_last_error(rt, err);
                return WIN32_FALSE;
            }
            if (got == 0U) break;
            done = 0U;
            err = rt->hooks->file_write(rt->hooks->ctx, dst, off, buf, got, 0U, &done);
            if (err != WIN32_ERROR_SUCCESS || done != got) {
                win32_set_last_error(rt, err != WIN32_ERROR_SUCCESS ? err : WIN32_ERROR_DISK_FULL);
                return WIN32_FALSE;
            }
            off += got;
        }
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }

    if (rt->pool == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return WIN32_FALSE;
    }
    const size_t mark = mem_pool_mark(rt->pool);
    const size_t cap = 65536U;
    void *mem = NULL;
    if (mem_pool_alloc(rt->pool, cap, 16U, &mem) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return WIN32_FALSE;
    }
    size_t got = 0U, done = 0U;
    uint32_t err = rt->hooks->file_read(rt->hooks->ctx, src, (uint8_t *)mem, cap, &got);
    if (err == WIN32_ERROR_SUCCESS) {
        err = rt->hooks->file_write(rt->hooks->ctx, dst, 0ULL, (const uint8_t *)mem, got, open_flags, &done);
    }
    (void)mem_pool_rollback(rt->pool, mark);
    win32_set_last_error(rt, err);
    return (err == WIN32_ERROR_SUCCESS && done == got) ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32x_CopyFileA(const uint64_t *args)
{
    return k32x_copy_file_impl((const char *)(uintptr_t)args[0],
                               (const char *)(uintptr_t)args[1],
                               args[2] != 0ULL);
}

static uint64_t k32x_CopyFileW(const uint64_t *args)
{
    char src[260U * 3U + 1U], dst[260U * 3U + 1U];
    if (args[0] == 0ULL || args[1] == 0ULL) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    (void)u32_text_in(args[0], 1, -1, src, sizeof(src));
    (void)u32_text_in(args[1], 1, -1, dst, sizeof(dst));
    return k32x_copy_file_impl(src, dst, args[2] != 0ULL);
}

static uint64_t k32x_GetFileAttributesW(const uint64_t *args)
{
    char path[260U * 3U + 1U];
    win32_path_info_t info;
    uint32_t err = WIN32_ERROR_INVALID_PARAMETER;
    if (args[0] != 0ULL) {
        const uint16_t *wide = (const uint16_t *)(uintptr_t)args[0];
        size_t n = 0U;
        while (n < 260U && wide[n] != 0U) ++n;
        err = WIN32_ERROR_FILENAME_EXCED_RANGE;
        if (n < 260U) {
            (void)u32_text_in(args[0], 1, -1, path, sizeof(path));
            err = win32_path_info(path, &info);
        }
    }
    win32_set_last_error(win32_runtime_active(), err);
    return err == WIN32_ERROR_SUCCESS ? info.attributes : 0xFFFFFFFFULL;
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
    { "kernel32.dll", "GetVersion", 0U, 0U, k32x_GetVersion },
    { "kernel32.dll", "GetVersionExA", 0U, 1U, k32x_GetVersionExA },
    { "kernel32.dll", "GetModuleFileNameA", 0U, 3U, k32x_GetModuleFileNameA },
    { "kernel32.dll", "GetModuleFileNameW", 0U, 3U, k32x_GetModuleFileNameW },
    { "kernel32.dll", "GetCommandLineW", 0U, 0U, k32x_GetCommandLineW },
    { "kernel32.dll", "GetStartupInfoA", 0U, 1U, k32x_GetStartupInfoA },
    { "kernel32.dll", "GetStartupInfoW", 0U, 1U, k32x_GetStartupInfoW },
    { "kernel32.dll", "GetTickCount", 0U, 0U, k32x_GetTickCount },
    { "kernel32.dll", "GetTickCount64", 0U, 0U, k32x_GetTickCount64 },
    { "kernel32.dll", "Sleep", 0U, 1U, k32x_Sleep },
    { "kernel32.dll", "SetUnhandledExceptionFilter", 0U, 1U, k32x_SetUnhandledExceptionFilter },
    { "kernel32.dll", "IsDBCSLeadByteEx", 0U, 2U, k32x_IsDBCSLeadByteEx },
    { "kernel32.dll", "MultiByteToWideChar", 0U, 6U, k32x_MultiByteToWideChar },
    { "kernel32.dll", "WideCharToMultiByte", 0U, 8U, k32x_WideCharToMultiByte },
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
    { "kernel32.dll", "FindFirstFileA", 0U, 2U, k32x_FindFirstFileA },
    { "kernel32.dll", "FindFirstFileW", 0U, 2U, k32x_FindFirstFileW },
    { "kernel32.dll", "FindNextFileA", 0U, 2U, k32x_FindNextFileA },
    { "kernel32.dll", "FindNextFileW", 0U, 2U, k32x_FindNextFileW },
    { "kernel32.dll", "FindClose", 0U, 1U, k32x_FindClose },
    { "kernel32.dll", "GetFullPathNameA", 0U, 4U, k32x_GetFullPathNameA },
    { "kernel32.dll", "GetFullPathNameW", 0U, 4U, k32x_GetFullPathNameW },
    { "kernel32.dll", "CreateDirectoryA", 0U, 2U, k32x_CreateDirectoryA },
    { "kernel32.dll", "CreateDirectoryW", 0U, 2U, k32x_CreateDirectoryW },
    { "kernel32.dll", "RemoveDirectoryA", 0U, 1U, k32x_RemoveDirectoryA },
    { "kernel32.dll", "RemoveDirectoryW", 0U, 1U, k32x_RemoveDirectoryW },
    { "kernel32.dll", "MoveFileA", 0U, 2U, k32x_MoveFileA },
    { "kernel32.dll", "MoveFileW", 0U, 2U, k32x_MoveFileW },
    { "kernel32.dll", "CopyFileA", 0U, 3U, k32x_CopyFileA },
    { "kernel32.dll", "CopyFileW", 0U, 3U, k32x_CopyFileW },
    { "kernel32.dll", "GetFileAttributesA", 0U, 1U, k32x_GetFileAttributesA },
    { "kernel32.dll", "GetFileAttributesW", 0U, 1U, k32x_GetFileAttributesW },
    { "kernel32.dll", "GetLogicalDrives", 0U, 0U, k32x_GetLogicalDrives },
    { "kernel32.dll", "GetDriveTypeA", 0U, 1U, k32x_GetDriveTypeA },
    { "kernel32.dll", "GetDriveTypeW", 0U, 1U, k32x_GetDriveTypeW },
    { "kernel32.dll", "GlobalMemoryStatusEx", 0U, 1U, k32x_GlobalMemoryStatusEx },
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
    { "kernel32.dll", "TlsSetValue", 0U, 2U, k32x_TlsSetValue },
    { "kernel32.dll", "LoadLibraryA", 0U, 1U, k32x_LoadLibraryA },
    { "kernel32.dll", "LoadLibraryW", 0U, 1U, k32x_LoadLibraryW },
    { "kernel32.dll", "FreeLibrary", 0U, 1U, k32x_FreeLibrary },
    { "kernel32.dll", "GetProcAddress", 0U, 2U, k32x_GetProcAddress },
    { "kernel32.dll", "GetEnvironmentStringsW", 0U, 0U, k32x_GetEnvironmentStringsW },
    { "kernel32.dll", "FreeEnvironmentStringsW", 0U, 1U, k32x_FreeEnvironmentStringsW },
    { "kernel32.dll", "GetEnvironmentVariableA", 0U, 3U, k32x_GetEnvironmentVariableA },
    { "kernel32.dll", "GetEnvironmentVariableW", 0U, 3U, k32x_GetEnvironmentVariableW },
    { "kernel32.dll", "ExpandEnvironmentStringsA", 0U, 3U, k32x_ExpandEnvironmentStringsA },
    { "kernel32.dll", "ExpandEnvironmentStringsW", 0U, 3U, k32x_ExpandEnvironmentStringsW },
    { "kernel32.dll", "GetSystemDirectoryA", 0U, 2U, k32x_GetSystemDirectoryA },
    { "kernel32.dll", "GetSystemDirectoryW", 0U, 2U, k32x_GetSystemDirectoryW },
    { "kernel32.dll", "GetWindowsDirectoryA", 0U, 2U, k32x_GetWindowsDirectoryA },
    { "kernel32.dll", "GetWindowsDirectoryW", 0U, 2U, k32x_GetWindowsDirectoryW },
    { "kernel32.dll", "GetSystemWindowsDirectoryA", 0U, 2U, k32x_GetSystemWindowsDirectoryA },
    { "kernel32.dll", "GetSystemWindowsDirectoryW", 0U, 2U, k32x_GetSystemWindowsDirectoryW },
    { "kernel32.dll", "GetCurrentDirectoryA", 0U, 2U, k32x_GetCurrentDirectoryA },
    { "kernel32.dll", "GetCurrentDirectoryW", 0U, 2U, k32x_GetCurrentDirectoryW },
    { "kernel32.dll", "SetCurrentDirectoryA", 0U, 1U, k32x_SetCurrentDirectoryA },
    { "kernel32.dll", "SetCurrentDirectoryW", 0U, 1U, k32x_SetCurrentDirectoryW },
    { "kernel32.dll", "SetErrorMode", 0U, 1U, k32x_SetErrorMode },
    { "kernel32.dll", "GetModuleHandleW", 0U, 1U, k32x_GetModuleHandleW },
    { "kernel32.dll", "GetFileType", 0U, 1U, k32x_GetFileType },
    { "kernel32.dll", "GetConsoleMode", 0U, 2U, k32x_GetConsoleMode },
    { "kernel32.dll", "SetConsoleMode", 0U, 2U, k32x_SetConsoleMode },
    { "kernel32.dll", "WriteConsoleA", 0U, 5U, k32x_WriteConsoleA },
    { "kernel32.dll", "WriteConsoleW", 0U, 5U, k32x_WriteConsoleW },
    { "kernel32.dll", "ReadConsoleA", 0U, 5U, k32x_ReadConsoleA },
    { "kernel32.dll", "ReadConsoleW", 0U, 5U, k32x_ReadConsoleW },
    { "kernel32.dll", "VirtualProtect", 0U, 4U, k32x_VirtualProtect },
    { "kernel32.dll", "VirtualQuery", 0U, 3U, k32x_VirtualQuery },
    { "kernel32.dll", "AddAtomA", 0U, 1U, k32x_AddAtomA },
    { "kernel32.dll", "AddAtomW", 0U, 1U, k32x_AddAtomW },
    { "kernel32.dll", "DeleteAtom", 0U, 1U, k32x_DeleteAtom },
    { "kernel32.dll", "FindAtomA", 0U, 1U, k32x_FindAtomA },
    { "kernel32.dll", "FindAtomW", 0U, 1U, k32x_FindAtomW },
    { "kernel32.dll", "GetAtomNameA", 0U, 3U, k32x_GetAtomNameA },
    { "kernel32.dll", "GetAtomNameW", 0U, 3U, k32x_GetAtomNameW },
    { "kernel32.dll", "GlobalAddAtomA", 0U, 1U, k32x_GlobalAddAtomA },
    { "kernel32.dll", "GlobalAddAtomW", 0U, 1U, k32x_GlobalAddAtomW },
    { "kernel32.dll", "GlobalDeleteAtom", 0U, 1U, k32x_GlobalDeleteAtom },
    { "kernel32.dll", "GlobalFindAtomA", 0U, 1U, k32x_GlobalFindAtomA },
    { "kernel32.dll", "GlobalFindAtomW", 0U, 1U, k32x_GlobalFindAtomW },
    { "kernel32.dll", "GlobalGetAtomNameA", 0U, 3U, k32x_GlobalGetAtomNameA },
    { "kernel32.dll", "GlobalGetAtomNameW", 0U, 3U, k32x_GlobalGetAtomNameW },
    { "kernel32.dll", "lstrlenA", 0U, 1U, k32x_lstrlenA },
    { "kernel32.dll", "lstrlenW", 0U, 1U, k32x_lstrlenW },
    { "kernel32.dll", "lstrcpyA", 0U, 2U, k32x_lstrcpyA },
    { "kernel32.dll", "lstrcpyW", 0U, 2U, k32x_lstrcpyW },
    { "kernel32.dll", "lstrcpynA", 0U, 3U, k32x_lstrcpynA },
    { "kernel32.dll", "lstrcpynW", 0U, 3U, k32x_lstrcpynW },
    { "kernel32.dll", "lstrcatA", 0U, 2U, k32x_lstrcatA },
    { "kernel32.dll", "lstrcatW", 0U, 2U, k32x_lstrcatW },
    { "kernel32.dll", "lstrcmpA", 0U, 2U, k32x_lstrcmpA },
    { "kernel32.dll", "lstrcmpW", 0U, 2U, k32x_lstrcmpW },
    { "kernel32.dll", "lstrcmpiA", 0U, 2U, k32x_lstrcmpiA },
    { "kernel32.dll", "lstrcmpiW", 0U, 2U, k32x_lstrcmpiW }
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
    g_console_in_mode = K32X_DEFAULT_CONSOLE_MODE;
    g_console_out_mode = K32X_DEFAULT_CONSOLE_MODE;
    g_error_mode = 0U;
    g_unhandled_filter = 0ULL;
    memset(g_global_blocks, 0, sizeof(g_global_blocks));
    g_pointer_cookie = 0ULL;
    memset(g_local_atoms, 0, sizeof(g_local_atoms));
    memset(g_global_atoms, 0, sizeof(g_global_atoms));
    memset(g_finds, 0, sizeof(g_finds));
    for (size_t i = 0U; i < K32X_MODULE_COUNT; ++i) {
        g_modules[i].load_count = 0U;
        g_modules[i].import_ref = 0U;
    }
    memset(g_cwd, 0, sizeof(g_cwd));
    memset(g_drive_cwd, 0, sizeof(g_drive_cwd));
    k32x_cwd_ensure_init();
    k32x_build_environment();
}

static win32_export_entry_t g_merged_exports[192];
static size_t g_merged_count;

const win32_export_entry_t *win32_kernel32_all_exports(size_t *out_count)
{
    if (g_merged_count == 0U) {
        size_t base_count = 0U;
        size_t extra_count = 0U;
        const win32_export_entry_t *base = win32_kernel32_exports(&base_count);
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
