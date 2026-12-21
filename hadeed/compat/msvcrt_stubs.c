/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"

#define MSV_MAX_ATEXIT   64U
#define MSV_MAX_ARGV     16U
#define MSV_CMDLINE_CAP  512U
#define MSV_IOB_SIZE     48U
#define MSV_IOB_FD_OFF   28U
#define MSV_FMT_BUF_CAP  1024U
#define MSV_MAX_SIGS     8U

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

/* Runtime state reset per guest execution. */
static msv_file_t     g_iob[3];
static int32_t        g_app_type = 0;
static uint64_t       g_matherr_fn = 0ULL;
static uint64_t       g_atexit_fns[MSV_MAX_ATEXIT];
static uint32_t       g_atexit_count = 0U;
static char           g_cmdline_buf[MSV_CMDLINE_CAP];
static char          *g_argv[MSV_MAX_ARGV];
static msv_sig_slot_t g_sigs[MSV_MAX_SIGS];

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

static uint64_t msv_malloc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *ptr = NULL;
    if (rt == NULL || rt->pool == NULL) {
        return 0ULL;
    }
    const size_t sz = (args[0] != 0ULL) ? (size_t)args[0] : 16U;
    if (mem_pool_alloc_zero(rt->pool, sz, 16U, &ptr) != ERR_OK) {
        return 0ULL;
    }
    return (uint64_t)(uintptr_t)ptr;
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
    (void)args; /* Bump pool reclaim deferred until freelist allocator lands. */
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
    { "msvcrt.dll", "_lock",                0U, 1U, msv_lock },
    { "msvcrt.dll", "_unlock",              0U, 1U, msv_unlock },
    { "msvcrt.dll", "abort",                0U, 0U, msv_abort },
    { "msvcrt.dll", "atexit",               0U, 1U, msv_atexit },
    { "msvcrt.dll", "calloc",               0U, 2U, msv_calloc },
    { "msvcrt.dll", "exit",                 0U, 1U, msv_exit },
    { "msvcrt.dll", "fprintf",              0U, 12U, msv_fprintf },
    { "msvcrt.dll", "fputc",                0U, 2U, msv_fputc },
    { "msvcrt.dll", "free",                 0U, 1U, msv_free },
    { "msvcrt.dll", "localeconv",           0U, 0U, msv_localeconv },
    { "msvcrt.dll", "malloc",               0U, 1U, msv_malloc },
    { "msvcrt.dll", "memcpy",               0U, 3U, msv_memcpy },
    { "msvcrt.dll", "puts",                 0U, 1U, msv_puts },
    { "msvcrt.dll", "signal",               0U, 2U, msv_signal },
    { "msvcrt.dll", "strerror",             0U, 1U, msv_strerror },
    { "msvcrt.dll", "strlen",               0U, 1U, msv_strlen },
    { "msvcrt.dll", "strncmp",              0U, 3U, msv_strncmp },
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
