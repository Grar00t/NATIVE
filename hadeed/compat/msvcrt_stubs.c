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
static uint32_t g_lc_codepage = 65001U;
static int32_t g_mb_cur_max = 4;
static int32_t g_errno_value = 0;
static char g_strerror_buf[64];

#define MSV_VFS_FILES   8U
#define MSV_VFS_NAME_CAP 260U
#define MSV_VFS_DATA_CAP (16U * 1024U * 1024U)
#define MSV_MAX_OPEN    8U
#define MSV_ALLOC_MAGIC 0x4E49594100000000ULL

typedef struct {
    char     name[MSV_VFS_NAME_CAP];
    uint8_t *data;
    size_t   cap;
    size_t   size;
    int      used;
    int      dirty;   /* changed since it was last on the disk */
    int      streaming; /* 1 when backed directly by file_read_at + file_write */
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
    uint32_t   native_obj_id;
} msv_open_t;

/* The files that streams have open, whole, in memory. On a platform with a
 * file_write hook a file is read from the disk when it is opened, written back
 * by fflush, fclose and exit, and dropped with its last stream. Without the
 * hook (the host tests) files live here only, until the reset. */
static msv_vfile_t g_vfiles[MSV_VFS_FILES];
static msv_open_t  g_open_files[MSV_MAX_OPEN];
static uint64_t    g_clock_ms;
static uint64_t    g_clock_start;
static uint8_t    *g_free_blocks; /* malloc's freed blocks, linked through their first bytes */
static char       *g_strtok_next;
static uint32_t    g_rand_seed = 1U;
static char        g_env_path_value[64];
static char        g_env_root_value[64];

static int msv_file_write_byte(uint64_t stream, unsigned char ch);
static msv_open_t *msv_open_from_ptr(uint64_t stream);
static int msv_flush_files(void);

static void msv_reset_files_env(void)
{
    memset(g_vfiles, 0, sizeof(g_vfiles));
    memset(g_open_files, 0, sizeof(g_open_files));
    g_clock_ms = 0ULL;
    g_clock_start = win32_guest_now_ms();
    g_free_blocks = NULL;
    g_strtok_next = NULL;
    g_rand_seed = 1U;
    w32_strlcpy(g_env_path_value, "C:\\Windows\\System32", sizeof(g_env_path_value));
    w32_strlcpy(g_env_root_value, "C:\\Windows", sizeof(g_env_root_value));
}

static void msv_reset_locale_state(void)
{
    g_errno_value = 0;
    g_lc_codepage = 65001U;
    g_mb_cur_max = 4;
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

static void msv_console_write(win32_runtime_t *rt, int is_stderr,
                              const char *data, size_t len)
{
    if (rt != NULL && rt->hooks != NULL && rt->hooks->console_write != NULL) {
        rt->hooks->console_write(rt->hooks->ctx, is_stderr, data, len);
    } else {
        w32_log(rt, data);
    }
}

/* --- printf --- */

/* The exact decimal digits of a finite double: digits d[0..n) with the point
 * after the first `point` of them (negative: that many zeros before them). A
 * binary fraction m / 2^k is m * 5^k / 10^k, so one big integer holds it. */
#define MSV_BIG_LIMBS 90U
#define MSV_DIGITS    (MSV_BIG_LIMBS * 9U + 2U)

static size_t msv_exact_digits(uint64_t bits, char *d, int *point)
{
    uint32_t limb[MSV_BIG_LIMBS];   /* base 10^9, least first */
    size_t limbs = 0U, n = 0U;
    const int biased = (int)((bits >> 52) & 0x7FFU);
    uint64_t m = (bits & 0xFFFFFFFFFFFFFULL) | (biased != 0 ? 1ULL << 52 : 0ULL);
    int e = (biased != 0 ? biased : 1) - 1075;
    *point = 1;
    if (m == 0ULL) return 0U;
    while (e < 0 && (m & 1ULL) == 0ULL) { m >>= 1; ++e; }
    for (; m != 0ULL; m /= 1000000000ULL) limb[limbs++] = (uint32_t)(m % 1000000000ULL);
    const uint32_t factor = e < 0 ? 5U : 2U;
    for (int left = e < 0 ? -e : e; left > 0;) {
        /* 5^11 < 2^26: limb * by + carry stays below 2^57. */
        const int step = left < 11 ? left : 11;
        uint64_t by = 1ULL, carry = 0ULL;
        for (int k = 0; k < step; ++k) by *= factor;
        for (size_t k = 0U; k < limbs; ++k) {
            const uint64_t v = limb[k] * by + carry;
            limb[k] = (uint32_t)(v % 1000000000ULL);
            carry = v / 1000000000ULL;
        }
        if (carry != 0ULL && limbs < MSV_BIG_LIMBS) limb[limbs++] = (uint32_t)carry;
        left -= step;
    }
    for (size_t k = limbs; k-- > 0U;) {
        uint32_t v = limb[k], div = 100000000U;
        for (int c = 0; c < 9; ++c, v %= div, div /= 10U) {
            const char digit = (char)('0' + v / div);
            if (n != 0U || digit != '0') d[n++] = digit;
            if (div == 1U) break;
        }
    }
    *point = (int)n - (e < 0 ? -e : 0);
    return n;
}

/* Keeps the first `keep` digits, a half rounding away from zero as in
 * msvcrt. Returns the count. */
static size_t msv_round_digits(char *d, size_t n, int keep, int *point)
{
    if (keep >= (int)n) return n;
    if (keep < 0) return 0U;
    const int up = d[keep] >= '5';
    size_t k = (size_t)keep;
    if (!up) return k;
    while (k > 0U && d[k - 1U] == '9') d[--k] = '0';
    if (k > 0U) { ++d[k - 1U]; return (size_t)keep; }
    /* 9.99 became 10.0 */
    for (size_t q = (size_t)keep; q > 0U; --q) d[q] = d[q - 1U];
    d[0] = '1';
    ++*point;
    return (size_t)keep + 1U;
}

/* pos counts everything; buf gets the cap - 1 characters that start at from. */
typedef struct { char *buf; size_t pos, cap, from; } msv_out_t;
static void msv_put(msv_out_t *o, char c)
{
    if (o->pos >= o->from) (void)msv_emit_char(o->buf, o->pos - o->from, o->cap, c);
    ++o->pos;
}

typedef struct { int left, plus, space, alt, zero, width, prec; } msv_spec_t;

static void msv_pad(msv_out_t *o, int n, char c) { while (n-- > 0) msv_put(o, c); }

static void msv_float(msv_out_t *o, uint64_t bits, msv_spec_t f, char type)
{
    static char d[MSV_DIGITS + 2U];
    const int upper = type >= 'A' && type <= 'Z';
    const char sign = (bits >> 63) != 0U ? '-' : f.plus ? '+' : f.space ? ' ' : 0;
    char kind = upper ? (char)(type + 32) : type;
    if (((bits >> 52) & 0x7FFU) == 0x7FFU) {
        const char *word = (bits & 0xFFFFFFFFFFFFFULL) != 0U ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        const int len = 3 + (sign != 0);
        if (!f.left) msv_pad(o, f.width - len, ' ');
        if (sign != 0) msv_put(o, sign);
        for (int k = 0; k < 3; ++k) msv_put(o, word[k]);
        if (f.left) msv_pad(o, f.width - len, ' ');
        return;
    }
    int point = 1, prec = f.prec < 0 ? 6 : f.prec;
    size_t n = msv_exact_digits(bits, d, &point);
    int strip = 0;
    if (kind == 'g') {
        if (prec == 0) prec = 1;
        n = msv_round_digits(d, n, prec, &point);
        const int exp10 = n != 0U ? point - 1 : 0;
        strip = !f.alt;
        kind = exp10 < -4 || exp10 >= prec ? 'e' : 'f';
        prec = kind == 'e' ? prec - 1 : prec - 1 - exp10;
        if (strip) {
            while (n > 0U && d[n - 1U] == '0') --n;
            const int need = kind == 'e' ? (int)n - 1 : (int)n - point;
            prec = need < 0 ? 0 : need < prec ? need : prec;
        }
    } else {
        n = msv_round_digits(d, n, kind == 'e' ? prec + 1 : point + prec, &point);
    }
    const int exp10 = n != 0U ? point - 1 : 0, whole = kind == 'e' || point < 1 || n == 0U ? 1 : point;
    const int aexp = exp10 < 0 ? -exp10 : exp10, exp_len = kind == 'e' ? 5 : 0;
    const int len = (sign != 0) + whole + (prec > 0 || f.alt ? 1 : 0) + prec + exp_len;
    if (!f.left && !f.zero) msv_pad(o, f.width - len, ' ');
    if (sign != 0) msv_put(o, sign);
    if (!f.left && f.zero) msv_pad(o, f.width - len, '0');
    /* Digit `at` places after the first one the notation shows. */
    const int first = kind == 'e' ? 0 : n == 0U ? 0 : point - whole;
    for (int k = 0; k < whole + prec; ++k) {
        const int at = first + k;
        if (k == whole) msv_put(o, '.');
        msv_put(o, at >= 0 && at < (int)n ? d[at] : '0');
    }
    if (prec == 0 && f.alt) msv_put(o, '.');
    if (kind == 'e') {
        msv_put(o, upper ? 'E' : 'e');
        msv_put(o, exp10 < 0 ? '-' : '+');
        msv_put(o, (char)('0' + aexp / 100));     /* always three digits, as msvcrt */
        msv_put(o, (char)('0' + aexp / 10 % 10));
        msv_put(o, (char)('0' + aexp % 10));
    }
    if (f.left) msv_pad(o, f.width - len, ' ');
}

static void msv_integer(msv_out_t *o, uint64_t v, char sign, const char *prefix, unsigned base, int upper, msv_spec_t f)
{
    char digits[24];
    int n = 0;
    while (v != 0ULL) { digits[n++] = (upper ? "0123456789ABCDEF" : "0123456789abcdef")[v % base]; v /= base; }
    if (n == 0 && f.prec != 0) digits[n++] = '0';
    int zeros = f.prec > n ? f.prec - n : 0;
    const int marks = (sign != 0) + (int)w32_strlen(prefix);
    if (f.prec < 0 && f.zero && !f.left && f.width > marks + n) zeros = f.width - marks - n;
    const int len = marks + zeros + n;
    if (!f.left) msv_pad(o, f.width - len, ' ');
    if (sign != 0) msv_put(o, sign);
    while (*prefix != '\0') msv_put(o, *prefix++);
    msv_pad(o, zeros, '0');
    while (n > 0) msv_put(o, digits[--n]);
    if (f.left) msv_pad(o, f.width - len, ' ');
}

/* One wide character as UTF-8; returns its bytes. */
static int msv_wide(const uint16_t *w, char out[4], int *units)
{
    uint32_t cp = w[0];
    *units = 1;
    if (cp >= 0xD800U && cp < 0xDC00U && w[1] >= 0xDC00U && w[1] < 0xE000U) {
        cp = 0x10000U + ((cp - 0xD800U) << 10) + (w[1] - 0xDC00U);
        *units = 2;
    } else if (cp >= 0xD800U && cp < 0xE000U) {
        cp = 0xFFFDU;
    }
    if (cp < 0x80U) { out[0] = (char)cp; return 1; }
    const int n = cp < 0x800U ? 2 : cp < 0x10000U ? 3 : 4;
    for (int k = n - 1; k > 0; --k) { out[k] = (char)(0x80U | (cp & 0x3FU)); cp >>= 6; }
    out[0] = (char)((n == 2 ? 0xC0U : n == 3 ? 0xE0U : 0xF0U) | cp);
    return n;
}

static void msv_string(msv_out_t *o, uint64_t s, int wide, msv_spec_t f)
{
    const char *a = s != 0ULL ? (const char *)(uintptr_t)s : "(null)";
    const uint16_t *w = (const uint16_t *)(uintptr_t)s;
    char c[4];
    int len = 0, units = 0;
    if (s == 0ULL) wide = 0;
    if (wide) {
        for (int at = 0, n; w[at] != 0U; at += units, len += n) {
            n = msv_wide(w + at, c, &units);
            if (f.prec >= 0 && len + n > f.prec) break;
        }
    } else {
        while ((f.prec < 0 || len < f.prec) && a[len] != '\0') ++len;
    }
    if (!f.left) msv_pad(o, f.width - len, ' ');
    if (wide) {
        for (int at = 0, done = 0; done < len; at += units) {
            const int n = msv_wide(w + at, c, &units);
            for (int k = 0; k < n; ++k) msv_put(o, c[k]);
            done += n;
        }
    } else {
        for (int k = 0; k < len; ++k) msv_put(o, a[k]);
    }
    if (f.left) msv_pad(o, f.width - len, ' ');
}

/* Formats into buf (cap bytes, always terminated when cap > 0) and returns
 * the full length the output needs, as C99 snprintf does. %n is not carried
 * out, as in msvcrt; its argument is passed over. */
static size_t msv_format_core(char *buf, size_t cap, size_t from, const char *fmt, const uint8_t *ap,
                              const uint64_t *arr, size_t arr_count)
{
    msv_out_t o = { buf, 0U, cap, from };
    size_t idx = 0U;
#define MSV_NEXT_ARG() (ap != NULL ? (ap += 8U, msv_rd_u64(ap - 8U)) : arr != NULL && idx < arr_count ? arr[idx++] : 0ULL)
    for (const char *p = fmt; *p != '\0'; ++p) {
        if (*p != '%') { msv_put(&o, *p); continue; }
        msv_spec_t f = { 0, 0, 0, 0, 0, 0, -1 };
        for (++p;; ++p) {
            if (*p == '-') f.left = 1;
            else if (*p == '+') f.plus = 1;
            else if (*p == ' ') f.space = 1;
            else if (*p == '#') f.alt = 1;
            else if (*p == '0') f.zero = 1;
            else break;
        }
        if (*p == '*') {
            f.width = (int32_t)(uint32_t)MSV_NEXT_ARG();
            if (f.width < 0) { f.left = 1; f.width = f.width == INT32_MIN ? 0 : -f.width; }
            ++p;
        } else {
            while (*p >= '0' && *p <= '9') { if (f.width < 100000) f.width = f.width * 10 + (*p - '0'); ++p; }
        }
        if (*p == '.') {
            f.prec = 0;
            if (*++p == '*') {
                f.prec = (int32_t)(uint32_t)MSV_NEXT_ARG();
                if (f.prec < 0) f.prec = -1;
                ++p;
            } else {
                while (*p >= '0' && *p <= '9') { if (f.prec < 100000) f.prec = f.prec * 10 + (*p - '0'); ++p; }
            }
        }
        int size = 4, wide = 0;
        if (*p == 'l' || *p == 'w') {
            wide = 1;
            if (*p++ == 'l' && *p == 'l') { size = 8; wide = 0; ++p; }
        } else if (*p == 'z' || *p == 't' || *p == 'j') {
            size = 8;
            ++p;
        } else if (*p == 'h') {
            size = 2;
            if (*++p == 'h') { size = 1; ++p; }
        } else if (p[0] == 'I' && p[1] == '6' && p[2] == '4') {
            size = 8;
            p += 3;
        } else if (*p == 'L') {
            ++p;
        }
        if (*p == '\0') break;
        if (*p == '%') { msv_put(&o, '%'); continue; }
        const uint64_t val = MSV_NEXT_ARG();
        const uint64_t uval = size == 8 ? val : size == 4 ? (uint64_t)(uint32_t)val : size == 2 ? (uint64_t)(uint16_t)val : (uint64_t)(uint8_t)val;
        switch (*p) {
        case 'c':
        case 'C': {
            const uint16_t one[2] = { (uint16_t)val, 0U };
            char c[4];
            int units = 0, n = 1;
            if (wide || *p == 'C') n = msv_wide(one, c, &units);
            else c[0] = (char)(val & 0xFFU);
            if (!f.left) msv_pad(&o, f.width - n, ' ');
            for (int k = 0; k < n; ++k) msv_put(&o, c[k]);
            if (f.left) msv_pad(&o, f.width - n, ' ');
            break;
        }
        case 's': msv_string(&o, val, wide, f); break;
        case 'S': msv_string(&o, val, 1, f); break;
        case 'd':
        case 'i': {
            const int64_t sv = size == 8 ? (int64_t)val : size == 4 ? (int64_t)(int32_t)(uint32_t)val
                             : size == 2 ? (int64_t)(int16_t)(uint16_t)val : (int64_t)(int8_t)(uint8_t)val;
            msv_integer(&o, sv < 0 ? 0ULL - (uint64_t)sv : (uint64_t)sv, sv < 0 ? '-' : f.plus ? '+' : f.space ? ' ' : 0, "", 10U, 0, f);
            break;
        }
        case 'u': msv_integer(&o, uval, 0, "", 10U, 0, f); break;
        case 'o': msv_integer(&o, uval, 0, f.alt && uval != 0ULL ? "0" : "", 8U, 0, f); break;
        case 'x': msv_integer(&o, uval, 0, f.alt && uval != 0ULL ? "0x" : "", 16U, 0, f); break;
        case 'X': msv_integer(&o, uval, 0, f.alt && uval != 0ULL ? "0X" : "", 16U, 1, f); break;
        case 'p': msv_integer(&o, val, 0, "0x", 16U, 0, f); break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': msv_float(&o, val, f, *p); break;
        case 'n': break;
        default:
            msv_put(&o, '%');
            msv_put(&o, *p);
            break;
        }
    }
#undef MSV_NEXT_ARG
    if (cap > 0U) {
        const size_t end = o.pos > from ? o.pos - from : 0U;
        buf[(end < cap) ? end : (cap - 1U)] = '\0';
    }
    return o.pos;
}

static int32_t msv_format_win64(win32_runtime_t *rt, uint64_t stream,
                                const char *fmt, const uint8_t *ap,
                                const uint64_t *arr, size_t arr_count)
{
    const int is_file = msv_open_from_ptr(stream) != NULL;
    const int32_t fd = is_file ? -1 : msv_stream_fd(stream);
    if (fmt == NULL || (!is_file && fd != 1 && fd != 2)) {
        g_errno_value = (fmt == NULL) ? 22 : 9;
        return -1;
    }
    /* Text longer than buf is formatted again for each part of it. */
    char buf[MSV_FMT_BUF_CAP];
    size_t from = 0U, total;
    do {
        total = msv_format_core(buf, sizeof(buf), from, fmt, ap, arr, arr_count);
        const size_t n = (total - from < sizeof(buf)) ? total - from : sizeof(buf) - 1U;
        if (is_file) {
            for (size_t i = 0U; i < n; ++i) {
                if (msv_file_write_byte(stream, (unsigned char)buf[i]) <= 0) {
                    return -1;
                }
            }
        } else {
            msv_console_write(rt, fd == 2, buf, n);
        }
        from += n;
    } while (from < total);
    return (total > 0x7FFFFFFFU) ? -1 : (int32_t)total;
}

/* Into a caller's buffer. msvcrt's own _snprintf returns -1 on truncation;
 * snprintf here is the C99 one MinGW and UCRT programs expect. */
static int32_t msv_format_to_buffer(char *dst, size_t cap, const char *fmt,
                                    const uint8_t *ap, const uint64_t *arr, size_t arr_count)
{
    if (fmt == NULL || (dst == NULL && cap != 0U)) {
        g_errno_value = 22;
        return -1;
    }
    const size_t n = msv_format_core(dst, cap, 0U, fmt, ap, arr, arr_count);
    return (n > 0x7FFFFFFFU) ? -1 : (int32_t)n;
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
    (void)msv_flush_files();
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

static uint64_t msv_onexit(const uint64_t *args)
{
    if (args[0] == 0ULL || g_atexit_count >= MSV_MAX_ATEXIT) {
        return 0ULL;
    }
    g_atexit_fns[g_atexit_count++] = args[0];
    return args[0];
}

static void msv_wr_u64(uint8_t *p, uint64_t v)
{
    for (uint32_t i = 0U; i < 8U; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xFFULL);
    }
}

/* 16-byte header (magic, requested size) before every malloc block so
 * realloc knows the old size. Bump pool: free only invalidates the magic. */
/* Before each block: 8 bytes of tag, the magic with the block's room in units
 * of 16 bytes, and 8 bytes with the size asked for. */
#define MSV_ALLOC_UNITS 0xFFFFFFFFULL

static int msv_is_block(const uint8_t *p)
{
    return p != NULL && (msv_rd_u64(p - 16) & ~MSV_ALLOC_UNITS) == MSV_ALLOC_MAGIC;
}

static size_t msv_block_room(const uint8_t *p)
{
    return (size_t)(msv_rd_u64(p - 16) & MSV_ALLOC_UNITS) * 16U;
}

static uint64_t msv_malloc(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    void *ptr = NULL;
    if (rt == NULL || rt->pool == NULL) {
        return 0ULL;
    }
    const size_t sz = (args[0] != 0ULL) ? (size_t)args[0] : 16U;
    if (sz > MSV_ALLOC_UNITS) {
        g_errno_value = 12;
        return 0ULL;
    }
    const size_t room = (sz + 15U) & ~(size_t)15U;
    /* The smallest freed block that is large enough, if any. */
    uint8_t *best = NULL, *before_best = NULL, *before = NULL;
    for (uint8_t *b = g_free_blocks; b != NULL; b = (uint8_t *)(uintptr_t)msv_rd_u64(b)) {
        if (msv_block_room(b) >= room && (best == NULL || msv_block_room(b) < msv_block_room(best))) {
            best = b;
            before_best = before;
        }
        before = b;
    }
    if (best != NULL) {
        const uint64_t next = msv_rd_u64(best);
        if (before_best != NULL) msv_wr_u64(before_best, next);
        else g_free_blocks = (uint8_t *)(uintptr_t)next;
        memset(best, 0, sz);
        msv_wr_u64(best - 16, MSV_ALLOC_MAGIC | (uint64_t)(msv_block_room(best) / 16U));
        msv_wr_u64(best - 8, (uint64_t)sz);
        return (uint64_t)(uintptr_t)best;
    }
    if (mem_pool_alloc_zero(rt->pool, room + 16U, 16U, &ptr) != ERR_OK) {
        g_errno_value = 12;
        return 0ULL;
    }
    msv_wr_u64((uint8_t *)ptr, MSV_ALLOC_MAGIC | (uint64_t)(room / 16U));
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
    if (msv_is_block(p)) {
        msv_wr_u64(p - 16, msv_rd_u64(p - 16) & MSV_ALLOC_UNITS);
        msv_wr_u64(p, (uint64_t)(uintptr_t)g_free_blocks);
        g_free_blocks = p;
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
    if (!msv_flush_files()) {
        w32_log(rt, "MSVCRT_EXIT a file could not be written\n");
    }
    if (rt != NULL) {
        rt->exited = 1;
        rt->exit_code = code;
    }
    win32_guest_exit(code);
}

static uint64_t msv_u_exit(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t code = (uint32_t)args[0];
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

static uint64_t msv_printf(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    return (uint64_t)(int64_t)msv_format_win64(
        rt, (uint64_t)(uintptr_t)&g_iob[1], (const char *)(uintptr_t)args[0], NULL,
        &args[1], WIN32_MAX_TRAMP_ARGS - 1U);
}

static uint64_t msv_vprintf(const uint64_t *args)
{
    win32_runtime_t *rt = win32_runtime_active();
    return (uint64_t)(int64_t)msv_format_win64(
        rt, (uint64_t)(uintptr_t)&g_iob[1], (const char *)(uintptr_t)args[0],
        (const uint8_t *)(uintptr_t)args[1], NULL, 0U);
}

/* sprintf is given no bound. Past this one it stops and says so. */
#define MSV_SPRINTF_CAP 65536U
static uint64_t msv_sprintf(const uint64_t *args)
{
    const int32_t n = msv_format_to_buffer(
        (char *)(uintptr_t)args[0], MSV_SPRINTF_CAP, (const char *)(uintptr_t)args[1], NULL,
        &args[2], WIN32_MAX_TRAMP_ARGS - 2U);
    if (n >= (int32_t)MSV_SPRINTF_CAP) {
        g_errno_value = 34;
        return (uint64_t)(int64_t)-1;
    }
    return (uint64_t)(int64_t)n;
}

static uint64_t msv_snprintf(const uint64_t *args)
{
    return (uint64_t)(int64_t)msv_format_to_buffer(
        (char *)(uintptr_t)args[0], (size_t)args[1], (const char *)(uintptr_t)args[2], NULL,
        &args[3], WIN32_MAX_TRAMP_ARGS - 3U);
}

static uint64_t msv_vsnprintf(const uint64_t *args)
{
    return (uint64_t)(int64_t)msv_format_to_buffer(
        (char *)(uintptr_t)args[0], (size_t)args[1], (const char *)(uintptr_t)args[2],
        (const uint8_t *)(uintptr_t)args[3], NULL, 0U);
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
    return g_lc_codepage;
}

static uint64_t msv_mb_cur_max_func(const uint64_t *args)
{
    (void)args;
    return (uint64_t)g_mb_cur_max;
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
    case 5:  msg = "Input/output error"; break;
    case 9:  msg = "Bad file descriptor"; break;
    case 12: msg = "Cannot allocate memory"; break;
    case 13: msg = "Permission denied"; break;
    case 17: msg = "File exists"; break;
    case 22: msg = "Invalid argument"; break;
    case 24: msg = "Too many open files"; break;
    case 27: msg = "File too large"; break;
    case 28: msg = "No space left on device"; break;
    case 34: msg = "Result too large"; break;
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
    if (!msv_is_block(p)) {
        g_errno_value = 22;
        return 0ULL;
    }
    if (size == 0U) {
        return msv_free(args);
    }
    if (size <= msv_block_room(p)) {
        msv_wr_u64(p - 8, (uint64_t)size);
        return args[0];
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
    (void)msv_free(args);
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
    /* Time since the program started; CLOCKS_PER_SEC is 1000 in MSVCRT. */
    return (uint64_t)(int64_t)(int32_t)(win32_guest_now_ms() - g_clock_start);
}

static uint64_t msv_time64(const uint64_t *args)
{
    /* The wall clock when the platform has one. */
    const win32_runtime_t *rt = win32_runtime_active();
    uint64_t ms = 0ULL;
    if (rt != NULL && rt->hooks != NULL && rt->hooks->unix_ms != NULL) ms = rt->hooks->unix_ms(rt->hooks->ctx);
    if (ms == 0ULL) ms = ++g_clock_ms;
    const int64_t sec = (int64_t)(ms / 1000ULL);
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

/* The disk, or NULL where files live in memory only. */
static const win32_platform_hooks_t *msv_disk(void)
{
    const win32_runtime_t *rt = win32_runtime_active();
    return (rt != NULL && rt->hooks != NULL && rt->hooks->file_write != NULL) ? rt->hooks : NULL;
}

/* The errno of a Win32 error from the file hooks. */
static int32_t msv_errno_of(uint32_t error)
{
    switch (error) {
    case WIN32_ERROR_FILE_NOT_FOUND:
    case WIN32_ERROR_PATH_NOT_FOUND: return 2;      /* ENOENT */
    case WIN32_ERROR_NOT_ENOUGH_MEMORY: return 27;  /* EFBIG: over the 64 KiB a file may have */
    case WIN32_ERROR_FILE_EXISTS:
    case WIN32_ERROR_ALREADY_EXISTS: return 17;     /* EEXIST */
    case WIN32_ERROR_DISK_FULL: return 28;          /* ENOSPC */
    case WIN32_ERROR_INVALID_NAME:
    case WIN32_ERROR_INVALID_PARAMETER: return 22;  /* EINVAL */
    case WIN32_ERROR_ACCESS_DENIED:
    case WIN32_ERROR_SHARING_VIOLATION:
    case WIN32_ERROR_NOT_SUPPORTED: return 13;      /* EACCES */
    default: return 5;                              /* EIO */
    }
}

/* Writes a changed file to the disk. 0, with errno set, when that failed. */
static int msv_vfile_store(msv_vfile_t *vf)
{
    const win32_platform_hooks_t *disk = msv_disk();
    size_t done = 0U;
    if (vf->streaming || !vf->dirty || disk == NULL) {
        return 1;
    }
    static const uint8_t empty = 0U;
    const uint8_t *src = (vf->data != NULL) ? vf->data : &empty;
    const uint32_t err = disk->file_write(disk->ctx, vf->name, 0ULL, src, vf->size,
                                          WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_TRUNC, &done);
    if (err != WIN32_ERROR_SUCCESS || done != vf->size) {
        g_errno_value = (err != WIN32_ERROR_SUCCESS) ? msv_errno_of(err) : 28;
        return 0;
    }
    vf->dirty = 0;
    return 1;
}

static int msv_flush_files(void)
{
    int good = 1;
    for (uint32_t i = 0U; i < MSV_VFS_FILES; ++i) {
        if (g_vfiles[i].used && !msv_vfile_store(&g_vfiles[i])) {
            good = 0;
        }
    }
    return good;
}

static int msv_vfile_open(const msv_vfile_t *vf)
{
    for (uint32_t i = 0U; i < MSV_MAX_OPEN; ++i) {
        if (g_open_files[i].open && &g_vfiles[g_open_files[i].vfile] == vf) {
            return 1;
        }
    }
    return 0;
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

static int msv_vfile_reserve(msv_vfile_t *vf, size_t need)
{
    if (need <= vf->cap) {
        return 1;
    }
    if (need > MSV_VFS_DATA_CAP) {
        return 0;
    }
    win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->pool == NULL) {
        return 0;
    }
    size_t cap = vf->cap ? vf->cap : 4096U;
    while (cap < need) {
        cap = (cap <= MSV_VFS_DATA_CAP / 2U) ? (cap * 2U) : MSV_VFS_DATA_CAP;
    }
    void *buf = NULL;
    if (mem_pool_alloc(rt->pool, cap, 16U, &buf) != ERR_OK) {
        if (cap == need) {
            return 0;
        }
        if (mem_pool_alloc(rt->pool, need, 16U, &buf) != ERR_OK) {
            return 0;
        }
        cap = need;
    }
    if (vf->size > 0U && vf->data != NULL) {
        memcpy(buf, vf->data, vf->size);
    }
    vf->data = (uint8_t *)buf;
    vf->cap = cap;
    return 1;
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
    if (vf->streaming) {
        const win32_platform_hooks_t *disk = msv_disk();
        size_t done = 0U;
        if (disk == NULL || disk->file_write(disk->ctx, vf->name, (uint64_t)o->pos, &ch, 1U,
                                             o->append ? WIN32_HOOK_WRITE_APPEND : 0U, &done) != WIN32_ERROR_SUCCESS ||
            done != 1U) {
            o->err = 1;
            g_errno_value = 28;
            return -1;
        }
        o->pos += 1U;
        if (o->pos > vf->size) vf->size = o->pos;
        return 1;
    }
    if (o->pos >= MSV_VFS_DATA_CAP || !msv_vfile_reserve(vf, o->pos + 1U)) {
        o->err = 1;
        g_errno_value = 28;
        return -1;
    }
    if (o->pos > vf->size) {
        memset(vf->data + vf->size, 0, o->pos - vf->size);
    }
    vf->data[o->pos++] = ch;
    if (o->pos > vf->size) {
        vf->size = o->pos;
    }
    vf->dirty = 1;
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
    const win32_runtime_t *rt = win32_runtime_active();
    const win32_platform_hooks_t *disk = msv_disk();
    msv_vfile_t *vf = msv_vfile_find(path);
    const int found = vf != NULL;
    uint32_t free_stream = 0U;
    while (free_stream < MSV_MAX_OPEN && g_open_files[free_stream].open) {
        ++free_stream;
    }
    if (free_stream == MSV_MAX_OPEN || (vf == NULL && (vf = msv_vfile_create(path)) == NULL)) {
        g_errno_value = 24;
        return 0ULL;
    }
    uint32_t err = WIN32_ERROR_SUCCESS;
    const int can_stream = (rt != NULL && rt->hooks != NULL && rt->hooks->file_read_at != NULL);
    if (can_stream) {
        vf->streaming = 1;
        vf->data = NULL;
        vf->cap = 0U;
        if (!found && (kind == 'r' || kind == 'a')) {
            win32_path_info_t info;
            if (rt->hooks->path_info != NULL) {
                err = rt->hooks->path_info(rt->hooks->ctx, path, &info);
                vf->size = (err == WIN32_ERROR_SUCCESS) ? (size_t)info.size : 0U;
            } else {
                uint8_t probe = 0U;
                size_t got = 0U;
                err = rt->hooks->file_read_at(rt->hooks->ctx, path, 0ULL, &probe, 0U, &got);
                vf->size = 0U;
            }
        }
    } else if (!found && (kind == 'r' || (kind == 'a' && disk != NULL))) {
        size_t got = 0U;
        size_t read_cap = 65536U;
        if (rt != NULL && rt->hooks != NULL && rt->hooks->path_info != NULL) {
            win32_path_info_t info;
            if (rt->hooks->path_info(rt->hooks->ctx, path, &info) == WIN32_ERROR_SUCCESS) {
                read_cap = (info.size < (uint64_t)MSV_VFS_DATA_CAP)
                         ? ((size_t)info.size + 1U) : (MSV_VFS_DATA_CAP + 1U);
            }
        }
        const size_t mark = (rt != NULL && rt->pool != NULL) ? mem_pool_mark(rt->pool) : 0U;
        if (read_cap > MSV_VFS_DATA_CAP) {
            err = WIN32_ERROR_NOT_ENOUGH_MEMORY;
        } else if (!msv_vfile_reserve(vf, read_cap)) {
            err = WIN32_ERROR_NOT_ENOUGH_MEMORY;
        } else {
            err = (rt != NULL && rt->hooks != NULL && rt->hooks->file_read != NULL)
                ? rt->hooks->file_read(rt->hooks->ctx, path, vf->data, read_cap, &got)
                : WIN32_ERROR_FILE_NOT_FOUND;
            if (err == WIN32_ERROR_SUCCESS && got > read_cap) {
                err = WIN32_ERROR_NOT_ENOUGH_MEMORY;
            }
        }
        if (err != WIN32_ERROR_SUCCESS && rt != NULL && rt->pool != NULL) {
            (void)mem_pool_rollback(rt->pool, mark);
            vf->data = NULL;
            vf->cap = 0U;
        }
        vf->size = (err == WIN32_ERROR_SUCCESS) ? got : 0U;
    }
    if (kind == 'w' && excl && found) {
        err = WIN32_ERROR_FILE_EXISTS;
    } else if (disk != NULL && (kind == 'w' || (kind == 'a' && err == WIN32_ERROR_FILE_NOT_FOUND))) {
        /* The file is there, and empty, as soon as it is opened. */
        size_t done = 0U;
        static const uint8_t empty = 0U;
        const uint8_t *src = (vf->data != NULL) ? vf->data : &empty;
        err = disk->file_write(disk->ctx, path, 0ULL, src, 0U,
                               WIN32_HOOK_WRITE_CREATE | (kind == 'w' ? WIN32_HOOK_WRITE_TRUNC : 0U) |
                                   (excl ? WIN32_HOOK_WRITE_EXCL : 0U), &done);
    }
    if (err != WIN32_ERROR_SUCCESS) {
        if (!found) {
            vf->used = 0;
        }
        g_errno_value = msv_errno_of(err);
        return 0ULL;
    }
    if (kind == 'w') {
        vf->size = 0U;
        vf->dirty = 0;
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
            o->native_obj_id = (rt != NULL && rt->hooks != NULL && rt->hooks->obj_open != NULL)
                ? rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_FILE, path, (uint64_t)vf->size)
                : 0U;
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
    msv_vfile_t *vf = &g_vfiles[o->vfile];
    const int good = !o->writable || msv_vfile_store(vf);
    const win32_runtime_t *rt = win32_runtime_active();
    if (o->native_obj_id != 0U && rt != NULL && rt->hooks != NULL && rt->hooks->obj_close != NULL) {
        rt->hooks->obj_close(rt->hooks->ctx, o->native_obj_id);
        o->native_obj_id = 0U;
    }
    o->open = 0;
    if (msv_disk() != NULL && !msv_vfile_open(vf)) {
        vf->used = 0;
        vf->dirty = 0;
    }
    return good ? 0ULL : (uint64_t)(int64_t)-1;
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
    if (vf->streaming) {
        const win32_runtime_t *rt = win32_runtime_active();
        uint8_t ch = 0U;
        size_t got = 0U;
        if (rt == NULL || rt->hooks == NULL || rt->hooks->file_read_at == NULL ||
            rt->hooks->file_read_at(rt->hooks->ctx, vf->name, (uint64_t)o->pos, &ch, 1U, &got) != WIN32_ERROR_SUCCESS ||
            got == 0U) {
            o->eof = 1;
            return -1;
        }
        o->pos += 1U;
        return (int32_t)ch;
    }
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
    msv_vfile_t *vf = &g_vfiles[o->vfile];
    if (vf->streaming) {
        const win32_runtime_t *rt = win32_runtime_active();
        if (o->pushback >= 0 && got < want) {
            dst[got++] = (uint8_t)o->pushback;
            o->pushback = -1;
        }
        if (got < want && rt != NULL && rt->hooks != NULL && rt->hooks->file_read_at != NULL) {
            size_t chunk = 0U;
            const uint32_t err = rt->hooks->file_read_at(
                rt->hooks->ctx, vf->name, (uint64_t)o->pos, dst + got, want - got, &chunk);
            if (err != WIN32_ERROR_SUCCESS) {
                o->err = 1;
            } else {
                o->pos += chunk;
                got += chunk;
                if (got < want) o->eof = 1;
            }
        }
        return (uint64_t)(got / size);
    }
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
    if (vf->streaming) {
        const win32_platform_hooks_t *disk = msv_disk();
        size_t done = 0U;
        const uint32_t err = (disk != NULL)
            ? disk->file_write(disk->ctx, vf->name, (uint64_t)o->pos, src, want,
                               o->append ? WIN32_HOOK_WRITE_APPEND : 0U, &done)
            : WIN32_ERROR_NOT_SUPPORTED;
        if (done > want) done = want;
        o->pos += done;
        if (o->pos > vf->size) vf->size = o->pos;
        if (err != WIN32_ERROR_SUCCESS || done < want) {
            o->err = 1;
            g_errno_value = (err != WIN32_ERROR_SUCCESS) ? msv_errno_of(err) : 28;
        }
        return (uint64_t)(done / size);
    }
    const size_t room = (o->pos < MSV_VFS_DATA_CAP)
        ? MSV_VFS_DATA_CAP - o->pos : 0U;
    if (want > room) {
        want = room;
        o->err = 1;
        g_errno_value = 28;
    }
    if (want == 0U) {
        return 0ULL;
    }
    if (!msv_vfile_reserve(vf, o->pos + want)) {
        o->err = 1;
        g_errno_value = 12;
        return 0ULL;
    }
    if (o->pos > vf->size) {
        memset(vf->data + vf->size, 0, o->pos - vf->size);
    }
    for (size_t i = 0U; i < want; ++i) {
        vf->data[o->pos + i] = src[i];
    }
    vf->dirty = 1;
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
    if (len == 0U) {
        msv_open_t *o = msv_open_from_ptr(args[1]);
        if (o != NULL) {
            if (!o->writable) {
                g_errno_value = 9;
                return (uint64_t)(int64_t)-1;
            }
            return 0ULL;
        }
        const int32_t fd = msv_stream_fd(args[1]);
        if (fd != 1 && fd != 2) {
            g_errno_value = 9;
            return (uint64_t)(int64_t)-1;
        }
        return 0ULL;
    }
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

/* A file that a stream has open is not removed (EACCES). */
static uint64_t msv_remove(const uint64_t *args)
{
    const char *path = (const char *)(uintptr_t)args[0];
    if (path == NULL || path[0] == '\0') {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    const win32_platform_hooks_t *disk = msv_disk();
    msv_vfile_t *vf = msv_vfile_find(path);
    if (vf != NULL && msv_vfile_open(vf)) {
        g_errno_value = 13;
        return (uint64_t)(int64_t)-1;
    }
    if (disk != NULL) {
        const uint32_t err = disk->file_delete != NULL ? disk->file_delete(disk->ctx, path)
                                                       : WIN32_ERROR_NOT_SUPPORTED;
        if (err != WIN32_ERROR_SUCCESS) {
            g_errno_value = msv_errno_of(err);
            return (uint64_t)(int64_t)-1;
        }
        return 0ULL;
    }
    if (vf == NULL) {
        g_errno_value = 2;
        return (uint64_t)(int64_t)-1;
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

static uint64_t msv_fflush(const uint64_t *args)
{
    if (args[0] == 0ULL) {
        return msv_flush_files() ? 0ULL : (uint64_t)(int64_t)-1;
    }
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o != NULL) {
        if (msv_vfile_store(&g_vfiles[o->vfile])) {
            return 0ULL;
        }
        o->err = 1;
        return (uint64_t)(int64_t)-1;
    }
    const int32_t fd = msv_stream_fd(args[0]);
    if (fd == 1 || fd == 2) {
        return 0ULL;
    }
    g_errno_value = 9;
    return (uint64_t)(int64_t)-1;
}

/* --- scanf family ---------------------------------------------------------
 * One engine reads from a string (sscanf) or a stream (scanf, fscanf) one
 * byte at a time, with at most one byte pushed back, which is all the
 * conversions need. Supported: %d %i %u %o %x %X %p %c %s %[set] %n %e %f %g
 * %E %G %a %%, a width, '*' suppression, and the size prefixes hh h l ll L
 * I32 I64 j z t. The result is the count of assigned conversions, or -1 when
 * input ends before the first one. */

typedef struct {
    const char *str;      /* sscanf source, or NULL for a stream */
    uint64_t    stream;
    size_t      consumed; /* bytes taken, for %n */
} msv_scan_src_t;

typedef struct {
    const uint64_t *arr;  /* register/stack varargs, or NULL */
    size_t          n;
    size_t          next;
    const uint8_t  *va;   /* a va_list, or NULL */
} msv_scan_args_t;

static int32_t msv_scan_get(msv_scan_src_t *s)
{
    int32_t c;
    if (s->str != NULL) {
        c = (*s->str != '\0') ? (int32_t)(uint8_t)*s->str++ : -1;
    } else {
        const uint64_t a[1] = { s->stream };
        c = (int32_t)(int64_t)msv_fgetc(a);
    }
    if (c >= 0) {
        ++s->consumed;
    }
    return c;
}

static void msv_scan_unget(msv_scan_src_t *s, int32_t c)
{
    if (c < 0) {
        return;
    }
    --s->consumed;
    if (s->str != NULL) {
        --s->str;
    } else {
        const uint64_t a[2] = { (uint64_t)(uint32_t)c, s->stream };
        (void)msv_ungetc(a);
    }
}

static void *msv_scan_next_ptr(msv_scan_args_t *a)
{
    uint64_t v = 0ULL;
    if (a->va != NULL) {
        const uint8_t *p = a->va + (a->next * 8U);
        for (uint32_t i = 0U; i < 8U; ++i) {
            v |= (uint64_t)p[i] << (8U * i);
        }
    } else if (a->arr != NULL && a->next < a->n) {
        v = a->arr[a->next];
    }
    ++a->next;
    return (void *)(uintptr_t)v;
}

static int msv_scan_isspace(int32_t c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static int msv_scan_digit_value(int32_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return 99;
}

enum { MSV_SZ_INT, MSV_SZ_CHAR, MSV_SZ_SHORT, MSV_SZ_LONG, MSV_SZ_LL, MSV_SZ_LDBL, MSV_SZ_PTR };

static void msv_scan_store_int(void *p, int size, uint64_t v)
{
    if (p == NULL) {
        return;
    }
    switch (size) {
        case MSV_SZ_CHAR:  *(uint8_t *)p = (uint8_t)v; break;
        case MSV_SZ_SHORT: *(uint16_t *)p = (uint16_t)v; break;
        case MSV_SZ_LL:
        case MSV_SZ_PTR:   *(uint64_t *)p = v; break;
        default:           *(uint32_t *)p = (uint32_t)v; break; /* int and Win64 long */
    }
}

/* IEEE double bits to float bits, round to nearest even. Done on integers so
 * the shim builds with -mgeneral-regs-only. */
static uint32_t msv_double_bits_to_float_bits(uint64_t d)
{
    const uint32_t sign = (uint32_t)(d >> 63) << 31;
    const int32_t exp = (int32_t)((d >> 52) & 0x7FFU);
    uint64_t mant = d & 0x000FFFFFFFFFFFFFULL;
    if (exp == 0x7FF) {
        return sign | 0x7F800000U | (mant != 0ULL ? 0x00400000U | (uint32_t)(mant >> 29) : 0U);
    }
    if (exp == 0 && mant == 0ULL) {
        return sign;
    }
    int32_t fexp = exp - 1023 + 127;
    uint64_t full = mant | (exp != 0 ? (1ULL << 52) : 0ULL);
    uint32_t shift = 29U;
    if (fexp <= 0) {
        const int32_t extra = 1 - fexp;
        if (extra > 30) {
            return sign;
        }
        shift += (uint32_t)extra;
        fexp = 0;
    }
    uint64_t m = full >> shift;
    const uint64_t rem = full & ((1ULL << shift) - 1ULL);
    const uint64_t half = 1ULL << (shift - 1U);
    if (rem > half || (rem == half && (m & 1ULL) != 0ULL)) {
        ++m;
    }
    if (fexp == 0) {
        /* Subnormal; rounding may carry into the smallest normal. */
        return sign | (uint32_t)m;
    }
    if (m >= (1ULL << 24)) {
        m >>= 1;
        ++fexp;
    }
    if (fexp >= 0xFF) {
        return sign | 0x7F800000U;
    }
    return sign | ((uint32_t)fexp << 23) | ((uint32_t)m & 0x007FFFFFU);
}

#define MSV_SCAN_NUM_CAP 128U

static int32_t msv_scan_core(msv_scan_src_t *src, const char *fmt, msv_scan_args_t *args)
{
    int32_t assigned = 0;
    int any_conversion = 0;
    if (fmt == NULL) {
        g_errno_value = 22;
        return -1;
    }
    const uint8_t *f = (const uint8_t *)fmt;
    while (*f != '\0') {
        if (msv_scan_isspace(*f)) {
            int32_t c;
            while (msv_scan_isspace(*f)) ++f;
            do { c = msv_scan_get(src); } while (msv_scan_isspace(c));
            msv_scan_unget(src, c);
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            const uint8_t want = *f;
            f += (*f == '%') ? 2U : 1U;
            int32_t c = msv_scan_get(src);
            if (want == '%') {
                while (msv_scan_isspace(c)) c = msv_scan_get(src);
            }
            if (c != (int32_t)want) {
                msv_scan_unget(src, c);
                return (c < 0 && !any_conversion) ? -1 : assigned;
            }
            continue;
        }
        ++f;
        int suppress = 0;
        if (*f == '*') { suppress = 1; ++f; }
        uint32_t width = 0U;
        while (*f >= '0' && *f <= '9') { width = width * 10U + (uint32_t)(*f - '0'); ++f; }
        int size = MSV_SZ_INT;
        if (f[0] == 'h' && f[1] == 'h') { size = MSV_SZ_CHAR; f += 2; }
        else if (f[0] == 'h') { size = MSV_SZ_SHORT; ++f; }
        else if (f[0] == 'l' && f[1] == 'l') { size = MSV_SZ_LL; f += 2; }
        else if (f[0] == 'l') { size = MSV_SZ_LONG; ++f; }
        else if (f[0] == 'L') { size = MSV_SZ_LDBL; ++f; }
        else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') { size = MSV_SZ_LL; f += 3; }
        else if (f[0] == 'I' && f[1] == '3' && f[2] == '2') { size = MSV_SZ_INT; f += 3; }
        else if (f[0] == 'I' || f[0] == 'j' || f[0] == 'z' || f[0] == 't') { size = MSV_SZ_PTR; ++f; }
        const uint8_t conv = *f;
        if (conv == '\0') {
            break;
        }
        ++f;

        if (conv == 'n') {
            if (!suppress) {
                msv_scan_store_int(msv_scan_next_ptr(args), size, (uint64_t)src->consumed);
            }
            continue;
        }

        int32_t c;
        if (conv != 'c' && conv != '[') {
            do { c = msv_scan_get(src); } while (msv_scan_isspace(c));
            if (c < 0) {
                return any_conversion ? assigned : -1;
            }
            msv_scan_unget(src, c);
        }

        if (conv == 'c' || conv == 's' || conv == '[') {
            uint8_t set[32];
            int invert = 0;
            if (conv == '[') {
                memset(set, 0, sizeof(set));
                if (*f == '^') { invert = 1; ++f; }
                if (*f == ']') { set[']' >> 3] |= (uint8_t)(1U << (']' & 7U)); ++f; }
                while (*f != '\0' && *f != ']') {
                    if (f[1] == '-' && f[2] != ']' && f[2] != '\0' && f[2] >= f[0]) {
                        for (uint32_t ch = f[0]; ch <= f[2]; ++ch) {
                            set[ch >> 3] |= (uint8_t)(1U << (ch & 7U));
                        }
                        f += 3;
                    } else {
                        set[*f >> 3] |= (uint8_t)(1U << (*f & 7U));
                        ++f;
                    }
                }
                if (*f != ']') {
                    return assigned;
                }
                ++f;
            }
            if (width == 0U) {
                width = (conv == 'c') ? 1U : 0xFFFFFFFFU;
            }
            char *dst = suppress ? NULL : (char *)msv_scan_next_ptr(args);
            uint32_t got = 0U;
            while (got < width) {
                c = msv_scan_get(src);
                if (c < 0) break;
                if (conv == 's' && msv_scan_isspace(c)) { msv_scan_unget(src, c); break; }
                if (conv == '[') {
                    const int in = (set[(uint32_t)c >> 3] >> ((uint32_t)c & 7U)) & 1U;
                    if (in == invert) { msv_scan_unget(src, c); break; }
                }
                if (dst != NULL) dst[got] = (char)c;
                ++got;
            }
            if (got == 0U || (conv == 'c' && got < width)) {
                return (c < 0 && !any_conversion) ? -1 : assigned;
            }
            if (dst != NULL && conv != 'c') dst[got] = '\0';
            any_conversion = 1;
            if (!suppress) ++assigned;
            continue;
        }

        char num[MSV_SCAN_NUM_CAP];
        uint32_t len = 0U;
        const uint32_t limit = (width == 0U || width > MSV_SCAN_NUM_CAP - 1U) ? MSV_SCAN_NUM_CAP - 1U : width;

        if (conv == 'e' || conv == 'f' || conv == 'g' || conv == 'E' || conv == 'G' || conv == 'a') {
            int digits = 0;
            int seen_dot = 0;
            int seen_exp = 0;
            c = msv_scan_get(src);
            if ((c == '+' || c == '-') && len < limit) { num[len++] = (char)c; c = msv_scan_get(src); }
            while (c >= 0 && len < limit) {
                if (c >= '0' && c <= '9') { digits = 1; }
                else if (c == '.' && !seen_dot && !seen_exp) { seen_dot = 1; }
                else if ((c == 'e' || c == 'E') && digits && !seen_exp) {
                    seen_exp = 1;
                    num[len++] = (char)c;
                    c = msv_scan_get(src);
                    if ((c == '+' || c == '-') && len < limit) { num[len++] = (char)c; c = msv_scan_get(src); }
                    continue;
                } else { break; }
                num[len++] = (char)c;
                c = msv_scan_get(src);
            }
            msv_scan_unget(src, c);
            if (!digits) {
                return assigned;
            }
            num[len] = '\0';
            const uint64_t a[1] = { (uint64_t)(uintptr_t)num };
            const uint64_t bits = msv_atof(a);
            if (!suppress) {
                void *p = msv_scan_next_ptr(args);
                if (p != NULL) {
                    if (size == MSV_SZ_LONG || size == MSV_SZ_LL || size == MSV_SZ_LDBL) {
                        *(uint64_t *)p = bits; /* long double is double on Win64 */
                    } else {
                        *(uint32_t *)p = msv_double_bits_to_float_bits(bits);
                    }
                }
                ++assigned;
            }
            any_conversion = 1;
            continue;
        }

        int base;
        switch (conv) {
            case 'd': base = 10; break;
            case 'i': base = 0;  break;
            case 'u': base = 10; break;
            case 'o': base = 8;  break;
            case 'x': case 'X': base = 16; break;
            case 'p': base = 16; size = MSV_SZ_PTR; break;
            default:
                return assigned;
        }
        c = msv_scan_get(src);
        if ((c == '+' || c == '-') && len < limit) { num[len++] = (char)c; c = msv_scan_get(src); }
        if (c == '0' && len < limit && (base == 0 || base == 16)) {
            num[len++] = '0';
            c = msv_scan_get(src);
            if ((c == 'x' || c == 'X') && len < limit) {
                num[len++] = (char)c;
                base = 16;
                c = msv_scan_get(src);
            } else if (base == 0) {
                base = 8;
            }
        } else if (base == 0) {
            base = 10;
        }
        int digits = (len > 0U && num[len - 1U] == '0') ? 1 : 0;
        while (c >= 0 && len < limit && msv_scan_digit_value(c) < base) {
            num[len++] = (char)c;
            digits = 1;
            c = msv_scan_get(src);
        }
        msv_scan_unget(src, c);
        if (!digits) {
            return assigned;
        }
        num[len] = '\0';
        int neg = 0;
        uint64_t v = 0ULL;
        int overflow = 0;
        (void)msv_strto_parse(num, NULL, base, UINT64_MAX, UINT64_MAX, &neg, &v, &overflow);
        if (neg) {
            v = (uint64_t)0 - v;
        }
        if (!suppress) {
            msv_scan_store_int(msv_scan_next_ptr(args), size, v);
            ++assigned;
        }
        any_conversion = 1;
    }
    return assigned;
}

static uint64_t msv_sscanf(const uint64_t *args)
{
    msv_scan_src_t src = { (const char *)(uintptr_t)args[0], 0ULL, 0U };
    if (src.str == NULL) {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    msv_scan_args_t va = { &args[2], WIN32_MAX_TRAMP_ARGS - 2U, 0U, NULL };
    return (uint64_t)(int64_t)msv_scan_core(&src, (const char *)(uintptr_t)args[1], &va);
}

static uint64_t msv_fscanf(const uint64_t *args)
{
    msv_scan_src_t src = { NULL, args[0], 0U };
    msv_scan_args_t va = { &args[2], WIN32_MAX_TRAMP_ARGS - 2U, 0U, NULL };
    return (uint64_t)(int64_t)msv_scan_core(&src, (const char *)(uintptr_t)args[1], &va);
}

static uint64_t msv_scanf(const uint64_t *args)
{
    msv_scan_src_t src = { NULL, (uint64_t)(uintptr_t)&g_iob[0], 0U };
    msv_scan_args_t va = { &args[1], WIN32_MAX_TRAMP_ARGS - 1U, 0U, NULL };
    return (uint64_t)(int64_t)msv_scan_core(&src, (const char *)(uintptr_t)args[0], &va);
}

static uint64_t msv_vsscanf(const uint64_t *args)
{
    msv_scan_src_t src = { (const char *)(uintptr_t)args[0], 0ULL, 0U };
    if (src.str == NULL) {
        g_errno_value = 22;
        return (uint64_t)(int64_t)-1;
    }
    msv_scan_args_t va = { NULL, 0U, 0U, (const uint8_t *)(uintptr_t)args[2] };
    return (uint64_t)(int64_t)msv_scan_core(&src, (const char *)(uintptr_t)args[1], &va);
}

static size_t msv_utf16_to_utf8(const uint16_t *src, char *dst, size_t cap)
{
    if (dst == NULL || cap == 0U) return 0U;
    size_t out = 0U;
    if (src != NULL) {
        for (size_t i = 0U; src[i] != 0U; ++i) {
            uint32_t cp = src[i];
            if (cp >= 0xD800U && cp <= 0xDBFFU && src[i + 1U] >= 0xDC00U && src[i + 1U] <= 0xDFFFU) {
                cp = 0x10000U + (((cp - 0xD800U) << 10) | ((uint32_t)src[i + 1U] - 0xDC00U));
                ++i;
            }
            if (cp < 0x80U) {
                if (out + 1U >= cap) break;
                dst[out++] = (char)cp;
            } else if (cp < 0x800U) {
                if (out + 2U >= cap) break;
                dst[out++] = (char)(0xC0U | (cp >> 6));
                dst[out++] = (char)(0x80U | (cp & 0x3FU));
            } else if (cp < 0x10000U) {
                if (out + 3U >= cap) break;
                dst[out++] = (char)(0xE0U | (cp >> 12));
                dst[out++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
                dst[out++] = (char)(0x80U | (cp & 0x3FU));
            } else {
                if (out + 4U >= cap) break;
                dst[out++] = (char)(0xF0U | (cp >> 18));
                dst[out++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
                dst[out++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
                dst[out++] = (char)(0x80U | (cp & 0x3FU));
            }
        }
    }
    dst[out] = '\0';
    return out;
}

static uint64_t msv_memchr(const uint64_t *args)
{
    const uint8_t *p = (const uint8_t *)(uintptr_t)args[0];
    const uint8_t c = (uint8_t)(args[1] & 0xFFULL);
    const size_t n = (size_t)args[2];
    if (p == NULL) return 0ULL;
    for (size_t i = 0U; i < n; ++i) {
        if (p[i] == c) return (uint64_t)(uintptr_t)(p + i);
    }
    return 0ULL;
}

static uint64_t msv_wfopen(const uint64_t *args)
{
    const uint16_t *wpath = (const uint16_t *)(uintptr_t)args[0];
    const uint16_t *wmode = (const uint16_t *)(uintptr_t)args[1];
    if (wpath == NULL || wmode == NULL) { g_errno_value = 22; return 0ULL; }
    char path[MSV_VFS_NAME_CAP];
    char mode[16];
    (void)msv_utf16_to_utf8(wpath, path, sizeof(path));
    (void)msv_utf16_to_utf8(wmode, mode, sizeof(mode));
    const uint64_t a[2] = { (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)mode };
    return msv_fopen(a);
}

static uint64_t msv_wremove(const uint64_t *args)
{
    const uint16_t *wpath = (const uint16_t *)(uintptr_t)args[0];
    if (wpath == NULL) { g_errno_value = 22; return (uint64_t)(int64_t)-1; }
    char path[MSV_VFS_NAME_CAP];
    (void)msv_utf16_to_utf8(wpath, path, sizeof(path));
    const uint64_t a[1] = { (uint64_t)(uintptr_t)path };
    return msv_remove(a);
}

static uint64_t msv_wopen(const uint64_t *args)
{
    const uint16_t *wpath = (const uint16_t *)(uintptr_t)args[0];
    const uint32_t oflag = (uint32_t)args[1];
    if (wpath == NULL) { g_errno_value = 22; return (uint64_t)(int64_t)-1; }
    char path[MSV_VFS_NAME_CAP];
    (void)msv_utf16_to_utf8(wpath, path, sizeof(path));
    char mode[8];
    size_t m = 0U;
    const uint32_t acc = oflag & 3U; /* _O_RDONLY=0, _O_WRONLY=1, _O_RDWR=2 */
    if ((oflag & 0x0008U) != 0U) { /* _O_APPEND */
        mode[m++] = 'a';
    } else if (acc == 0U) {
        mode[m++] = 'r';
    } else if ((oflag & 0x0100U) != 0U || (oflag & 0x0200U) != 0U) { /* _O_CREAT | _O_TRUNC */
        mode[m++] = 'w';
    } else {
        mode[m++] = 'r';
    }
    mode[m++] = 'b';
    if (acc == 2U) mode[m++] = '+';
    if ((oflag & 0x0400U) != 0U) mode[m++] = 'x'; /* _O_EXCL */
    mode[m] = '\0';
    const uint64_t a[2] = { (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)mode };
    const uint64_t fp = msv_fopen(a);
    if (fp == 0ULL) return (uint64_t)(int64_t)-1;
    msv_open_t *o = msv_open_from_ptr(fp);
    if (o != NULL) return (uint64_t)(int64_t)(3 + (int32_t)(o - g_open_files));
    return (uint64_t)(int64_t)msv_stream_fd(fp);
}

static uint64_t msv_fdopen(const uint64_t *args)
{
    const int32_t fd = (int32_t)args[0];
    if (fd >= 0 && fd <= 2) return (uint64_t)(uintptr_t)&g_iob[fd];
    if (fd >= 3 && (uint32_t)(fd - 3) < MSV_MAX_OPEN && g_open_files[fd - 3].open) {
        return (uint64_t)(uintptr_t)&g_open_files[fd - 3].file;
    }
    g_errno_value = 9;
    return 0ULL;
}

static uint64_t msv_close(const uint64_t *args)
{
    const int32_t fd = (int32_t)args[0];
    if (fd >= 3 && (uint32_t)(fd - 3) < MSV_MAX_OPEN && g_open_files[fd - 3].open) {
        const uint64_t a[1] = { (uint64_t)(uintptr_t)&g_open_files[fd - 3].file };
        return msv_fclose(a);
    }
    g_errno_value = 9;
    return (uint64_t)(int64_t)-1;
}

static uint64_t msv_fileno(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    if (o != NULL) return (uint64_t)(int64_t)(3 + (int32_t)(o - g_open_files));
    const int32_t fd = msv_stream_fd(args[0]);
    if (fd < 0) { g_errno_value = 9; return (uint64_t)(int64_t)-1; }
    return (uint64_t)(int64_t)fd;
}

static uint64_t msv_filelengthi64(const uint64_t *args)
{
    const int32_t fd = (int32_t)args[0];
    if (fd >= 3 && (uint32_t)(fd - 3) < MSV_MAX_OPEN && g_open_files[fd - 3].open) {
        return (uint64_t)g_vfiles[g_open_files[fd - 3].vfile].size;
    }
    g_errno_value = 9;
    return (uint64_t)(int64_t)-1;
}

static uint64_t msv_fgetpos(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    int64_t *pos = (int64_t *)(uintptr_t)args[1];
    if (o == NULL || pos == NULL) { g_errno_value = (pos == NULL) ? 22 : 9; return (uint64_t)(int64_t)-1; }
    *pos = (int64_t)(o->pos - ((o->pushback >= 0) ? 1U : 0U));
    return 0ULL;
}

static uint64_t msv_fsetpos(const uint64_t *args)
{
    msv_open_t *o = msv_open_from_ptr(args[0]);
    const int64_t *pos = (const int64_t *)(uintptr_t)args[1];
    if (o == NULL || pos == NULL || *pos < 0) { g_errno_value = 22; return (uint64_t)(int64_t)-1; }
    o->pos = (size_t)*pos;
    o->pushback = -1;
    o->eof = 0;
    return 0ULL;
}

static const win32_export_entry_t g_msvcrt_exports[] = {
    { "msvcrt.dll", "??2@YAPEAX_K@Z",       0U, 1U, msv_malloc },
    { "msvcrt.dll", "??3@YAXPEAX@Z",        0U, 1U, msv_free },
    { "msvcrt.dll", "__C_specific_handler", 0U, 4U, msv_C_specific_handler },
    { "msvcrt.dll", "___lc_codepage_func",  0U, 0U, msv_lc_codepage_func },
    { "msvcrt.dll", "___mb_cur_max_func",   0U, 0U, msv_mb_cur_max_func },
    { "msvcrt.dll", "__getmainargs",        0U, 5U, msv_getmainargs },
    { "msvcrt.dll", "__iob_func",           0U, 0U, msv_iob_func },
    { "msvcrt.dll", "__set_app_type",       0U, 1U, msv_set_app_type },
    { "msvcrt.dll", "__setusermatherr",     0U, 1U, msv_setusermatherr },
    { "msvcrt.dll", "_amsg_exit",           0U, 1U, msv_amsg_exit },
    { "msvcrt.dll", "_cexit",               0U, 0U, msv_cexit },
    { "msvcrt.dll", "_close",               0U, 1U, msv_close },
    { "msvcrt.dll", "_errno",               0U, 0U, msv_errno },
    { "msvcrt.dll", "_exit",                0U, 1U, msv_u_exit },
    { "msvcrt.dll", "_fdopen",              0U, 2U, msv_fdopen },
    { "msvcrt.dll", "_filelengthi64",       0U, 1U, msv_filelengthi64 },
    { "msvcrt.dll", "_fileno",              0U, 1U, msv_fileno },
    { "msvcrt.dll", "_initterm",            0U, 2U, msv_initterm },
    { "msvcrt.dll", "_onexit",              0U, 1U, msv_onexit },
    { "msvcrt.dll", "_strtoi64",            0U, 3U, msv_strtoi64 },
    { "msvcrt.dll", "_strtoui64",           0U, 3U, msv_strtoui64 },
    { "msvcrt.dll", "_time64",              0U, 1U, msv_time64 },
    { "msvcrt.dll", "_wfopen",              0U, 2U, msv_wfopen },
    { "msvcrt.dll", "_wopen",               0U, 3U, msv_wopen },
    { "msvcrt.dll", "_wremove",             0U, 1U, msv_wremove },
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
    { "msvcrt.dll", "fgetpos",              0U, 2U, msv_fgetpos },
    { "msvcrt.dll", "fgets",                0U, 3U, msv_fgets },
    { "msvcrt.dll", "fopen",                0U, 2U, msv_fopen },
    { "msvcrt.dll", "fprintf",              0U, 12U, msv_fprintf },
    { "msvcrt.dll", "fputc",                0U, 2U, msv_fputc },
    { "msvcrt.dll", "fputs",                0U, 2U, msv_fputs },
    { "msvcrt.dll", "fread",                0U, 4U, msv_fread },
    { "msvcrt.dll", "free",                 0U, 1U, msv_free },
    { "msvcrt.dll", "fscanf",               0U, 12U, msv_fscanf },
    { "msvcrt.dll", "fseek",                0U, 3U, msv_fseek },
    { "msvcrt.dll", "fsetpos",              0U, 2U, msv_fsetpos },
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
    { "msvcrt.dll", "memchr",               0U, 3U, msv_memchr },
    { "msvcrt.dll", "memcmp",               0U, 3U, msv_memcmp },
    { "msvcrt.dll", "memcpy",               0U, 3U, msv_memcpy },
    { "msvcrt.dll", "memset",               0U, 3U, msv_memset },
    { "msvcrt.dll", "printf",               0U, 12U, msv_printf },
    { "msvcrt.dll", "puts",                 0U, 1U, msv_puts },
    { "msvcrt.dll", "qsort",                0U, 4U, msv_qsort },
    { "msvcrt.dll", "rand",                 0U, 0U, msv_rand },
    { "msvcrt.dll", "realloc",              0U, 2U, msv_realloc },
    { "msvcrt.dll", "remove",               0U, 1U, msv_remove },
    { "msvcrt.dll", "rewind",               0U, 1U, msv_rewind },
    { "msvcrt.dll", "scanf",                0U, 12U, msv_scanf },
    { "msvcrt.dll", "signal",               0U, 2U, msv_signal },
    { "msvcrt.dll", "snprintf",             0U, 12U, msv_snprintf },
    { "msvcrt.dll", "sprintf",              0U, 12U, msv_sprintf },
    { "msvcrt.dll", "srand",                0U, 1U, msv_srand },
    { "msvcrt.dll", "sscanf",               0U, 12U, msv_sscanf },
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
    { "msvcrt.dll", "vprintf",              0U, 2U, msv_vprintf },
    { "msvcrt.dll", "vsnprintf",            0U, 4U, msv_vsnprintf },
    { "msvcrt.dll", "vsscanf",              0U, 3U, msv_vsscanf },
    { "msvcrt.dll", "wcslen",               0U, 1U, msv_wcslen },
};

const win32_export_entry_t *win32_msvcrt_exports(size_t *out_count)
{
    if (out_count != NULL) {
        *out_count = sizeof(g_msvcrt_exports) / sizeof(g_msvcrt_exports[0]);
    }
    return g_msvcrt_exports;
}
