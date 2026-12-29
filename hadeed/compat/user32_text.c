/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Text in and out of a Win32 guest, and wsprintf. */
#include "user32_internal.h"

#define FORMAT_BYTES 4096U
/* wsprintf writes at most 1024 characters, its terminator included. */
#define WSPRINTF_UNITS 1024U

size_t u32_utf8_next(const char *s)
{
    if (s[0] == '\0') return 0U;
    size_t n = 1U;
    while (((unsigned char)s[n] & 0xC0U) == 0x80U && n < 4U) ++n;
    return n;
}

static size_t put_utf8(char *dst, size_t room, uint32_t cp)
{
    char b[4];
    size_t n = 0U;
    if (cp < 0x80U) {
        b[n++] = (char)cp;
    } else if (cp < 0x800U) {
        b[n++] = (char)(0xC0U | (cp >> 6));
        b[n++] = (char)(0x80U | (cp & 0x3FU));
    } else if (cp < 0x10000U) {
        b[n++] = (char)(0xE0U | (cp >> 12));
        b[n++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        b[n++] = (char)(0x80U | (cp & 0x3FU));
    } else {
        b[n++] = (char)(0xF0U | (cp >> 18));
        b[n++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
        b[n++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        b[n++] = (char)(0x80U | (cp & 0x3FU));
    }
    if (n > room) return 0U;
    for (size_t i = 0U; i < n; ++i) dst[i] = b[i];
    return n;
}

static uint32_t get_utf8(const char *s, size_t *used)
{
    const unsigned char c = (unsigned char)s[0];
    const size_t n = u32_utf8_next(s);
    const size_t want = c < 0x80U ? 1U : (c & 0xE0U) == 0xC0U ? 2U : (c & 0xF0U) == 0xE0U ? 3U
                      : (c & 0xF8U) == 0xF0U ? 4U : 0U;
    *used = n;
    if (want == 0U || want != n) return 0xFFFDU;
    if (n == 1U) return c;
    uint32_t cp = c & (0x7FU >> n);
    for (size_t i = 1U; i < n; ++i) cp = (cp << 6) | ((unsigned char)s[i] & 0x3FU);
    return cp > 0x10FFFFU ? 0xFFFDU : cp;
}

size_t u32_text_in(uint64_t src, int wide, int64_t count, char *dst, size_t cap)
{
    size_t n = 0U;
    if (cap == 0U) return 0U;
    dst[0] = '\0';
    if (src == 0ULL) return 0U;
    if (!wide) {
        const char *s = (const char *)(uintptr_t)src;
        size_t have = 0U;
        while ((count < 0 || (int64_t)have < count) && s[have] != '\0' && have + 1U < cap) ++have;
        /* Never cut a character in two. */
        if ((count < 0 || (int64_t)have < count) && s[have] != '\0')
            while (have > 0U && ((unsigned char)s[have] & 0xC0U) == 0x80U) --have;
        for (n = 0U; n < have; ++n) dst[n] = s[n];
        dst[n] = '\0';
        return n;
    }
    const uint16_t *s = (const uint16_t *)(uintptr_t)src;
    for (int64_t i = 0; count < 0 || i < count; ++i) {
        uint32_t cp = s[i];
        if (cp == 0U) break;
        if (cp >= 0xD800U && cp < 0xDC00U && (count < 0 || i + 1 < count) && s[i + 1] >= 0xDC00U && s[i + 1] < 0xE000U) {
            cp = 0x10000U + ((cp - 0xD800U) << 10) + (s[++i] - 0xDC00U);
        } else if (cp >= 0xD800U && cp < 0xE000U) {
            cp = 0xFFFDU;
        }
        const size_t took = put_utf8(dst + n, cap - 1U - n, cp);
        if (took == 0U) break;
        n += took;
    }
    dst[n] = '\0';
    return n;
}

size_t u32_text_units(const char *utf8, int wide)
{
    if (!wide) return w32_strlen(utf8);
    size_t units = 0U;
    for (size_t used; utf8[0] != '\0'; utf8 += used) units += get_utf8(utf8, &used) >= 0x10000U ? 2U : 1U;
    return units;
}

size_t u32_text_out(uint64_t dst, int wide, size_t cap, const char *utf8)
{
    size_t n = 0U;
    if (dst == 0ULL || cap == 0U) return 0U;
    if (!wide) {
        char *d = (char *)(uintptr_t)dst;
        for (size_t used; (used = u32_utf8_next(utf8)) != 0U && n + used < cap; utf8 += used)
            for (size_t i = 0U; i < used; ++i) d[n++] = utf8[i];
        d[n] = '\0';
        return n;
    }
    uint16_t *d = (uint16_t *)(uintptr_t)dst;
    for (size_t used; utf8[0] != '\0'; utf8 += used) {
        const uint32_t cp = get_utf8(utf8, &used);
        if (n + (cp >= 0x10000U ? 2U : 1U) >= cap) break;
        if (cp >= 0x10000U) {
            d[n++] = (uint16_t)(0xD800U + ((cp - 0x10000U) >> 10));
            d[n++] = (uint16_t)(0xDC00U + ((cp - 0x10000U) & 0x3FFU));
        } else {
            d[n++] = (uint16_t)cp;
        }
    }
    d[n] = 0U;
    return n;
}

static uint32_t fmt_unit(uint64_t fmt, int wide, size_t i)
{
    return wide ? ((const uint16_t *)(uintptr_t)fmt)[i] : (uint32_t)((const uint8_t *)(uintptr_t)fmt)[i];
}

/* wsprintf's language: %% %c %C %d %i %u %x %X %p %s %S with - # 0 width
 * .precision and h l w I64 ll. Output is UTF-8. */
int64_t u32_format(char *dst, size_t cap, uint64_t fmt, int wide, const uint64_t *args, size_t nargs)
{
    static char piece[FORMAT_BYTES];
    static char literal[FORMAT_BYTES];
    size_t n = 0U, arg = 0U, i = 0U;
    if (fmt == 0ULL || cap == 0U) return -1;
    for (;;) {
        size_t run = 0U;
        while (fmt_unit(fmt, wide, i + run) != 0U && fmt_unit(fmt, wide, i + run) != '%') ++run;
        if (run != 0U) {
            const size_t bytes = u32_text_in(fmt + i * (wide ? 2U : 1U), wide, (int64_t)run, literal, sizeof literal);
            for (size_t k = 0U; k < bytes && n + 1U < cap; ++k) dst[n++] = literal[k];
            i += run;
        }
        if (fmt_unit(fmt, wide, i) == 0U) break;
        ++i;
        int left = 0, alt = 0, zero = 0, size64 = 0, narrow = 0, want_wide = 0;
        size_t width = 0U, prec = 0U;
        int has_prec = 0;
        for (;; ++i) {
            const uint32_t c = fmt_unit(fmt, wide, i);
            if (c == '-') left = 1;
            else if (c == '#') alt = 1;
            else if (c == '0') zero = 1;
            else break;
        }
        for (uint32_t c; (c = fmt_unit(fmt, wide, i)) >= '0' && c <= '9' && width < 1000U; ++i) width = width * 10U + (c - '0');
        if (fmt_unit(fmt, wide, i) == '.') {
            has_prec = 1;
            ++i;
            for (uint32_t c; (c = fmt_unit(fmt, wide, i)) >= '0' && c <= '9' && prec < 1000U; ++i) prec = prec * 10U + (c - '0');
        }
        for (;; ++i) {
            const uint32_t c = fmt_unit(fmt, wide, i);
            if (c == 'h') narrow = 1;
            else if (c == 'w') want_wide = 1;
            else if (c == 'l') { if (want_wide) size64 = 1; want_wide = 1; }
            else if (c == 'I' && fmt_unit(fmt, wide, i + 1U) == '6' && fmt_unit(fmt, wide, i + 2U) == '4') { size64 = 1; i += 2U; }
            else break;
        }
        const uint32_t type = fmt_unit(fmt, wide, i);
        if (type == 0U) break;
        ++i;
        piece[0] = '\0';
        size_t plen = 0U;
        int number = 0;
        if (type == '%') {
            piece[0] = '%';
            plen = 1U;
        } else if (type == 'c' || type == 'C' || type == 's' || type == 'S') {
            if (arg >= nargs) return -1;
            const uint64_t v = args[arg++];
            const int other = type == 'C' || type == 'S';
            const int as_wide = narrow ? 0 : want_wide ? 1 : other ? !wide : wide;
            if (type == 'c' || type == 'C') {
                const uint16_t unit = as_wide ? (uint16_t)v : (uint16_t)(uint8_t)v;
                plen = put_utf8(piece, sizeof piece - 1U, unit >= 0xD800U && unit < 0xE000U ? 0xFFFDU : unit);
            } else if (v == 0ULL) {
                plen = w32_strlcpy(piece, "(null)", sizeof piece);
            } else {
                plen = u32_text_in(v, as_wide, has_prec ? (int64_t)prec : -1, piece, sizeof piece);
            }
        } else if (type == 'd' || type == 'i' || type == 'u' || type == 'x' || type == 'X' || type == 'p') {
            if (arg >= nargs) return -1;
            uint64_t v = args[arg++];
            char digits[32], sign = 0;
            size_t nd = 0U;
            const unsigned base = type == 'd' || type == 'i' || type == 'u' ? 10U : 16U;
            if (type == 'p') { size64 = 1; has_prec = 1; prec = 16U; }
            if (type == 'd' || type == 'i') {
                const int64_t s = size64 ? (int64_t)v : (int64_t)(int32_t)(uint32_t)v;
                sign = s < 0 ? '-' : 0;
                v = s < 0 ? 0ULL - (uint64_t)s : (uint64_t)s;
            } else if (!size64) {
                v = (uint32_t)v;
            }
            const char *const set = type == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            do { digits[nd++] = set[v % base]; v /= base; } while (v != 0ULL);
            if (sign) piece[plen++] = sign;
            if (alt && base == 16U) { piece[plen++] = '0'; piece[plen++] = type == 'x' ? 'x' : 'X'; }
            size_t want = has_prec ? prec : 0U;
            if (zero && !left && !has_prec && width > plen) want = width - plen;
            while (want > nd && plen + nd + 1U < sizeof piece) { piece[plen++] = '0'; --want; }
            while (nd > 0U) piece[plen++] = digits[--nd];
            number = 1;
        } else {
            /* Not a conversion: Windows copies the character. */
            plen = put_utf8(piece, sizeof piece - 1U, type);
        }
        piece[plen] = '\0';
        size_t chars = 0U;
        for (size_t k = 0U; k < plen; k += u32_utf8_next(piece + k)) ++chars;
        const size_t pad = width > chars ? width - chars : 0U;
        const char fill = zero && !left && !number ? '0' : ' ';
        for (size_t k = 0U; !left && k < pad && n + 1U < cap; ++k) dst[n++] = fill;
        for (size_t k = 0U; k < plen && n + 1U < cap; ++k) dst[n++] = piece[k];
        for (size_t k = 0U; left && k < pad && n + 1U < cap; ++k) dst[n++] = ' ';
    }
    dst[n] = '\0';
    return (int64_t)n;
}

static uint64_t format_out(uint64_t dst, uint64_t fmt, int wide, const uint64_t *args, size_t nargs)
{
    static char out[FORMAT_BYTES];
    if (dst == 0ULL || u32_format(out, sizeof out, fmt, wide, args, nargs) < 0) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    return (uint64_t)u32_text_out(dst, wide, WSPRINTF_UNITS, out);
}

static uint64_t t_wsprintfA(const uint64_t *a) { return format_out(a[0], a[1], 0, a + 2, WIN32_MAX_TRAMP_ARGS - 2U); }
static uint64_t t_wsprintfW(const uint64_t *a) { return format_out(a[0], a[1], 1, a + 2, WIN32_MAX_TRAMP_ARGS - 2U); }
/* A va_list is a pointer to 8-byte slots on x64. */
static uint64_t t_wvsprintfA(const uint64_t *a) { return format_out(a[0], a[1], 0, (const uint64_t *)(uintptr_t)a[2], 64U); }
static uint64_t t_wvsprintfW(const uint64_t *a) { return format_out(a[0], a[1], 1, (const uint64_t *)(uintptr_t)a[2], 64U); }

static const win32_export_entry_t g_text_exports[] = {
    { "user32.dll", "wsprintfA",  0U, 16U, t_wsprintfA },
    { "user32.dll", "wsprintfW",  0U, 16U, t_wsprintfW },
    { "user32.dll", "wvsprintfA", 0U,  3U, t_wvsprintfA },
    { "user32.dll", "wvsprintfW", 0U,  3U, t_wvsprintfW },
};

const win32_export_entry_t *win32_user32_text_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_text_exports / sizeof g_text_exports[0];
    return g_text_exports;
}
