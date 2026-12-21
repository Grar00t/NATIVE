/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"

#define MSV_MAX_ATEXIT   64U
#define MSV_MAX_ARGV     16U
#define MSV_CMDLINE_CAP  512U
#define MSV_IOB_SIZE     48U
#define MSV_IOB_FD_OFF   28U
#define MSV_FMT_BUF_CAP  1024U
#define MSV_MAX_SIGS     8U
#define MSV_STDIN_CAP    1152U   /* one console line, with room for CR LF */

typedef struct {
    uint8_t bytes[MSV_IOB_SIZE];
} msv_file_t;

_Static_assert(sizeof(msv_file_t) == 48U, "MinGW-w64 sizeof(FILE)");

typedef struct {
    int32_t  sig;
    uint64_t handler;
} msv_sig_slot_t;

/* Exported data variables (returned directly into IAT, never via code thunk). */
static char   *g_empty_env[1] = { NULL };
static char  **g_initenv = g_empty_env;
static int32_t g_commode = 0;
static int32_t g_fmode = 0;
static char   *g_acmdln;

/* Runtime state reset per guest execution. */
static msv_file_t     g_iob[3];
static int32_t        g_app_type = 0;
static uint64_t       g_matherr_fn = 0ULL;
static uint64_t       g_atexit_fns[MSV_MAX_ATEXIT];
static uint32_t       g_atexit_count = 0U;
static char           g_cmdline_buf[MSV_CMDLINE_CAP];
static char          *g_argv[MSV_MAX_ARGV];
static msv_sig_slot_t g_sigs[MSV_MAX_SIGS];

/* stdin: the console, read a line at a time and presented as the C library
 * does in text mode (CR LF reads as LF). */
static uint8_t        g_stdin_buf[MSV_STDIN_CAP];
static size_t         g_stdin_len;
static size_t         g_stdin_pos;
static int            g_stdin_eof;
static int            g_stdin_err;
static int32_t        g_stdin_pushback = -1;

typedef struct {
    char *decimal_point;
    char *thousands_sep;
    char *grouping;
    char *int_curr_symbol;
    char *currency_symbol;
    char *mon_decimal_point;
    char *mon_thousands_sep;
    char *mon_grouping;
    char *positive_sign;
    char *negative_sign;
    char int_frac_digits;
    char frac_digits;
    char p_cs_precedes;
    char p_sep_by_space;
    char n_cs_precedes;
    char n_sep_by_space;
    char p_sign_posn;
    char n_sign_posn;
    uint16_t *w_decimal_point;
    uint16_t *w_thousands_sep;
    uint16_t *w_int_curr_symbol;
    uint16_t *w_currency_symbol;
    uint16_t *w_mon_decimal_point;
    uint16_t *w_mon_thousands_sep;
    uint16_t *w_positive_sign;
    uint16_t *w_negative_sign;
} msv_lconv_t;

static char g_lconv_decimal_point[] = ".";
static char g_lconv_empty[] = "";
static uint16_t g_lconv_w_decimal_point[] = { (uint16_t)'.', 0U };
static uint16_t g_lconv_w_empty[] = { 0U };
static msv_lconv_t g_lconv = {
    g_lconv_decimal_point,
    g_lconv_empty, g_lconv_empty, g_lconv_empty, g_lconv_empty, g_lconv_empty,
    g_lconv_empty, g_lconv_empty, g_lconv_empty, g_lconv_empty,
    127, 127, 127, 127, 127, 127, 127, 127,
    g_lconv_w_decimal_point,
    g_lconv_w_empty, g_lconv_w_empty, g_lconv_w_empty, g_lconv_w_empty,
    g_lconv_w_empty, g_lconv_w_empty, g_lconv_w_empty
};
static uint32_t g_lc_codepage = 1252U;
static int32_t g_mb_cur_max = 1;
static int32_t g_errno_value = 0;
static char g_strerror_buf[64];

#define MSV_VFS_FILES   8U
#define MSV_VFS_NAME_CAP 128U
#define MSV_VFS_DATA_CAP 65536U
#define MSV_MAX_OPEN    8U
#define MSV_ALLOC_MAGIC 0x4E495941485F4D41ULL

typedef struct {
    char     name[MSV_VFS_NAME_CAP];
    uint8_t  data[MSV_VFS_DATA_CAP];
    size_t   size;
    int      used;
} msv_vfile_t;

typedef struct {
    msv_file_t file;
    int        vfile;
    size_t     pos;
    int        readable;
    int        writable;
    int        append;
    int        eof;
    int        err;
    int32_t    pushback;
    int        open;
} msv_open_t;

/* In-memory VFS: guest writes never touch the host filesystem. Reads fall
 * through to the platform file_read hook on a VFS miss. Cleared on reset. */
static msv_vfile_t g_vfiles[MSV_VFS_FILES];
static msv_open_t  g_open_files[MSV_MAX_OPEN];
static uint64_t    g_clock_ms;
static char       *g_strtok_next;
static uint32_t    g_rand_seed = 1U;
static char        g_env_path_value[64];
static char        g_env_root_value[64];

static int msv_file_write_byte(uint64_t stream, unsigned char ch);

static void msv_reset_files_env(void)
{
    memset(g_vfiles, 0, sizeof(g_vfiles));
    memset(g_open_files, 0, sizeof(g_open_files));
    g_clock_ms = 0ULL;
    g_strtok_next = NULL;
    g_rand_seed = 1U;
    w32_strlcpy(g_env_path_value, "C:\\Windows\\System32", sizeof(g_env_path_value));
    w32_strlcpy(g_env_root_value, "C:\\Windows", sizeof(g_env_root_value));
}

static void msv_reset_locale_state(void)
{
    g_errno_value = 0;
    g_lc_codepage = 1252U;
    g_mb_cur_max = 1;
    memset(g_strerror_buf, 0, sizeof(g_strerror_buf));
    g_lconv.decimal_point = g_lconv_decimal_point;
    g_lconv.thousands_sep = g_lconv_empty;
    g_lconv.grouping = g_lconv_empty;
    g_lconv.int_curr_symbol = g_lconv_empty;
    g_lconv.currency_symbol = g_lconv_empty;
    g_lconv.mon_decimal_point = g_lconv_empty;
    g_lconv.mon_thousands_sep = g_lconv_empty;
    g_lconv.mon_grouping = g_lconv_empty;
    g_lconv.positive_sign = g_lconv_empty;
    g_lconv.negative_sign = g_lconv_empty;
    g_lconv.int_frac_digits = 127;
    g_lconv.frac_digits = 127;
    g_lconv.p_cs_precedes = 127;
    g_lconv.p_sep_by_space = 127;
    g_lconv.n_cs_precedes = 127;
    g_lconv.n_sep_by_space = 127;
    g_lconv.p_sign_posn = 127;
    g_lconv.n_sign_posn = 127;
    g_lconv.w_decimal_point = g_lconv_w_decimal_point;
    g_lconv.w_thousands_sep = g_lconv_w_empty;
    g_lconv.w_int_curr_symbol = g_lconv_w_empty;
    g_lconv.w_currency_symbol = g_lconv_w_empty;
    g_lconv.w_mon_decimal_point = g_lconv_w_empty;
    g_lconv.w_mon_thousands_sep = g_lconv_w_empty;
    g_lconv.w_positive_sign = g_lconv_w_empty;
    g_lconv.w_negative_sign = g_lconv_w_empty;
}

static uint64_t msv_rd_u64(const uint8_t *p)
{
    uint64_t v = 0ULL;
    for (uint32_t i = 0U; i < 8U; ++i) {
        v |= ((uint64_t)p[i]) << (i * 8U);
    }
    return v;
}

static void msv_wr_i32(uint8_t *p, int32_t v)
{
    const uint32_t u = (uint32_t)v;
    p[0] = (uint8_t)(u & 0xFFU);
    p[1] = (uint8_t)((u >> 8U) & 0xFFU);
    p[2] = (uint8_t)((u >> 16U) & 0xFFU);
    p[3] = (uint8_t)((u >> 24U) & 0xFFU);
}

static int32_t msv_rd_i32(const uint8_t *p)
{
    const uint32_t u = ((uint32_t)p[0]) |
                       ((uint32_t)p[1] << 8U) |
                       ((uint32_t)p[2] << 16U) |
                       ((uint32_t)p[3] << 24U);
    return (int32_t)u;
}

void win32_msvcrt_reset(win32_runtime_t *rt)
{
    (void)rt;
    msv_reset_locale_state();
    msv_reset_files_env();
    g_initenv = g_empty_env;
    g_commode = 0;
    g_fmode = 0;
    g_app_type = 0;
    g_matherr_fn = 0ULL;
    g_atexit_count = 0U;
    memset(g_atexit_fns, 0, sizeof(g_atexit_fns));
    memset(g_cmdline_buf, 0, sizeof(g_cmdline_buf));
    memset(g_argv, 0, sizeof(g_argv));
    memset(g_sigs, 0, sizeof(g_sigs));
    memset(g_iob, 0, sizeof(g_iob));
    for (int32_t fd = 0; fd < 3; ++fd) {
        msv_wr_i32(g_iob[fd].bytes + MSV_IOB_FD_OFF, fd);
    }
    g_stdin_len = 0U;
    g_stdin_pos = 0U;
    g_stdin_eof = 0;
    g_stdin_err = 0;
    g_stdin_pushback = -1;
}

void *win32_msvcrt_lookup_data(const char *dll_name, const char *func_name)
{
    if (dll_name == NULL || func_name == NULL) {
        return NULL;
    }
    if (!w32_strieq(dll_name, "msvcrt.dll")) {
        return NULL;
    }
    if (w32_streq(func_name, "__initenv")) {
        return (void *)&g_initenv;
    }
    if (w32_streq(func_name, "_commode")) {
        return (void *)&g_commode;
    }
    if (w32_streq(func_name, "_fmode")) {
        return (void *)&g_fmode;
    }
    if (w32_streq(func_name, "_acmdln")) {
        /* The guest reads this pointer, so it points at the command line the
         * runtime was started with (an empty string when there is none). */
        static char empty_cmdline[1] = { '\0' };
        win32_runtime_t *rt = win32_runtime_active();
        g_acmdln = (rt != NULL && rt->cmdline_ptr != NULL) ? (char *)(uintptr_t)rt->cmdline_ptr : empty_cmdline;
        return (void *)&g_acmdln;
    }
    return NULL;
}

static int32_t msv_stream_fd(uint64_t fp)
{
    const uintptr_t p = (uintptr_t)fp;
    const uintptr_t base = (uintptr_t)&g_iob[0];
    if (p == base || p == base + MSV_IOB_SIZE || p == base + (2U * MSV_IOB_SIZE)) {
        return msv_rd_i32((const uint8_t *)p + MSV_IOB_FD_OFF);
    }
    return -1;
}

static int msv_is_stdin(uint64_t stream)
{
    return msv_stream_fd(stream) == 0;
}

/* The next byte of stdin, or -1 at end of input (end flag set) or when the
 * platform has no console input (error flag set, errno EIO). A pushed-back
 * byte comes first. */
static int32_t msv_stdin_byte(void)
{
    if (g_stdin_pushback >= 0) {
        const int32_t c = g_stdin_pushback;
        g_stdin_pushback = -1;
        return c;
    }
    while (g_stdin_pos >= g_stdin_len) {
        char line[MSV_STDIN_CAP];
        size_t n = 0U;
        if (g_stdin_eof || g_stdin_err) {
            return -1;
        }
        const uint32_t err = win32_console_read_line(win32_runtime_active(), line, sizeof(line), &n);
        if (err != WIN32_ERROR_SUCCESS) {
            g_stdin_err = 1;
            g_errno_value = 5;
            return -1;
        }
        if (n == 0U) {
            g_stdin_eof = 1;
            return -1;
        }
        g_stdin_len = 0U;
        g_stdin_pos = 0U;
        for (size_t i = 0U; i < n; ++i) {
            if (line[i] == '\r' && i + 1U < n && line[i + 1U] == '\n') {
                continue;
            }
            g_stdin_buf[g_stdin_len++] = (uint8_t)line[i];
        }
    }
    return (int32_t)g_stdin_buf[g_stdin_pos++];
}

static void msv_run_atexit(void)
{
    while (g_atexit_count > 0U) {
        const uint64_t fn = g_atexit_fns[--g_atexit_count];
        g_atexit_fns[g_atexit_count] = 0ULL;
        if (fn != 0ULL) {
            (void)win32_call_guest((const void *)(uintptr_t)fn, 0ULL, 0ULL, 0ULL, 0ULL);
        }
    }
}

static size_t msv_emit_char(char *buf, size_t pos, size_t cap, char c)
{
    if (pos + 1U < cap) {
        buf[pos] = c;
    }
    return pos + 1U;
}

static size_t msv_emit_str(char *buf, size_t pos, size_t cap, const char *s)
{
    const char *p = (s != NULL) ? s : "(null)";
    while (*p != '\0') {
        pos = msv_emit_char(buf, pos, cap, *p++);
    }
    return pos;
}

static size_t msv_emit_u64(char *buf, size_t pos, size_t cap, uint64_t v,
                           uint32_t base, int upper)
{
    static const char lo[] = "0123456789abcdef";
    static const char hi[] = "0123456789ABCDEF";
    const char *digits = upper ? hi : lo;
    char tmp[32];
    size_t n = 0U;

    if (v == 0ULL) {
        return msv_emit_char(buf, pos, cap, '0');
    }
    while (v != 0ULL && n < sizeof(tmp)) {
        tmp[n++] = digits[v % (uint64_t)base];
        v /= (uint64_t)base;
    }
    while (n > 0U) {
        pos = msv_emit_char(buf, pos, cap, tmp[--n]);
    }
    return pos;
}

static void msv_console_write(win32_runtime_t *rt, int is_stderr,
                              const char *data, size_t len)
{
    if (rt != NULL && rt->hooks != NULL && rt->hooks->console_write != NULL) {
        rt->hooks->console_write(rt->hooks->ctx, is_stderr, data, len);
    } else {
        w32_log(rt, data);
    }
}

static int32_t msv_format_win64(win32_runtime_t *rt, uint64_t stream,
                                const char *fmt, const uint8_t *ap,
                                const uint64_t *arr, size_t arr_count)
{
    const int32_t fd = msv_stream_fd(stream);
    if (fmt == NULL || (fd != 1 && fd != 2)) {
        return -1;
    }

    char buf[MSV_FMT_BUF_CAP];
    size_t pos = 0U;
    size_t idx = 0U;

    for (const char *p = fmt; *p != '\0'; ++p) {
        if (*p != '%') {
            pos = msv_emit_char(buf, pos, sizeof(buf), *p);
            continue;
        }
        ++p;
        while (*p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0') {
            ++p;
        }
        while (*p >= '0' && *p <= '9') {
            ++p;
        }
        if (*p == '.') {
            ++p;
            while (*p >= '0' && *p <= '9') {
                ++p;
            }
        }
        int is_64 = 0;
        if (*p == 'l') {
            ++p;
            if (*p == 'l') {
                is_64 = 1;
                ++p;
            }
        } else if (*p == 'z' || *p == 't') {
            is_64 = 1;
            ++p;
        } else if (*p == 'h') {
            ++p;
            if (*p == 'h') {
                ++p;
            }
        } else if (p[0] == 'I' && p[1] == '6' && p[2] == '4') {
            is_64 = 1;
            p += 3;
        }
        if (*p == '\0') {
            break;
        }
        if (*p == '%') {
            pos = msv_emit_char(buf, pos, sizeof(buf), '%');
            continue;
        }

        uint64_t val = 0ULL;
        if (ap != NULL) {
            val = msv_rd_u64(ap);
            ap += 8U;
        } else if (arr != NULL && idx < arr_count) {
            val = arr[idx++];
        }

        switch (*p) {
        case 'c':
            pos = msv_emit_char(buf, pos, sizeof(buf), (char)(val & 0xFFULL));
            break;
        case 's':
            pos = msv_emit_str(buf, pos, sizeof(buf), (const char *)(uintptr_t)val);
            break;
        case 'd':
        case 'i': {
            const int64_t sv = is_64 ? (int64_t)val : (int64_t)(int32_t)val;
            if (sv < 0) {
                pos = msv_emit_char(buf, pos, sizeof(buf), '-');
                pos = msv_emit_u64(buf, pos, sizeof(buf),
                                   (uint64_t)(-(sv + 1)) + 1ULL, 10U, 0);
            } else {
                pos = msv_emit_u64(buf, pos, sizeof(buf), (uint64_t)sv, 10U, 0);
            }
            break;
        }
        case 'u':
            pos = msv_emit_u64(buf, pos, sizeof(buf),
                               is_64 ? val : (uint64_t)(uint32_t)val, 10U, 0);
            break;
        case 'x':
        case 'X':
            pos = msv_emit_u64(buf, pos, sizeof(buf),
                               is_64 ? val : (uint64_t)(uint32_t)val, 16U,
                               (*p == 'X'));
            break;
        case 'p':
            pos = msv_emit_str(buf, pos, sizeof(buf), "0x");
            pos = msv_emit_u64(buf, pos, sizeof(buf), val, 16U, 0);
            break;
        default:
            pos = msv_emit_char(buf, pos, sizeof(buf), '%');
            pos = msv_emit_char(buf, pos, sizeof(buf), *p);
            break;
        }
    }

    const size_t nterm = (pos < sizeof(buf)) ? pos : (sizeof(buf) - 1U);
    buf[nterm] = '\0';
    msv_console_write(rt, fd == 2, buf, nterm);
    return (int32_t)pos;
}

static uint64_t msv_C_specific_handler(const uint64_t *args)
{
    (void)args;
    return 1ULL; /* ExceptionContinueSearch */
}

static uint64_t msv_getmainargs(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    int32_t *argc_out = (int32_t *)(uintptr_t)args[0];
    char ***argv_out = (char ***)(uintptr_t)args[1];
    char ***envp_out = (char ***)(uintptr_t)args[2];
    (void)args[3];
    (void)args[4];

    int32_t argc = 0;
    const char *src = (rt != NULL && rt->cmdline_ptr != NULL && rt->cmdline_ptr[0] != '\0')
                          ? rt->cmdline_ptr
                          : ((rt != NULL) ? rt->module_name : "app.exe");
    w32_strlcpy(g_cmdline_buf, src, sizeof(g_cmdline_buf));

    char *p = g_cmdline_buf;
    while (*p != '\0' && (uint32_t)argc < (MSV_MAX_ARGV - 1U)) {
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        if (*p == '"') {
            g_argv[argc++] = ++p;
            while (*p != '\0' && *p != '"') {
                ++p;
            }
        } else {
            g_argv[argc++] = p;
            while (*p != '\0' && *p != ' ' && *p != '\t') {
                ++p;
            }
        }
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    if (argc == 0) {
        g_argv[argc++] = "app.exe";
    }
    g_argv[argc] = NULL;

    if (argc_out != NULL) {
        *argc_out = argc;
    }
    if (argv_out != NULL) {
        *argv_out = g_argv;
    }
    if (envp_out != NULL) {
        *envp_out = g_empty_env;
    }
    g_initenv = g_empty_env;
    return 0ULL;
}

static uint64_t msv_iob_func(const uint64_t *args)
{
    (void)args;
    return (uint64_t)(uintptr_t)&g_iob[0];
}

static uint64_t msv_set_app_type(const uint64_t *args)
{
    g_app_type = (int32_t)args[0];
    return 0ULL;
}

static uint64_t msv_setusermatherr(const uint64_t *args)
{
    g_matherr_fn = args[0];
    return 0ULL;
}

static uint64_t msv_amsg_exit(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t code = (uint32_t)args[0];
    char line[64];
    size_t pos = 0U;
    pos = w32_fmt_str(line, pos, sizeof(line), "MSVCRT_AMSG_EXIT code=");
    pos = w32_fmt_u64(line, pos, sizeof(line), (uint64_t)code);
    (void)w32_fmt_str(line, pos, sizeof(line), "\n");
    w32_log(rt, line);
    if (rt != NULL) {
        rt->exited = 1;
        rt->exit_code = code;
    }
    win32_guest_exit(code);
}

static uint64_t msv_cexit(const uint64_t *args)
{
    (void)args;
    msv_run_atexit();
    return 0ULL;
}

static uint64_t msv_initterm(const uint64_t *args)
{
    uint64_t cur = args[0];
    const uint64_t end = args[1];
    while (cur < end && cur != 0ULL) {
        const uint64_t fn = msv_rd_u64((const uint8_t *)(uintptr_t)cur);
        cur += 8U;
        if (fn != 0ULL) {
            (void)win32_call_guest((const void *)(uintptr_t)fn, 0ULL, 0ULL, 0ULL, 0ULL);
        }
    }
    return 0ULL;
}

static uint64_t msv_abort(const uint64_t *args)
{
    (void)args;
    win32_runtime_t *rt = win32_runtime_active();
    w32_log(rt, "MSVCRT_ABORT\n");
    if (rt != NULL) {
        rt->exited = 1;
        rt->exit_code = 3U;
    }
    win32_guest_exit(3U);
}

static uint64_t msv_atexit(const uint64_t *args)
{
    if (args[0] == 0ULL || g_atexit_count >= MSV_MAX_ATEXIT) {
        return (uint64_t)(int64_t)-1;
    }
    g_atexit_fns[g_atexit_count++] = args[0];
    return 0ULL;
}

static void msv_wr_u64(uint8_t *p, uint64_t v)
{
    for (uint32_t i = 0U; i < 8U; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xFFULL);
    }
}

/* 16-byte header (magic, requested size) before every malloc block so
 * realloc knows the old size. Bump pool: free only invalidates the magic. */
static uint64_t msv_malloc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *ptr = NULL;
    if (rt == NULL || rt->pool == NULL) {
        return 0ULL;
    }
    const size_t sz = (args[0] != 0ULL) ? (size_t)args[0] : 16U;
    if (sz > ((size_t)-1) - 16U ||
        mem_pool_alloc_zero(rt->pool, sz + 16U, 16U, &ptr) != ERR_OK) {
        g_errno_value = 12;
        return 0ULL;
    }
    msv_wr_u64((uint8_t *)ptr, MSV_ALLOC_MAGIC);
    msv_wr_u64((uint8_t *)ptr + 8, (uint64_t)sz);
    return (uint64_t)(uintptr_t)((uint8_t *)ptr + 16);
}

static uint64_t msv_calloc(const uint64_t *args)
{
    const size_t count = (size_t)args[0];
    const size_t elem = (size_t)args[1];
    if (count != 0U && elem > ((size_t)-1) / count) {
        return 0ULL;
    }
    const uint64_t total[1] = { (uint64_t)(count * elem) };
    return msv_malloc(total);
}

static uint64_t msv_free(const uint64_t *args)
{
    uint8_t *p = (uint8_t *)(uintptr_t)args[0];
    if (p != NULL && msv_rd_u64(p - 16) == MSV_ALLOC_MAGIC) {
        msv_wr_u64(p - 16, 0ULL);
    }
    return 0ULL;
}

/* The code page in use is single-byte (Latin-1), so no byte leads a
 * double-byte character. */
static uint64_t msv_ismbblead(const uint64_t *args)
{
    (void)args;
    return 0ULL;
}

static uint64_t msv_exit(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t code = (uint32_t)args[0];
    msv_run_atexit();
    if (rt != NULL) {
        rt->exited = 1;
        rt->exit_code = code;
    }
    win32_guest_exit(code);
}

static uint64_t msv_fprintf(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const size_t va_n = (WIN32_MAX_TRAMP_ARGS > 2U) ? (WIN32_MAX_TRAMP_ARGS - 2U) : 0U;
    return (uint64_t)(int64_t)msv_format_win64(
        rt, args[0], (const char *)(uintptr_t)args[1], NULL, &args[2], va_n);
}

static uint64_t msv_vfprintf(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    return (uint64_t)(int64_t)msv_format_win64(
        rt, args[0], (const char *)(uintptr_t)args[1],
        (const uint8_t *)(uintptr_t)args[2], NULL, 0U);
}

static uint64_t msv_memcpy(const uint64_t *args)
{
    uint8_t *dst = (uint8_t *)(uintptr_t)args[0];
    const uint8_t *src = (const uint8_t *)(uintptr_t)args[1];
    const size_t n = (size_t)args[2];
    if (dst != NULL && src != NULL) {
        for (size_t i = 0U; i < n; ++i) {
            dst[i] = src[i];
        }
    }
    return args[0];
}

static uint64_t msv_memset(const uint64_t *args)
{
    uint8_t *dst = (uint8_t *)(uintptr_t)args[0];
    const uint8_t v = (uint8_t)(args[1] & 0xFFULL);
    const size_t n = (size_t)args[2];
    if (dst == NULL) {
        if (n != 0U) {
            g_errno_value = 22;
        }
        return 0ULL;
    }
    for (size_t i = 0U; i < n; ++i) {
        dst[i] = v;
    }
    return args[0];
}

static uint64_t msv_puts(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const char *s = (const char *)(uintptr_t)args[0];
    if (s == NULL) {
        return (uint64_t)(int64_t)-1;
    }
    msv_console_write(rt, 0, s, w32_strlen(s));
    msv_console_write(rt, 0, "\n", 1U);
    return (uint64_t)(w32_strlen(s) + 1U);
}

static uint64_t msv_signal(const uint64_t *args)
{
    const int32_t sig = (int32_t)args[0];
    const uint64_t fn = args[1];
    for (uint32_t i = 0U; i < MSV_MAX_SIGS; ++i) {
        if (g_sigs[i].sig == sig) {
            const uint64_t prev = g_sigs[i].handler;
            g_sigs[i].handler = fn;
            return prev;
        }
    }
    for (uint32_t i = 0U; i < MSV_MAX_SIGS; ++i) {
        if (g_sigs[i].sig == 0) {
            g_sigs[i].sig = sig;
            g_sigs[i].handler = fn;
            return 0ULL;
        }
    }
    return (uint64_t)(int64_t)-1;
}

static uint64_t msv_strlen(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    return (s != NULL) ? (uint64_t)w32_strlen(s) : 0ULL;
}

static uint64_t msv_strncmp(const uint64_t *args)
{
    const uint8_t *a = (const uint8_t *)(uintptr_t)args[0];
    const uint8_t *b = (const uint8_t *)(uintptr_t)args[1];
    const size_t n = (size_t)args[2];
    if (a == NULL || b == NULL) {
        return 0ULL;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (a[i] != b[i]) {
            return (uint64_t)(int64_t)((int32_t)a[i] - (int32_t)b[i]);
        }
        if (a[i] == '\0') {
            return 0ULL;
        }
    }
    return 0ULL;
}

static uint64_t msv_lc_codepage_func(const uint64_t *args)
{
    (void)args;
    return (uint64_t)(uintptr_t)&g_lc_codepage;
}

static uint64_t msv_mb_cur_max_func(const uint64_t *args)
{
    (void)args;
    return (uint64_t)(uintptr_t)&g_mb_cur_max;
}

static uint64_t msv_errno(const uint64_t *args)
{
    (void)args;
    return (uint64_t)(uintptr_t)&g_errno_value;
}

static uint64_t msv_lock(const uint64_t *args)
{
    /* Single-threaded guest execution only. This must become real
     * per-id locking when guest threads exist; no thread safety is claimed. */
    (void)args;
    return 0ULL;
}

static uint64_t msv_unlock(const uint64_t *args)
{
    /* Pair of msv_lock: single-threaded only, not thread-safe. */
    (void)args;
    return 0ULL;
}

static uint64_t msv_fputc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const int32_t fd = msv_stream_fd(args[1]);
    const unsigned char ch = (unsigned char)(args[0] & 0xFFULL);
    if (fd != 1 && fd != 2 && fd != -1) {
        g_errno_value = 9;
        return (uint64_t)(int64_t)-1;
    }
    const int file_rc = msv_file_write_byte(args[1], ch);
    if (file_rc > 0) {
        return (uint64_t)ch;
    }
    if (file_rc < 0) {
        return (uint64_t)(int64_t)-1;
    }
    if (fd != 1 && fd != 2) {
        g_errno_value = 9;
        return (uint64_t)(int64_t)-1;
    }
    msv_console_write(rt, fd == 2, (const char *)&ch, 1U);
    return (uint64_t)ch;
}

static uint64_t msv_localeconv(const uint64_t *args)
{
    (void)args;
    return (uint64_t)(uintptr_t)&g_lconv;
}

static uint64_t msv_strerror(const uint64_t *args)
{
    const char *msg;
    switch ((int32_t)args[0]) {
    case 0:  msg = "No error"; break;
    case 1:  msg = "Operation not permitted"; break;
    case 2:  msg = "No such file or directory"; break;
    case 9:  msg = "Bad file descriptor"; break;
    case 12: msg = "Cannot allocate memory"; break;
    case 22: msg = "Invalid argument"; break;
    default: msg = "Unknown error"; break;
    }
    w32_strlcpy(g_strerror_buf, msg, sizeof(g_strerror_buf));
    return (uint64_t)(uintptr_t)g_strerror_buf;
}

static uint64_t msv_wcslen(const uint64_t *args)
{
    const uint16_t *s = (const uint16_t *)(uintptr_t)args[0];
    size_t n = 0U;
    if (s == NULL) {
        return 0ULL;
    }
    while (s[n] != 0U) {
        ++n;
    }
    return (uint64_t)n;
}

static uint64_t msv_strcmp(const uint64_t *args)
{
    const uint8_t *a = (const uint8_t *)(uintptr_t)args[0];
    const uint8_t *b = (const uint8_t *)(uintptr_t)args[1];
    if (a == NULL || b == NULL) {
        return 0ULL;
    }
    for (;;) {
        const uint8_t x = *a++;
        const uint8_t y = *b++;
        if (x != y) {
            return (uint64_t)(int64_t)((int32_t)x - (int32_t)y);
        }
        if (x == 0U) {
            return 0ULL;
        }
    }
}

static uint64_t msv_memcmp(const uint64_t *args)
{
    const uint8_t *a = (const uint8_t *)(uintptr_t)args[0];
    const uint8_t *b = (const uint8_t *)(uintptr_t)args[1];
    const size_t n = (size_t)args[2];
    if (a == NULL || b == NULL) {
        return 0ULL;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (a[i] != b[i]) {
            return (uint64_t)(int64_t)((int32_t)a[i] - (int32_t)b[i]);
        }
    }
    return 0ULL;
}

static uint64_t msv_strchr(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    const unsigned char c = (unsigned char)(args[1] & 0xFFULL);
    if (s == NULL) {
        return 0ULL;
    }
    for (size_t i = 0U;; ++i) {
        if ((unsigned char)s[i] == c) {
            return (uint64_t)(uintptr_t)(s + i);
        }
        if (s[i] == '\0') {
            return 0ULL;
        }
    }
}

static uint64_t msv_strstr(const uint64_t *args)
{
    const char *h = (const char *)(uintptr_t)args[0];
    const char *n = (const char *)(uintptr_t)args[1];
    if (h == NULL || n == NULL) {
        return 0ULL;
    }
    if (n[0] == '\0') {
        return args[0];
    }
    for (size_t i = 0U; h[i] != '\0'; ++i) {
        size_t j = 0U;
        while (n[j] != '\0' && h[i + j] == n[j]) {
            ++j;
        }
        if (n[j] == '\0') {
            return (uint64_t)(uintptr_t)(h + i);
        }
    }
    return 0ULL;
}

static int msv_in_delim(char c, const char *delim)
{
    for (size_t i = 0U; delim[i] != '\0'; ++i) {
        if (delim[i] == c) {
            return 1;
        }
    }
    return 0;
}

/* Single-threaded strtok: state cleared on reset so it cannot leak
 * a guest pointer into the next run. */
static uint64_t msv_strtok(const uint64_t *args)
{
    char *s = (char *)(uintptr_t)args[0];
    const char *delim = (const char *)(uintptr_t)args[1];
    if (delim == NULL) {
        g_errno_value = 22;
        return 0ULL;
    }
    if (s == NULL) {
        s = g_strtok_next;
    }
    if (s == NULL) {
        return 0ULL;
    }
    while (*s != '\0' && msv_in_delim(*s, delim)) {
        ++s;
    }
    if (*s == '\0') {
        g_strtok_next = NULL;
        return 0ULL;
    }
    char *tok = s;
    while (*s != '\0' && !msv_in_delim(*s, delim)) {
        ++s;
    }
    if (*s != '\0') {
        *s = '\0';
        g_strtok_next = s + 1;
    } else {
        g_strtok_next = NULL;
    }
    return (uint64_t)(uintptr_t)tok;
}

static uint64_t msv_strrchr(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    const unsigned char c = (unsigned char)(args[1] & 0xFFULL);
    if (s == NULL) {
        return 0ULL;
    }
    const char *last = NULL;
    for (size_t i = 0U;; ++i) {
        if ((unsigned char)s[i] == c) {
            last = s + i;
        }
        if (s[i] == '\0') {
            break;
        }
    }
    return (uint64_t)(uintptr_t)last;
}

static uint64_t msv_strspn(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    const char *accept = (const char *)(uintptr_t)args[1];
    if (s == NULL || accept == NULL) {
        return 0ULL;
    }
    size_t i = 0U;
    while (s[i] != '\0' && msv_in_delim(s[i], accept)) {
        ++i;
    }
    return (uint64_t)i;
}

static uint64_t msv_strcspn(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    const char *reject = (const char *)(uintptr_t)args[1];
    if (s == NULL || reject == NULL) {
        return 0ULL;
    }
    size_t i = 0U;
    while (s[i] != '\0' && !msv_in_delim(s[i], reject)) {
        ++i;
    }
    return (uint64_t)i;
}

static uint64_t msv_strpbrk(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    const char *accept = (const char *)(uintptr_t)args[1];
    if (s == NULL || accept == NULL) {
        return 0ULL;
    }
    for (size_t i = 0U; s[i] != '\0'; ++i) {
        if (msv_in_delim(s[i], accept)) {
            return (uint64_t)(uintptr_t)(s + i);
        }
    }
    return 0ULL;
}

static uint64_t msv_strcpy(const uint64_t *args)
{
    char *dst = (char *)(uintptr_t)args[0];
    const char *src = (const char *)(uintptr_t)args[1];
    if (dst == NULL || src == NULL) {
        return 0ULL;
    }
    size_t i = 0U;
    for (;;) {
        dst[i] = src[i];
        if (src[i] == '\0') {
            break;
        }
        ++i;
    }
    return args[0];
}

static uint64_t msv_strncat(const uint64_t *args)
{
    char *dst = (char *)(uintptr_t)args[0];
    const char *src = (const char *)(uintptr_t)args[1];
    const size_t n = (size_t)args[2];
    if (dst == NULL || src == NULL) {
        return 0ULL;
    }
    size_t len = 0U;
    while (dst[len] != '\0') {
        ++len;
    }
    size_t i = 0U;
    while (i < n && src[i] != '\0') {
        dst[len + i] = src[i];
        ++i;
    }
    dst[len + i] = '\0';
    return args[0];
}

static uint64_t msv_realloc(const uint64_t *args)
{
    uint8_t *p = (uint8_t *)(uintptr_t)args[0];
    const size_t size = (size_t)args[1];
    if (p == NULL) {
        const uint64_t a[1] = { args[1] };
        return msv_malloc(a);
    }
    if (msv_rd_u64(p - 16) != MSV_ALLOC_MAGIC) {
        g_errno_value = 22;
        return 0ULL;
    }
    if (size == 0U) {
        msv_wr_u64(p - 16, 0ULL);
        return 0ULL;
    }
    const size_t old_size = (size_t)msv_rd_u64(p - 8);
    const uint64_t a[1] = { args[1] };
    uint8_t *np = (uint8_t *)(uintptr_t)msv_malloc(a);
    if (np == NULL) {
        return 0ULL; /* old block untouched, errno set by malloc */
    }
    const size_t copy = (old_size < size) ? old_size : size;
    for (size_t i = 0U; i < copy; ++i) {
        np[i] = p[i];
    }
    msv_wr_u64(p - 16, 0ULL);
    return (uint64_t)(uintptr_t)np;
}

static void msv_qsort_swap(uint8_t *a, uint8_t *b, size_t size)
{
    for (size_t i = 0U; i < size; ++i) {
        const uint8_t t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

static void msv_qsort_rec(uint8_t *base, size_t lo, size_t hi, size_t size,
                          uint64_t comp)
{
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        msv_qsort_swap(base + mid * size, base + hi * size, size);
        size_t store = lo;
        for (size_t i = lo; i < hi; ++i) {
            const int32_t c = (int32_t)win32_call_guest(
                (const void *)(uintptr_t)comp,
                (uint64_t)(uintptr_t)(base + i * size),
                (uint64_t)(uintptr_t)(base + hi * size), 0ULL, 0ULL);
            if (c < 0) {
                msv_qsort_swap(base + i * size, base + store * size, size);
                ++store;
            }
        }
        msv_qsort_swap(base + store * size, base + hi * size, size);
        if (store > lo && store - lo < hi - store) {
            msv_qsort_rec(base, lo, store - 1U, size, comp);
            lo = store + 1U;
        } else {
            if (store < hi) {
                msv_qsort_rec(base, store + 1U, hi, size, comp);
            }
            if (store == lo) {
                break;
            }
            hi = store - 1U;
        }
    }
}

static uint64_t msv_qsort(const uint64_t *args)
{
    uint8_t *base = (uint8_t *)(uintptr_t)args[0];
    const size_t nmemb = (size_t)args[1];
    const size_t size = (size_t)args[2];
    if (base == NULL || args[3] == 0ULL || size == 0U || nmemb < 2U) {
        return 0ULL;
    }
    if (nmemb > ((size_t)-1) / size) {
        return 0ULL;
    }
    msv_qsort_rec(base, 0U, nmemb - 1U, size, args[3]);
    return 0ULL;
}

static uint64_t msv_bsearch(const uint64_t *args)
{
    const uint8_t *key = (const uint8_t *)(uintptr_t)args[0];
    uint8_t *base = (uint8_t *)(uintptr_t)args[1];
    const size_t nmemb = (size_t)args[2];
    const size_t size = (size_t)args[3];
    if (key == NULL || base == NULL || args[4] == 0ULL || size == 0U ||
        nmemb == 0U || nmemb > ((size_t)-1) / size) {
        return 0ULL;
    }
    size_t lo = 0U;
    size_t hi = nmemb;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        const int32_t c = (int32_t)win32_call_guest(
            (const void *)(uintptr_t)args[4],
            (uint64_t)(uintptr_t)key,
            (uint64_t)(uintptr_t)(base + mid * size), 0ULL, 0ULL);
        if (c == 0) {
            return (uint64_t)(uintptr_t)(base + mid * size);
        }
        if (c < 0) {
            hi = mid;
        } else {
            lo = mid + 1U;
        }
    }
    return 0ULL;
}

static const char *msv_skip_space_sign(const char *s, int *neg)
{
    *neg = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\v' ||
           *s == '\f' || *s == '\r') {
        ++s;
    }
    if (*s == '-' || *s == '+') {
        *neg = (*s == '-');
        ++s;
    }
    return s;
}

static uint64_t msv_atoi(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    if (s == NULL) {
        return 0ULL;
    }
    int neg = 0;
    s = msv_skip_space_sign(s, &neg);
    int64_t v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        if (v > 2147483648LL) {
            v = 2147483648LL;
        }
        ++s;
    }
    if (neg) {
        v = -v;
    }
    if (v > 2147483647LL) {
        v = 2147483647LL;
    }
    return (uint64_t)(int64_t)(int32_t)v;
}

/* Shared strto* parser. Returns 0 on conversion, 1 on no conversion or
 * invalid base. Magnitude clamped to limit_pos/limit_neg, overflow flag
 * set instead of errno so each wrapper applies its own width. */
static int msv_strto_parse(const char *orig, char **endptr, int base,
                           uint64_t limit_pos, uint64_t limit_neg,
                           int *neg_out, uint64_t *val_out, int *overflow_out)
{
    *neg_out = 0;
    *val_out = 0ULL;
    *overflow_out = 0;
    if (orig == NULL || base == 1 || base < 0 || base > 36) {
        g_errno_value = 22;
        if (endptr != NULL) {
            *endptr = (char *)orig;
        }
        return 1;
    }
    int neg = 0;
    const char *s = msv_skip_space_sign(orig, &neg);
    if ((base == 0 || base == 16) && s[0] == '0' &&
        (s[1] == 'x' || s[1] == 'X') &&
        ((s[2] >= '0' && s[2] <= '9') || (s[2] >= 'a' && s[2] <= 'f') ||
         (s[2] >= 'A' && s[2] <= 'F'))) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = (s[0] == '0') ? 8 : 10;
    }
    const uint64_t limit = neg ? limit_neg : limit_pos;
    uint64_t v = 0ULL;
    int any = 0;
    int overflow = 0;
    for (;;) {
        const char ch = *s;
        int d;
        if (ch >= '0' && ch <= '9') {
            d = ch - '0';
        } else if (ch >= 'a' && ch <= 'z') {
            d = ch - 'a' + 10;
        } else if (ch >= 'A' && ch <= 'Z') {
            d = ch - 'A' + 10;
        } else {
            break;
        }
        if (d >= base) {
            break;
        }
        any = 1;
        if (!overflow) {
            if (v > (limit - (uint64_t)d) / (uint64_t)base) {
                overflow = 1;
                v = limit;
            } else {
                v = v * (uint64_t)base + (uint64_t)d;
            }
        }
        ++s;
    }
    if (!any) {
        if (endptr != NULL) {
            *endptr = (char *)orig;
        }
        return 1;
    }
    if (endptr != NULL) {
        *endptr = (char *)s;
    }
    *neg_out = neg;
    *val_out = v;
    *overflow_out = overflow;
    return 0;
}

/* Windows x64 long is 32-bit: clamp to LONG_MAX/LONG_MIN, errno 34. */
static uint64_t msv_strtol(const uint64_t *args)
{
    int neg = 0;
    int overflow = 0;
    uint64_t v = 0ULL;
    if (msv_strto_parse((const char *)(uintptr_t)args[0],
                        (char **)(uintptr_t)args[1],
                        (int)(int32_t)(args[2] & 0xFFFFFFFFULL),
                        2147483647ULL, 2147483648ULL,
                        &neg, &v, &overflow) != 0) {
        return 0ULL;
    }
    if (overflow) {
        g_errno_value = 34;
    }
    const int64_t r = neg ? -(int64_t)v : (int64_t)v;
    return (uint64_t)(int64_t)(int32_t)r;
}

/* Windows unsigned long is 32-bit. Negation wraps modulo 2^32. */
static uint64_t msv_strtoul(const uint64_t *args)
{
    int neg = 0;
    int overflow = 0;
    uint64_t v = 0ULL;
    if (msv_strto_parse((const char *)(uintptr_t)args[0],
                        (char **)(uintptr_t)args[1],
                        (int)(int32_t)(args[2] & 0xFFFFFFFFULL),
                        4294967295ULL, 4294967295ULL,
                        &neg, &v, &overflow) != 0) {
        return 0ULL;
    }
    if (overflow) {
        g_errno_value = 34;
    }
    const uint32_t r = neg ? (uint32_t)(0U - (uint32_t)v) : (uint32_t)v;
    return (uint64_t)r;
}

static uint64_t msv_strtoi64(const uint64_t *args)
{
    int neg = 0;
    int overflow = 0;
    uint64_t v = 0ULL;
    if (msv_strto_parse((const char *)(uintptr_t)args[0],
                        (char **)(uintptr_t)args[1],
                        (int)(int32_t)(args[2] & 0xFFFFFFFFULL),
                        9223372036854775807ULL, 9223372036854775808ULL,
                        &neg, &v, &overflow) != 0) {
        return 0ULL;
    }
    if (overflow) {
        g_errno_value = 34;
    }
    if (!neg) {
        return v;
    }
    if (v == 9223372036854775808ULL) {
        return (uint64_t)INT64_MIN;
    }
    return (uint64_t)(-(int64_t)v);
}

static uint64_t msv_strtoui64(const uint64_t *args)
{
    int neg = 0;
    int overflow = 0;
    uint64_t v = 0ULL;
    if (msv_strto_parse((const char *)(uintptr_t)args[0],
                        (char **)(uintptr_t)args[1],
                        (int)(int32_t)(args[2] & 0xFFFFFFFFULL),
                        18446744073709551615ULL, 18446744073709551615ULL,
                        &neg, &v, &overflow) != 0) {
        return 0ULL;
    }
    if (overflow) {
        g_errno_value = 34;
    }
    return neg ? (0ULL - v) : v;
}

/* Integer-only decimal to IEEE754 double bits: freestanding build has no FP
 * registers. Fixed-point scaling, not correctly rounded in the last ulp. */
/* Manual 128-bit fixed point: freestanding link has no __udivti3. */
typedef struct {
    uint64_t hi;
    uint64_t lo;
} msv_u128_t;

static void msv_u128_shl1(msv_u128_t *f)
{
    f->hi = (f->hi << 1) | (f->lo >> 63);
    f->lo <<= 1;
}

static void msv_u128_shr4(msv_u128_t *f)
{
    f->lo = (f->lo >> 4) | (f->hi << 60);
    f->hi >>= 4;
}

static void msv_u128_mul10(msv_u128_t *f)
{
    const uint64_t lo0 = f->lo & 0xFFFFFFFFULL;
    const uint64_t lo1 = f->lo >> 32;
    const uint64_t p0 = lo0 * 10ULL;
    const uint64_t p1 = lo1 * 10ULL + (p0 >> 32);
    const uint64_t carry = p1 >> 32;
    const uint64_t hi0 = f->hi & 0xFFFFFFFFULL;
    const uint64_t hi1 = f->hi >> 32;
    const uint64_t q0 = hi0 * 10ULL + carry;
    const uint64_t q1 = hi1 * 10ULL + (q0 >> 32);
    f->lo = (p0 & 0xFFFFFFFFULL) | (p1 << 32);
    f->hi = (q0 & 0xFFFFFFFFULL) | (q1 << 32);
}

static void msv_u128_div10(msv_u128_t *f)
{
    uint64_t limb[4] = { f->hi >> 32, f->hi & 0xFFFFFFFFULL,
                         f->lo >> 32, f->lo & 0xFFFFFFFFULL };
    uint64_t rem = 0ULL;
    for (uint32_t i = 0U; i < 4U; ++i) {
        const uint64_t cur = (rem << 32) | limb[i];
        limb[i] = cur / 10ULL;
        rem = cur % 10ULL;
    }
    f->hi = (limb[0] << 32) | limb[1];
    f->lo = (limb[2] << 32) | limb[3];
}

static uint64_t msv_atof(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    if (s == NULL) {
        return 0ULL;
    }
    int neg = 0;
    s = msv_skip_space_sign(s, &neg);
    const uint64_t sign = neg ? (1ULL << 63) : 0ULL;
    if ((s[0] == 'i' || s[0] == 'I') && (s[1] == 'n' || s[1] == 'N') &&
        (s[2] == 'f' || s[2] == 'F')) {
        return sign | 0x7FF0000000000000ULL;
    }
    if ((s[0] == 'n' || s[0] == 'N') && (s[1] == 'a' || s[1] == 'A') &&
        (s[2] == 'n' || s[2] == 'N')) {
        return 0x7FF8000000000000ULL;
    }
    uint64_t mant = 0ULL;
    int64_t exp10 = 0;
    int any = 0;
    while (*s >= '0' && *s <= '9') {
        any = 1;
        if (mant < 1000000000000000000ULL) {
            mant = mant * 10ULL + (uint64_t)(*s - '0');
        } else {
            ++exp10;
        }
        ++s;
    }
    if (*s == '.') {
        ++s;
        while (*s >= '0' && *s <= '9') {
            any = 1;
            if (mant < 1000000000000000000ULL) {
                mant = mant * 10ULL + (uint64_t)(*s - '0');
                --exp10;
            }
            ++s;
        }
    }
    if (!any || mant == 0ULL) {
        return sign;
    }
    if (*s == 'e' || *s == 'E') {
        ++s;
        int eneg = 0;
        if (*s == '-' || *s == '+') {
            eneg = (*s == '-');
            ++s;
        }
        int64_t e = 0;
        while (*s >= '0' && *s <= '9') {
            e = e * 10 + (*s - '0');
            if (e > 400) {
                e = 400;
            }
            ++s;
        }
        exp10 += eneg ? -e : e;
    }
    msv_u128_t f = { 0ULL, mant };
    int64_t k = 0; /* value = f * 2^k, f normalized to top bit set */
    while ((f.hi >> 63) == 0ULL) {
        msv_u128_shl1(&f);
        --k;
    }
    while (exp10 > 0) {
        msv_u128_shr4(&f);
        msv_u128_mul10(&f);
        k += 4;
        while ((f.hi >> 63) == 0ULL) {
            msv_u128_shl1(&f);
            --k;
        }
        --exp10;
    }
    while (exp10 < 0) {
        msv_u128_div10(&f);
        while ((f.hi >> 63) == 0ULL) {
            msv_u128_shl1(&f);
            --k;
        }
        ++exp10;
    }
    int64_t biased = k + 127 + 1023;
    if (biased >= 2047) {
        return sign | 0x7FF0000000000000ULL;
    }
    if (biased <= 0) {
        return sign; /* subnormals flushed to zero */
    }
    uint64_t m53 = f.hi >> 11;
    const int round_bit = (int)((f.hi >> 10) & 1ULL);
    const int sticky = ((f.hi & ((1ULL << 10) - 1ULL)) != 0ULL || f.lo != 0ULL);
    if (round_bit && (sticky || (m53 & 1ULL))) {
        ++m53;
        if (m53 >> 53) {
            m53 >>= 1;
            ++biased;
            if (biased >= 2047) {
                return sign | 0x7FF0000000000000ULL;
            }
        }
    }
    return sign | ((uint64_t)biased << 52) | (m53 & ((1ULL << 52) - 1ULL));
}

static uint64_t msv_getenv(const uint64_t *args)
{
    const char *name = (const char *)(uintptr_t)args[0];
    if (name == NULL || name[0] == '\0') {
        g_errno_value = 22;
        return 0ULL;
    }
    if (w32_strieq(name, "PATH")) {
        return (uint64_t)(uintptr_t)g_env_path_value;
    }
    if (w32_strieq(name, "SystemRoot")) {
        return (uint64_t)(uintptr_t)g_env_root_value;
    }
    return 0ULL;
}

static uint64_t msv_clock(const uint64_t *args)
{
    (void)args;
    /* Virtual tick, CLOCKS_PER_SEC is 1000 in MSVCRT. */
    return (uint64_t)(int64_t)(int32_t)(++g_clock_ms);
}

static uint64_t msv_time64(const uint64_t *args)
{
    ++g_clock_ms;
    const int64_t sec = (int64_t)(g_clock_ms / 1000ULL);
    int64_t *out = (int64_t *)(uintptr_t)args[0];
    if (out != NULL) {
        *out = sec;
    }
    return (uint64_t)sec;
}

/* MSVC rand LCG, RAND_MAX 32767. Seed reset to 1 per run. */
static uint64_t msv_srand(const uint64_t *args)
{
    g_rand_seed = (uint32_t)(args[0] & 0xFFFFFFFFULL);
    return 0ULL;
}

static uint64_t msv_rand(const uint64_t *args)
{
    (void)args;
    g_rand_seed = g_rand_seed * 214013U + 2531011U;
    return (uint64_t)((g_rand_seed >> 16) & 0x7FFFU);
}

/* C locale ASCII ctype only. */
static uint64_t msv_isalpha(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ? 1ULL : 0ULL;
}

static uint64_t msv_tolower(const uint64_t *args)
{
    int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    if (c >= 'A' && c <= 'Z') {
        c += 'a' - 'A';
    }
    return (uint64_t)(int64_t)c;
}

static uint64_t msv_toupper(const uint64_t *args)
{
    int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    if (c >= 'a' && c <= 'z') {
        c -= 'a' - 'A';
    }
    return (uint64_t)(int64_t)c;
}

static uint64_t msv_isalnum(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9')) ? 1ULL : 0ULL;
}

static uint64_t msv_isdigit(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return (c >= '0' && c <= '9') ? 1ULL : 0ULL;
}

static uint64_t msv_islower(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return (c >= 'a' && c <= 'z') ? 1ULL : 0ULL;
}

static uint64_t msv_isspace(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return (c == ' ' || c == '\t' || c == '\n' || c == '\v' ||
            c == '\f' || c == '\r') ? 1ULL : 0ULL;
}

static uint64_t msv_isupper(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return (c >= 'A' && c <= 'Z') ? 1ULL : 0ULL;
}

static uint64_t msv_isxdigit(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    return ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F')) ? 1ULL : 0ULL;
}

static msv_vfile_t *msv_vfile_find(const char *name)
{
    for (uint32_t i = 0U; i < MSV_VFS_FILES; ++i) {
        if (g_vfiles[i].used && w32_strieq(g_vfiles[i].name, name)) {
            return &g_vfiles[i];
        }
    }
    return NULL;
}

static msv_vfile_t *msv_vfile_create(const char *name)
{
    for (uint32_t i = 0U; i < MSV_VFS_FILES; ++i) {
        if (!g_vfiles[i].used) {
            memset(&g_vfiles[i], 0, sizeof(g_vfiles[i]));
            w32_strlcpy(g_vfiles[i].name, name, sizeof(g_vfiles[i].name));
            g_vfiles[i].used = 1;
            return &g_vfiles[i];
        }
    }
    return NULL;
}

static msv_open_t *msv_open_from_ptr(uint64_t stream)
{
    const uintptr_t p = (uintptr_t)stream;
    for (uint32_t i = 0U; i < MSV_MAX_OPEN; ++i) {
        if (g_open_files[i].open &&
            p == (uintptr_t)&g_open_files[i].file) {
            return &g_open_files[i];
        }
    }
    return NULL;
}

static int msv_file_write_byte(uint64_t stream, unsigned char ch)
{
    msv_open_t *o = msv_open_from_ptr(stream);
    if (o == NULL) {
        return 0;
    }
    msv_vfile_t *vf = &g_vfiles[o->vfile];
    if (!o->writable) {
        g_errno_value = 9;
        return -1;
    }
    if (o->append) {
        o->pos = vf->size;
    }
    if (o->pos >= MSV_VFS_DATA_CAP) {
        g_errno_value = 28;
        return -1;
    }
    vf->data[o->pos++] = ch;
    if (o->pos > vf->size) {
        vf->size = o->pos;
    }
    return 1;
}

static uint64_t msv_fopen(const uint64_t *args)
{
    const char *path = (const char *)(uintptr_t)args[0];
    const char *mode = (const char *)(uintptr_t)args[1];
    if (path == NULL || path[0] == '\0' || mode == NULL ||
        w32_strlen(path) >= MSV_VFS_NAME_CAP) {
        g_errno_value = 22;
        return 0ULL;
    }
    const char kind = mode[0];
    int plus = 0;
    int excl = 0;
    for (const char *m = mode + 1; *m != '\0'; ++m) {
        if (*m == '+') {
            plus = 1;
        } else if (*m == 'x') {
            excl = 1;
        } else if (*m != 'b' && *m != 't') {
            g_errno_value = 22;
            return 0ULL;
        }
    }
    if (kind != 'r' && kind != 'w' && kind != 'a') {
        g_errno_value = 22;
        return 0ULL;
    }
    msv_vfile_t *vf = msv_vfile_find(path);
    if (kind == 'r' && vf == NULL) {
        win32_runtime_t *rt = win32_runtime_active();
        msv_vfile_t *slot = msv_vfile_create(path);
        if (slot == NULL) {
            g_errno_value = 24;
            return 0ULL;
        }
        size_t got = 0U;
        const uint32_t rc = (rt != NULL && rt->hooks != NULL &&
                             rt->hooks->file_read != NULL)
            ? rt->hooks->file_read(rt->hooks->ctx, path, slot->data,
                                   MSV_VFS_DATA_CAP, &got)
            : 2U;
        if (rc != 0U) {
            slot->used = 0;
            g_errno_value = 2;
            return 0ULL;
        }
        slot->size = (got <= MSV_VFS_DATA_CAP) ? got : MSV_VFS_DATA_CAP;
        vf = slot;
    }
    if (kind == 'w' && excl && vf != NULL) {
        g_errno_value = 17;
        return 0ULL;
    }
    if (vf == NULL) {
        vf = msv_vfile_create(path);
        if (vf == NULL) {
            g_errno_value = 24;
            return 0ULL;
        }
    }
    if (kind == 'w') {
        vf->size = 0U;
    }
    for (uint32_t i = 0U; i < MSV_MAX_OPEN; ++i) {
        if (!g_open_files[i].open) {
            msv_open_t *o = &g_open_files[i];
            memset(o, 0, sizeof(*o));
            o->vfile = (int)(vf - g_vfiles);
            o->readable = (kind == 'r' || plus);
            o->writable = (kind != 'r' || plus);
            o->append = (kind == 'a');
            o->pos = (kind == 'a') ? vf->size : 0U;
            o->pushback = -1;
            o->open = 1;
            msv_wr_i32(o->file.bytes + MSV_IOB_FD_OFF, (int32_t)(3U + i));
            return (uint64_t)(uintptr_t)&o->file;
        }
    }
    g_errno_value = 24;
    return 0ULL;
}

static uint64_t msv_fclose(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL) {
        g_errno_value = (args[0] == 0ULL) ? 22 : 9;
        return (uint64_t)(int64_t)-1;
    }
    o->open = 0;
    return 0ULL;
}

/* One byte from an open readable stream, pushback first. Sets eof and
 * returns -1 at end of data. Caller validates readable. */
static int32_t msv_read_byte(msv_open_t *o)
{
    if (o->pushback >= 0) {
        const int32_t c = o->pushback;
        o->pushback = -1;
        return c;
    }
    msv_vfile_t *vf = &g_vfiles[o->vfile];
    if (o->pos >= vf->size) {
        o->eof = 1;
        return -1;
    }
    return (int32_t)vf->data[o->pos++];
}

static uint64_t msv_fread(const uint64_t *args)
{
    uint8_t *dst = (uint8_t *)(uintptr_t)args[0];
    const size_t size = (size_t)args[1];
    const size_t nmemb = (size_t)args[2];
    msv_open_t *o = msv_open_from_ptr(args[3]);
    if (o == NULL && msv_is_stdin(args[3]) && dst != NULL && size != 0U && nmemb != 0U &&
        nmemb <= ((size_t)-1) / size) {
        const size_t want_in = size * nmemb;
        size_t got_in = 0U;
        while (got_in < want_in) {
            const int32_t b = msv_stdin_byte();
            if (b < 0) {
                break;
            }
            dst[got_in++] = (uint8_t)b;
        }
        return (uint64_t)(got_in / size);
    }
    if (o == NULL || !o->readable || (dst == NULL && size != 0U && nmemb != 0U)) {
        if (o != NULL) {
            o->err = 1;
        }
        g_errno_value = 9;
        return 0ULL;
    }
    if (size == 0U || nmemb == 0U) {
        return 0ULL;
    }
    if (nmemb > ((size_t)-1) / size) {
        g_errno_value = 22;
        return 0ULL;
    }
    const size_t want = size * nmemb;
    size_t got = 0U;
    while (got < want) {
        const int32_t b = msv_read_byte(o);
        if (b < 0) {
            break;
        }
        dst[got++] = (uint8_t)b;
    }
    return (uint64_t)(got / size);
}

static uint64_t msv_fwrite(const uint64_t *args)
{
    const uint8_t *src = (const uint8_t *)(uintptr_t)args[0];
    const size_t size = (size_t)args[1];
    const size_t nmemb = (size_t)args[2];
    msv_open_t *o = msv_open_from_ptr(args[3]);
    const int32_t console_fd = (o == NULL) ? msv_stream_fd(args[3]) : -1;
    if (console_fd == 1 || console_fd == 2) {
        /* stdout and stderr go to the console, all of it. */
        if (size == 0U || nmemb == 0U) {
            return 0ULL;
        }
        if (src == NULL || nmemb > ((size_t)-1) / size) {
            g_errno_value = 22;
            return 0ULL;
        }
        msv_console_write(win32_runtime_active(), console_fd == 2, (const char *)src, size * nmemb);
        return (uint64_t)nmemb;
    }
    if (o == NULL || !o->writable || (src == NULL && size != 0U && nmemb != 0U)) {
        g_errno_value = 9;
        return 0ULL;
    }
    if (size == 0U || nmemb == 0U) {
        return 0ULL;
    }
    if (nmemb > ((size_t)-1) / size) {
        g_errno_value = 22;
        return 0ULL;
    }
    msv_vfile_t *vf = &g_vfiles[o->vfile];
    if (o->append) {
        o->pos = vf->size;
    }
    size_t want = size * nmemb;
    const size_t room = (o->pos < MSV_VFS_DATA_CAP)
        ? MSV_VFS_DATA_CAP - o->pos : 0U;
    if (want > room) {
        want = room;
        g_errno_value = 28;
    }
    for (size_t i = 0U; i < want; ++i) {
        vf->data[o->pos + i] = src[i];
    }
    o->pos += want;
    if (o->pos > vf->size) {
        vf->size = o->pos;
    }
    return (uint64_t)(want / size);
}

static uint64_t msv_fputs(const uint64_t *args)
{
    const char *s = (const char *)(uintptr_t)args[0];
    if (s == NULL) {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    const size_t len = w32_strlen(s);
    for (size_t i = 0U; i < len; ++i) {
        const int rc = msv_file_write_byte(args[1], (unsigned char)s[i]);
        if (rc < 0) {
            return (uint64_t)(int64_t)-1;
        }
        if (rc == 0) {
            const int32_t fd = msv_stream_fd(args[1]);
            if (fd != 1 && fd != 2) {
                g_errno_value = 9;
                return (uint64_t)(int64_t)-1;
            }
            msv_console_write(win32_runtime_active(), fd == 2, s, len);
            return 0ULL;
        }
    }
    return 0ULL;
}

static uint64_t msv_fgets(const uint64_t *args)
{
    char *buf = (char *)(uintptr_t)args[0];
    const int32_t n = (int32_t)(args[1] & 0xFFFFFFFFULL);
    msv_open_t *o = msv_open_from_ptr(args[2]);
    if (o == NULL && msv_is_stdin(args[2]) && buf != NULL && n > 0) {
        size_t got_in = 0U;
        if (n == 1) {
            buf[0] = '\0';
            return args[0];
        }
        while (got_in < (size_t)n - 1U) {
            const int32_t b = msv_stdin_byte();
            if (b < 0) {
                break;
            }
            buf[got_in++] = (char)b;
            if (b == '\n') {
                break;
            }
        }
        if (got_in == 0U) {
            return 0ULL;
        }
        buf[got_in] = '\0';
        return args[0];
    }
    if (buf == NULL || n <= 0 || o == NULL || !o->readable) {
        g_errno_value = 9;
        return 0ULL;
    }
    if (n == 1) {
        buf[0] = '\0';
        return args[0];
    }
    size_t count = 0U;
    while (count < (size_t)n - 1U) {
        const int32_t b = msv_read_byte(o);
        if (b < 0) {
            break;
        }
        buf[count++] = (char)b;
        if (b == '\n') {
            break;
        }
    }
    if (o->pushback < 0 && o->pos >= g_vfiles[o->vfile].size &&
        count < (size_t)n - 1U) {
        o->eof = 1;
    }
    if (count == 0U) {
        o->eof = 1;
        return 0ULL;
    }
    buf[count] = '\0';
    return args[0];
}

static uint64_t msv_fseek(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    const int64_t off = (int64_t)(int32_t)(args[1] & 0xFFFFFFFFULL);
    const int32_t whence = (int32_t)(args[2] & 0xFFFFFFFFULL);
    if (o == NULL) {
        g_errno_value = 9;
        return (uint64_t)(int64_t)-1;
    }
    int64_t base;
    if (whence == 0) {
        base = 0;
    } else if (whence == 1) {
        base = (int64_t)o->pos - ((o->pushback >= 0) ? 1 : 0);
    } else if (whence == 2) {
        base = (int64_t)g_vfiles[o->vfile].size;
    } else {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    const int64_t np = base + off;
    if (np < 0 || np > 2147483647LL) {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    o->pos = (size_t)np;
    o->pushback = -1;
    o->eof = 0;
    return 0ULL;
}

static uint64_t msv_ftell(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL) {
        g_errno_value = 9;
        return (uint64_t)(int64_t)-1;
    }
    return (uint64_t)(int64_t)(int32_t)(o->pos - ((o->pushback >= 0) ? 1U : 0U));
}

static uint64_t msv_feof(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL && msv_is_stdin(args[0])) {
        return g_stdin_eof ? 1ULL : 0ULL;
    }
    if (o == NULL) {
        g_errno_value = 9;
        return 0ULL;
    }
    return o->eof ? 1ULL : 0ULL;
}

/* Removes the VFS entry only. A hook-backed name can be reloaded by a
 * later fopen("r"); no tombstone is kept. */
static uint64_t msv_remove(const uint64_t *args)
{
    const char *path = (const char *)(uintptr_t)args[0];
    if (path == NULL || path[0] == '\0') {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    msv_vfile_t *vf = msv_vfile_find(path);
    if (vf == NULL) {
        g_errno_value = 2;
        return (uint64_t)(int64_t)-1;
    }
    for (uint32_t i = 0U; i < MSV_MAX_OPEN; ++i) {
        if (g_open_files[i].open &&
            g_open_files[i].vfile == (int)(vf - g_vfiles)) {
            g_errno_value = 13;
            return (uint64_t)(int64_t)-1;
        }
    }
    vf->used = 0;
    vf->size = 0U;
    vf->name[0] = '\0';
    return 0ULL;
}

static uint64_t msv_fgetc(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL && msv_is_stdin(args[0])) {
        return (uint64_t)(int64_t)msv_stdin_byte();
    }
    if (o == NULL || !o->readable) {
        if (o != NULL) {
            o->err = 1;
        }
        g_errno_value = 9;
        return (uint64_t)(int64_t)-1;
    }
    return (uint64_t)(int64_t)msv_read_byte(o);
}

static uint64_t msv_getc(const uint64_t *args)
{
    return msv_fgetc(args);
}

/* One byte of pushback, guaranteed. Clears the EOF indicator. */
static uint64_t msv_ungetc(const uint64_t *args)
{
    const int32_t c = (int32_t)(args[0] & 0xFFFFFFFFULL);
    msv_open_t *o = msv_open_from_ptr(args[1]);
    if (o == NULL && msv_is_stdin(args[1])) {
        if (c == -1 || g_stdin_pushback >= 0) {
            return (uint64_t)(int64_t)-1;
        }
        g_stdin_pushback = c & 0xFF;
        g_stdin_eof = 0;
        return (uint64_t)(c & 0xFF);
    }
    if (c == -1 || o == NULL || !o->readable || o->pushback >= 0) {
        if (o == NULL || (o != NULL && !o->readable)) {
            g_errno_value = 9;
        }
        return (uint64_t)(int64_t)-1;
    }
    o->pushback = c & 0xFF;
    o->eof = 0;
    return (uint64_t)(c & 0xFF);
}

static uint64_t msv_rewind(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL) {
        g_errno_value = 9;
        return 0ULL;
    }
    o->pos = 0U;
    o->pushback = -1;
    o->eof = 0;
    o->err = 0;
    return 0ULL;
}

static uint64_t msv_ferror(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL && msv_is_stdin(args[0])) {
        return g_stdin_err ? 1ULL : 0ULL;
    }
    if (o == NULL) {
        const int32_t fd = msv_stream_fd(args[0]);
        if (fd >= 0 && fd <= 2) {
            return 0ULL;
        }
        g_errno_value = 9;
        return 0ULL;
    }
    return o->err ? 1ULL : 0ULL;
}

static uint64_t msv_clearerr(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o == NULL && msv_is_stdin(args[0])) {
        g_stdin_eof = 0;
        g_stdin_err = 0;
    }
    if (o != NULL) {
        o->eof = 0;
        o->err = 0;
    }
    return 0ULL;
}

/* VFS writes are unbuffered, so flush is a no-op for open files. */
static uint64_t msv_fflush(const uint64_t *args)
{
    if (args[0] == 0ULL || msv_open_from_ptr(args[0]) != NULL) {
        return 0ULL;
    }
    const int32_t fd = msv_stream_fd(args[0]);
    if (fd == 1 || fd == 2) {
        return 0ULL;
    }
    g_errno_value = 9;
    return (uint64_t)(int64_t)-1;
}

static const win32_export_entry_t g_msvcrt_exports[] = {
    { "msvcrt.dll", "__C_specific_handler", 0U, 4U, msv_C_specific_handler },
    { "msvcrt.dll", "___lc_codepage_func",  0U, 0U, msv_lc_codepage_func },
    { "msvcrt.dll", "___mb_cur_max_func",   0U, 0U, msv_mb_cur_max_func },
    { "msvcrt.dll", "__getmainargs",        0U, 5U, msv_getmainargs },
    { "msvcrt.dll", "__iob_func",           0U, 0U, msv_iob_func },
    { "msvcrt.dll", "__set_app_type",       0U, 1U, msv_set_app_type },
    { "msvcrt.dll", "__setusermatherr",     0U, 1U, msv_setusermatherr },
    { "msvcrt.dll", "_amsg_exit",           0U, 1U, msv_amsg_exit },
    { "msvcrt.dll", "_cexit",               0U, 0U, msv_cexit },
    { "msvcrt.dll", "_errno",               0U, 0U, msv_errno },
    { "msvcrt.dll", "_initterm",            0U, 2U, msv_initterm },
    { "msvcrt.dll", "_strtoi64",            0U, 3U, msv_strtoi64 },
    { "msvcrt.dll", "_strtoui64",           0U, 3U, msv_strtoui64 },
    { "msvcrt.dll", "_time64",              0U, 1U, msv_time64 },
    { "msvcrt.dll", "_lock",                0U, 1U, msv_lock },
    { "msvcrt.dll", "_unlock",              0U, 1U, msv_unlock },
    { "msvcrt.dll", "abort",                0U, 0U, msv_abort },
    { "msvcrt.dll", "atof",                 0U, 1U, msv_atof },
    { "msvcrt.dll", "atoi",                 0U, 1U, msv_atoi },
    { "msvcrt.dll", "atexit",               0U, 1U, msv_atexit },
    { "msvcrt.dll", "bsearch",              0U, 5U, msv_bsearch },
    { "msvcrt.dll", "calloc",               0U, 2U, msv_calloc },
    { "msvcrt.dll", "clearerr",             0U, 1U, msv_clearerr },
    { "msvcrt.dll", "clock",                0U, 0U, msv_clock },
    { "msvcrt.dll", "exit",                 0U, 1U, msv_exit },
    { "msvcrt.dll", "fclose",               0U, 1U, msv_fclose },
    { "msvcrt.dll", "feof",                 0U, 1U, msv_feof },
    { "msvcrt.dll", "ferror",               0U, 1U, msv_ferror },
    { "msvcrt.dll", "fflush",               0U, 1U, msv_fflush },
    { "msvcrt.dll", "fgetc",                0U, 1U, msv_fgetc },
    { "msvcrt.dll", "fgets",                0U, 3U, msv_fgets },
    { "msvcrt.dll", "fopen",                0U, 2U, msv_fopen },
    { "msvcrt.dll", "fprintf",              0U, 12U, msv_fprintf },
    { "msvcrt.dll", "fputc",                0U, 2U, msv_fputc },
    { "msvcrt.dll", "fputs",                0U, 2U, msv_fputs },
    { "msvcrt.dll", "fread",                0U, 4U, msv_fread },
    { "msvcrt.dll", "free",                 0U, 1U, msv_free },
    { "msvcrt.dll", "fseek",                0U, 3U, msv_fseek },
    { "msvcrt.dll", "ftell",                0U, 1U, msv_ftell },
    { "msvcrt.dll", "fwrite",               0U, 4U, msv_fwrite },
    { "msvcrt.dll", "getc",                 0U, 1U, msv_getc },
    { "msvcrt.dll", "getenv",               0U, 1U, msv_getenv },
    { "msvcrt.dll", "_ismbblead",           0U, 1U, msv_ismbblead },
    { "msvcrt.dll", "isalnum",              0U, 1U, msv_isalnum },
    { "msvcrt.dll", "isalpha",              0U, 1U, msv_isalpha },
    { "msvcrt.dll", "isdigit",              0U, 1U, msv_isdigit },
    { "msvcrt.dll", "islower",              0U, 1U, msv_islower },
    { "msvcrt.dll", "isspace",              0U, 1U, msv_isspace },
    { "msvcrt.dll", "isupper",              0U, 1U, msv_isupper },
    { "msvcrt.dll", "isxdigit",             0U, 1U, msv_isxdigit },
    { "msvcrt.dll", "localeconv",           0U, 0U, msv_localeconv },
    { "msvcrt.dll", "malloc",               0U, 1U, msv_malloc },
    { "msvcrt.dll", "memcmp",               0U, 3U, msv_memcmp },
    { "msvcrt.dll", "memcpy",               0U, 3U, msv_memcpy },
    { "msvcrt.dll", "memset",               0U, 3U, msv_memset },
    { "msvcrt.dll", "puts",                 0U, 1U, msv_puts },
    { "msvcrt.dll", "qsort",                0U, 4U, msv_qsort },
    { "msvcrt.dll", "rand",                 0U, 0U, msv_rand },
    { "msvcrt.dll", "realloc",              0U, 2U, msv_realloc },
    { "msvcrt.dll", "remove",               0U, 1U, msv_remove },
    { "msvcrt.dll", "rewind",               0U, 1U, msv_rewind },
    { "msvcrt.dll", "signal",               0U, 2U, msv_signal },
    { "msvcrt.dll", "srand",                0U, 1U, msv_srand },
    { "msvcrt.dll", "strcmp",               0U, 2U, msv_strcmp },
    { "msvcrt.dll", "strcpy",               0U, 2U, msv_strcpy },
    { "msvcrt.dll", "strchr",               0U, 2U, msv_strchr },
    { "msvcrt.dll", "strcspn",              0U, 2U, msv_strcspn },
    { "msvcrt.dll", "strerror",             0U, 1U, msv_strerror },
    { "msvcrt.dll", "strlen",               0U, 1U, msv_strlen },
    { "msvcrt.dll", "strncat",              0U, 3U, msv_strncat },
    { "msvcrt.dll", "strncmp",              0U, 3U, msv_strncmp },
    { "msvcrt.dll", "strpbrk",              0U, 2U, msv_strpbrk },
    { "msvcrt.dll", "strrchr",              0U, 2U, msv_strrchr },
    { "msvcrt.dll", "strspn",               0U, 2U, msv_strspn },
    { "msvcrt.dll", "strstr",               0U, 2U, msv_strstr },
    { "msvcrt.dll", "strtok",               0U, 2U, msv_strtok },
    { "msvcrt.dll", "strtol",               0U, 3U, msv_strtol },
    { "msvcrt.dll", "strtoul",              0U, 3U, msv_strtoul },
    { "msvcrt.dll", "tolower",              0U, 1U, msv_tolower },
    { "msvcrt.dll", "toupper",              0U, 1U, msv_toupper },
    { "msvcrt.dll", "ungetc",               0U, 2U, msv_ungetc },
    { "msvcrt.dll", "vfprintf",             0U, 3U, msv_vfprintf },
    { "msvcrt.dll", "wcslen",               0U, 1U, msv_wcslen },
};

const win32_export_entry_t *win32_msvcrt_exports(size_t *out_count)
{
    if (out_count != NULL) {
        *out_count = sizeof(g_msvcrt_exports) / sizeof(g_msvcrt_exports[0]);
    }
    return g_msvcrt_exports;
}
