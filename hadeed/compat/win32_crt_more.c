/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * More of msvcrt and kernel32: strings, characters, calendar time, and the
 * few calls bound straight to machine code (win32_trampoline.asm) because
 * they take floating-point arguments or save the caller's registers. */
#include "win32_internal.h"

#define ERANGE_ 34
#define WC(p) ((uint16_t *)(uintptr_t)(p))
#define CS(p) ((const char *)(uintptr_t)(p))

/* Another shim, by name: the C library's own calls build on each other. */
static uint64_t call(const char *name, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    size_t n = 0U;
    const win32_export_entry_t *t = win32_msvcrt_exports(&n);
    const uint64_t args[WIN32_MAX_TRAMP_ARGS] = { a, b, c, d };
    for (size_t i = 0U; i < n; ++i)
        if (w32_streq(t[i].proc_name, name)) return t[i].fn(args);
    return 0ULL;
}

static uint64_t stream(unsigned which) { return call("__iob_func", 0ULL, 0ULL, 0ULL, 0ULL) + which * 48U; }
static uint64_t signed32(int64_t v) { return (uint64_t)v; }

/* --- Strings --- */

static uint64_t c_memmove(const uint64_t *a)
{
    return (uint64_t)(uintptr_t)memmove((void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (size_t)a[2]);
}

static uint64_t c_strncpy(const uint64_t *a)
{
    char *d = (char *)(uintptr_t)a[0];
    size_t i = 0U;
    for (; i < (size_t)a[2] && CS(a[1])[i] != '\0'; ++i) d[i] = CS(a[1])[i];
    for (; i < (size_t)a[2]; ++i) d[i] = '\0';
    return a[0];
}

static uint64_t c_strcat(const uint64_t *a)
{
    char *d = (char *)(uintptr_t)a[0];
    size_t n = w32_strlen(d), i = 0U;
    do d[n + i] = CS(a[1])[i]; while (CS(a[1])[i++] != '\0');
    return a[0];
}

static int64_t compare_fold(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        const int x = (unsigned char)w32_tolower(a[i]), y = (unsigned char)w32_tolower(b[i]);
        if (x != y) return x - y;
        if (x == 0) return 0;
    }
    return 0;
}
static uint64_t c_stricmp(const uint64_t *a) { return signed32(compare_fold(CS(a[0]), CS(a[1]), SIZE_MAX)); }
static uint64_t c_strnicmp(const uint64_t *a) { return signed32(compare_fold(CS(a[0]), CS(a[1]), (size_t)a[2])); }

static uint64_t c_strdup(const uint64_t *a)
{
    if (a[0] == 0ULL) return 0ULL;
    const size_t n = w32_strlen(CS(a[0])) + 1U;
    const uint64_t p = call("malloc", n, 0ULL, 0ULL, 0ULL);
    if (p != 0ULL) memcpy((void *)(uintptr_t)p, (const void *)(uintptr_t)a[0], n);
    return p;
}

static uint64_t change_case(uint64_t s, char first, char last)
{
    for (char *p = (char *)(uintptr_t)s; *p != '\0'; ++p)
        if (*p >= first && *p <= last) *p = (char)(*p ^ 0x20);
    return s;
}
static uint64_t c_strlwr(const uint64_t *a) { return change_case(a[0], 'A', 'Z'); }
static uint64_t c_strupr(const uint64_t *a) { return change_case(a[0], 'a', 'z'); }

static uint64_t c_itoa(const uint64_t *a)
{
    char *d = (char *)(uintptr_t)a[1], digits[33];
    const uint32_t base = (uint32_t)a[2];
    uint32_t v = (uint32_t)a[0];
    size_t n = 0U;
    if (d == NULL) return 0ULL;
    if (base < 2U || base > 36U) { d[0] = '\0'; return a[1]; }
    if (base == 10U && (int32_t)v < 0) { *d++ = '-'; v = 0U - v; }
    do { digits[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % base]; v /= base; } while (v != 0U);
    while (n > 0U) *d++ = digits[--n];
    *d = '\0';
    return a[1];
}

static uint64_t c_wcscpy(const uint64_t *a)
{
    size_t i = 0U;
    do WC(a[0])[i] = WC(a[1])[i]; while (WC(a[1])[i++] != 0U);
    return a[0];
}
static uint64_t c_wcscat(const uint64_t *a)
{
    size_t n = 0U;
    while (WC(a[0])[n] != 0U) ++n;
    const uint64_t rest[2] = { a[0] + n * 2U, a[1] };
    (void)c_wcscpy(rest);
    return a[0];
}
static uint64_t c_wcscmp(const uint64_t *a)
{
    size_t i = 0U;
    while (WC(a[0])[i] != 0U && WC(a[0])[i] == WC(a[1])[i]) ++i;
    return signed32((int64_t)WC(a[0])[i] - WC(a[1])[i]);
}

/* --- Streams --- */

static uint64_t c_putchar(const uint64_t *a) { return call("fputc", a[0], stream(1U), 0ULL, 0ULL); }
static uint64_t c_putc(const uint64_t *a) { return call("fputc", a[0], a[1], 0ULL, 0ULL); }
static uint64_t c_getchar(const uint64_t *a) { (void)a; return call("fgetc", stream(0U), 0ULL, 0ULL, 0ULL); }

static uint64_t c_perror(const uint64_t *a)
{
    const uint64_t err = stream(2U), number = call("_errno", 0ULL, 0ULL, 0ULL, 0ULL);
    if (a[0] != 0ULL && CS(a[0])[0] != '\0') {
        (void)call("fputs", a[0], err, 0ULL, 0ULL);
        (void)call("fputs", (uint64_t)(uintptr_t)": ", err, 0ULL, 0ULL);
    }
    (void)call("fputs", call("strerror", number != 0ULL ? *(const uint32_t *)(uintptr_t)number : 0ULL, 0ULL, 0ULL, 0ULL), err, 0ULL, 0ULL);
    return call("fputs", (uint64_t)(uintptr_t)"\n", err, 0ULL, 0ULL);
}

/* Streams write through or buffer whole files as they are; a size or mode
 * asked for is accepted when it is a valid one, as the standard allows. */
static uint64_t c_setvbuf(const uint64_t *a)
{
    const uint32_t mode = (uint32_t)a[2];
    return a[0] != 0ULL && (mode == 0U || mode == 0x40U || mode == 4U) ? 0ULL : signed32(-1);
}

/* --- Calendar time --- */

typedef struct { int32_t sec, min, hour, mday, mon, year, wday, yday, isdst; } tm_t;
static tm_t g_tm;

static int64_t zone_seconds(void)
{
    const win32_runtime_t *rt = win32_runtime_active();
    return rt != NULL && rt->hooks != NULL && rt->hooks->zone_minutes != NULL ? (int64_t)rt->hooks->zone_minutes(rt->hooks->ctx) * 60 : 0;
}

/* Days since 1970-01-01 of a proleptic Gregorian date, and back. */
static int64_t days_from(int64_t y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static void split_time(int64_t t, tm_t *out)
{
    int64_t days = t / 86400, rest = t % 86400;
    if (rest < 0) { rest += 86400; --days; }
    out->sec = (int32_t)(rest % 60);
    out->min = (int32_t)(rest / 60 % 60);
    out->hour = (int32_t)(rest / 3600);
    out->wday = (int32_t)(((days + 4) % 7 + 7) % 7);
    const int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153, month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = yoe + era * 400 + (month <= 2);
    out->mday = (int32_t)(doy - (153 * mp + 2) / 5 + 1);
    out->mon = (int32_t)month - 1;
    out->year = (int32_t)(year - 1900);
    out->yday = (int32_t)(days - days_from(year, 1, 1));
    out->isdst = 0;
}

static uint64_t time_split(const uint64_t *a, int64_t shift)
{
    const int64_t *t = (const int64_t *)(uintptr_t)a[0];
    if (t == NULL || *t < 0 || *t > 32535215999LL) return 0ULL;   /* as msvcrt: 1970 to 3000 */
    split_time(*t + shift, &g_tm);
    return (uint64_t)(uintptr_t)&g_tm;
}
static uint64_t c_gmtime64(const uint64_t *a) { return time_split(a, 0); }
static uint64_t c_localtime64(const uint64_t *a) { return time_split(a, zone_seconds()); }

static uint64_t c_mktime64(const uint64_t *a)
{
    tm_t *tm = (tm_t *)(uintptr_t)a[0];
    if (tm == NULL) return signed32(-1);
    int64_t year = (int64_t)tm->year + 1900 + tm->mon / 12;
    int mon = tm->mon % 12;
    if (mon < 0) { mon += 12; --year; }
    const int64_t t = (days_from(year, mon + 1, 1) + tm->mday - 1) * 86400 + (int64_t)tm->hour * 3600 + (int64_t)tm->min * 60 + tm->sec;
    if (t - zone_seconds() < 0) return signed32(-1);
    split_time(t, tm);
    return signed32(t - zone_seconds());
}

static const char g_days[7][10] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char g_months[12][10] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                       "September", "October", "November", "December" };

typedef struct { char *to; size_t cap, n; } out_t;
static void put(out_t *o, char c) { if (o->n < o->cap) o->to[o->n] = c; ++o->n; }
static void put_text(out_t *o, const char *s, size_t most) { for (size_t i = 0U; i < most && s[i] != '\0'; ++i) put(o, s[i]); }
static void put_number(out_t *o, int64_t v, int width)
{
    char d[24];
    int n = 0;
    if (v < 0) { put(o, '-'); v = -v; }
    do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v != 0 && n < 20);
    while (n < width) d[n++] = '0';
    while (n > 0) put(o, d[--n]);
}

static void format_time(out_t *o, const char *f, const tm_t *t)
{
    const int day = (t->wday % 7 + 7) % 7, mon = (t->mon % 12 + 12) % 12, h12 = t->hour % 12 == 0 ? 12 : t->hour % 12;
    for (; *f != '\0'; ++f) {
        if (*f != '%') { put(o, *f); continue; }
        if (*++f == '#') ++f;
        switch (*f) {
        case 'a': put_text(o, g_days[day], 3U); break;
        case 'A': put_text(o, g_days[day], 10U); break;
        case 'b': put_text(o, g_months[mon], 3U); break;
        case 'B': put_text(o, g_months[mon], 10U); break;
        case 'c': format_time(o, "%m/%d/%y %H:%M:%S", t); break;
        case 'd': put_number(o, t->mday, 2); break;
        case 'H': put_number(o, t->hour, 2); break;
        case 'I': put_number(o, h12, 2); break;
        case 'j': put_number(o, t->yday + 1, 3); break;
        case 'm': put_number(o, t->mon + 1, 2); break;
        case 'M': put_number(o, t->min, 2); break;
        case 'p': put_text(o, t->hour < 12 ? "AM" : "PM", 2U); break;
        case 'S': put_number(o, t->sec, 2); break;
        case 'U': put_number(o, (t->yday + 7 - t->wday) / 7, 2); break;
        case 'w': put_number(o, t->wday, 1); break;
        case 'W': put_number(o, (t->yday + 7 - (t->wday + 6) % 7) / 7, 2); break;
        case 'x': format_time(o, "%m/%d/%y", t); break;
        case 'X': format_time(o, "%H:%M:%S", t); break;
        case 'y': put_number(o, ((t->year % 100) + 100) % 100, 2); break;
        case 'Y': put_number(o, (int64_t)t->year + 1900, 4); break;
        case 'z': case 'Z': {
            const int64_t z = zone_seconds() / 60, v = z < 0 ? -z : z;
            put(o, z < 0 ? '-' : '+');
            put_number(o, v / 60 * 100 + v % 60, 4);
            break;
        }
        case '%': put(o, '%'); break;
        case '\0': return;
        default: break;
        }
    }
}

static uint64_t c_strftime(const uint64_t *a)
{
    out_t o = { (char *)(uintptr_t)a[0], (size_t)a[1], 0U };
    if (a[0] == 0ULL || a[1] == 0ULL || a[2] == 0ULL || a[3] == 0ULL) return 0ULL;
    format_time(&o, CS(a[2]), (const tm_t *)(uintptr_t)a[3]);
    if (o.n >= o.cap) {
        const uint64_t e = call("_errno", 0ULL, 0ULL, 0ULL, 0ULL);
        if (e != 0ULL) *(int32_t *)(uintptr_t)e = ERANGE_;
        o.to[0] = '\0';
        return 0ULL;
    }
    o.to[o.n] = '\0';
    return o.n;
}

static uint64_t ascii_time(const tm_t *t)
{
    static char text[32];
    out_t o = { text, sizeof text - 1U, 0U };
    format_time(&o, "%a %b %d %H:%M:%S %Y\n", t);
    text[o.n < sizeof text ? o.n : sizeof text - 1U] = '\0';
    return (uint64_t)(uintptr_t)text;
}
static uint64_t c_asctime(const uint64_t *a) { return a[0] != 0ULL ? ascii_time((const tm_t *)(uintptr_t)a[0]) : 0ULL; }
static uint64_t c_ctime64(const uint64_t *a) { return c_localtime64(a) != 0ULL ? ascii_time(&g_tm) : 0ULL; }

/* --- kernel32 --- */

static uint64_t system_time(uint64_t to, int64_t shift)
{
    const win32_runtime_t *rt = win32_runtime_active();
    uint16_t *s = WC(to);
    uint64_t ms = 0ULL;
    tm_t t;
    if (rt != NULL && rt->hooks != NULL && rt->hooks->unix_ms != NULL) ms = rt->hooks->unix_ms(rt->hooks->ctx);
    if (ms == 0ULL) ms = win32_guest_now_ms();
    if (s == NULL) return 0ULL;
    split_time((int64_t)(ms / 1000ULL) + shift, &t);
    s[0] = (uint16_t)(t.year + 1900);
    s[1] = (uint16_t)(t.mon + 1);
    s[2] = (uint16_t)t.wday;
    s[3] = (uint16_t)t.mday;
    s[4] = (uint16_t)t.hour;
    s[5] = (uint16_t)t.min;
    s[6] = (uint16_t)t.sec;
    s[7] = (uint16_t)(ms % 1000ULL);
    return 0ULL;
}
static uint64_t k_GetSystemTime(const uint64_t *a) { return system_time(a[0], 0); }
static uint64_t k_GetLocalTime(const uint64_t *a) { return system_time(a[0], zone_seconds()); }

static uint64_t k_MulDiv(const uint64_t *a)
{
    const int64_t p = (int64_t)(int32_t)a[0] * (int32_t)a[1], d = (int32_t)a[2];
    if (d == 0) return 0xFFFFFFFFULL;
    const uint64_t up = p < 0 ? 0ULL - (uint64_t)p : (uint64_t)p, ud = d < 0 ? 0ULL - (uint64_t)d : (uint64_t)d;
    const uint64_t q = (up + ud / 2U) / ud;
    if (q > 0x7FFFFFFFULL) return 0xFFFFFFFFULL;
    return (uint32_t)((p < 0) != (d < 0) ? 0U - (uint32_t)q : (uint32_t)q);
}

static uint64_t k_OutputDebugStringA(const uint64_t *a)
{
    const win32_runtime_t *rt = win32_runtime_active();
    if (a[0] == 0ULL) return 0ULL;
    w32_log(rt, "WIN32_DEBUG ");
    w32_log(rt, CS(a[0]));
    w32_log(rt, "\n");
    return 0ULL;
}

static const win32_export_entry_t g_exports[] = {
    { "msvcrt.dll", "_ctime64",           0U,  1U, c_ctime64 },
    { "msvcrt.dll", "_gmtime64",          0U,  1U, c_gmtime64 },
    { "msvcrt.dll", "_itoa",              0U,  3U, c_itoa },
    { "msvcrt.dll", "_localtime64",       0U,  1U, c_localtime64 },
    { "msvcrt.dll", "_mktime64",          0U,  1U, c_mktime64 },
    { "msvcrt.dll", "_strdup",            0U,  1U, c_strdup },
    { "msvcrt.dll", "_stricmp",           0U,  2U, c_stricmp },
    { "msvcrt.dll", "_strlwr",            0U,  1U, c_strlwr },
    { "msvcrt.dll", "_strnicmp",          0U,  3U, c_strnicmp },
    { "msvcrt.dll", "_strupr",            0U,  1U, c_strupr },
    { "msvcrt.dll", "asctime",            0U,  1U, c_asctime },
    { "msvcrt.dll", "getchar",            0U,  0U, c_getchar },
    { "msvcrt.dll", "memmove",            0U,  3U, c_memmove },
    { "msvcrt.dll", "perror",             0U,  1U, c_perror },
    { "msvcrt.dll", "putc",               0U,  2U, c_putc },
    { "msvcrt.dll", "putchar",            0U,  1U, c_putchar },
    { "msvcrt.dll", "setvbuf",            0U,  4U, c_setvbuf },
    { "msvcrt.dll", "strcat",             0U,  2U, c_strcat },
    { "msvcrt.dll", "strftime",           0U,  4U, c_strftime },
    { "msvcrt.dll", "strncpy",            0U,  3U, c_strncpy },
    { "msvcrt.dll", "wcscat",             0U,  2U, c_wcscat },
    { "msvcrt.dll", "wcscmp",             0U,  2U, c_wcscmp },
    { "msvcrt.dll", "wcscpy",             0U,  2U, c_wcscpy },
    { "kernel32.dll", "GetLocalTime",       0U,  1U, k_GetLocalTime },
    { "kernel32.dll", "GetSystemTime",      0U,  1U, k_GetSystemTime },
    { "kernel32.dll", "MulDiv",             0U,  3U, k_MulDiv },
    { "kernel32.dll", "OutputDebugStringA", 0U,  1U, k_OutputDebugStringA },
};

const win32_export_entry_t *win32_more_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_exports / sizeof g_exports[0];
    return g_exports;
}

/* Machine code the guest calls directly. */
extern const uint8_t win32_native_setjmp[], win32_native_longjmp[], win32_native_ceil[], win32_native_floor[],
                     win32_native_sqrt[], win32_native_sin[], win32_native_cos[], win32_native_tan[], win32_native_atan[],
                     win32_native_atan2[], win32_native_log[], win32_native_log10[], win32_native_fmod[], win32_native_fabs[];

const void *win32_native_export(const char *dll_name, const char *func_name)
{
    static const struct { const char *name; const uint8_t *code; } table[] = {
        { "_setjmp", win32_native_setjmp }, { "longjmp", win32_native_longjmp }, { "ceil", win32_native_ceil },
        { "floor", win32_native_floor }, { "sqrt", win32_native_sqrt }, { "sin", win32_native_sin },
        { "cos", win32_native_cos }, { "tan", win32_native_tan }, { "atan", win32_native_atan },
        { "atan2", win32_native_atan2 }, { "log", win32_native_log }, { "log10", win32_native_log10 },
        { "fmod", win32_native_fmod }, { "fabs", win32_native_fabs },
    };
    if (func_name == NULL || !w32_strieq(dll_name, "msvcrt.dll")) return NULL;
    for (size_t i = 0U; i < sizeof table / sizeof table[0]; ++i)
        if (w32_streq(table[i].name, func_name)) return table[i].code;
    return NULL;
}
