/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * SHLWAPI.dll: string, path and URL helpers. Paths are at most MAX_PATH
 * characters with the terminator, as the callers' buffers are. */
#include "win32_internal.h"

#define MAX_PATH_ 260U
#define S_OK_           0ULL
#define E_NOTIMPL_      0x80004001ULL
#define E_INVALIDARG_   0x80070057ULL
#define E_POINTER_      0x80004003ULL

#define W(v)  ((uint16_t *)(uintptr_t)(v))
#define CW(v) ((const uint16_t *)(uintptr_t)(v))
#define A(v)  ((char *)(uintptr_t)(v))
#define CA(v) ((const char *)(uintptr_t)(v))
#define RET(p) ((uint64_t)(uintptr_t)(p))

static size_t wlen(const uint16_t *s)
{
    size_t n = 0U;
    if (s != NULL) while (s[n] != 0U) ++n;
    return n;
}

/* Simple case folding: ASCII, Latin-1, Greek and Cyrillic capitals. */
static uint16_t wfold(uint16_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0U && c <= 0xDEU && c != 0xD7U) ||
        (c >= 0x391U && c <= 0x3A9U && c != 0x3A2U) || (c >= 0x410U && c <= 0x42FU))
        return (uint16_t)(c + 32U);
    if (c >= 0x400U && c <= 0x40FU) return (uint16_t)(c + 80U);
    return c;
}

static int is_sep(uint16_t c) { return c == '\\' || c == '/'; }
static int is_letter(uint16_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static int64_t wcompare(const uint16_t *a, const uint16_t *b, size_t n, int fold)
{
    if (a == NULL || b == NULL) return (a != NULL) - (b != NULL);
    for (size_t i = 0U; i < n; ++i) {
        const int x = fold ? wfold(a[i]) : a[i], y = fold ? wfold(b[i]) : b[i];
        if (x != y) return x < y ? -1 : 1;
        if (x == 0) return 0;
    }
    return 0;
}

static int64_t acompare(const char *a, const char *b, size_t n, int fold)
{
    if (a == NULL || b == NULL) return (a != NULL) - (b != NULL);
    for (size_t i = 0U; i < n; ++i) {
        const int x = (unsigned char)(fold ? w32_tolower(a[i]) : a[i]);
        const int y = (unsigned char)(fold ? w32_tolower(b[i]) : b[i]);
        if (x != y) return x < y ? -1 : 1;
        if (x == 0) return 0;
    }
    return 0;
}

static size_t count_arg(uint64_t v) { return (int32_t)v > 0 ? (size_t)(int32_t)v : 0U; }

/* Copies with truncation; returns the characters written. */
static size_t wcopy(uint16_t *d, const uint16_t *s, size_t cap)
{
    size_t i = 0U;
    if (d == NULL || cap == 0U) return 0U;
    if (s != NULL) for (; i + 1U < cap && s[i] != 0U; ++i) d[i] = s[i];
    d[i] = 0U;
    return i;
}

/* --- Strings --- */

static uint64_t sh_StrCmpW(const uint64_t *a) { return (uint64_t)wcompare(CW(a[0]), CW(a[1]), SIZE_MAX, 0); }
static uint64_t sh_StrCmpIW(const uint64_t *a) { return (uint64_t)wcompare(CW(a[0]), CW(a[1]), SIZE_MAX, 1); }
static uint64_t sh_StrCmpNIW(const uint64_t *a) { return (uint64_t)wcompare(CW(a[0]), CW(a[1]), count_arg(a[2]), 1); }
static uint64_t sh_StrCmpNA(const uint64_t *a) { return (uint64_t)acompare(CA(a[0]), CA(a[1]), count_arg(a[2]), 0); }
static uint64_t sh_StrCmpNIA(const uint64_t *a) { return (uint64_t)acompare(CA(a[0]), CA(a[1]), count_arg(a[2]), 1); }

static uint64_t wfind_char(const uint16_t *s, uint16_t c, int fold)
{
    if (s == NULL) return 0ULL;
    if (fold) c = wfold(c);
    for (; *s != 0U; ++s) if ((fold ? wfold(*s) : *s) == c) return RET(s);
    return 0ULL;
}
static uint64_t afind_char(const char *s, char c, int fold)
{
    if (s == NULL) return 0ULL;
    if (fold) c = w32_tolower(c);
    for (; *s != '\0'; ++s) if ((fold ? w32_tolower(*s) : *s) == c) return RET(s);
    return 0ULL;
}
static uint64_t sh_StrChrW(const uint64_t *a) { return wfind_char(CW(a[0]), (uint16_t)a[1], 0); }
static uint64_t sh_StrChrIW(const uint64_t *a) { return wfind_char(CW(a[0]), (uint16_t)a[1], 1); }
static uint64_t sh_StrChrA(const uint64_t *a) { return afind_char(CA(a[0]), (char)(uint8_t)a[1], 0); }
static uint64_t sh_StrChrIA(const uint64_t *a) { return afind_char(CA(a[0]), (char)(uint8_t)a[1], 1); }

static uint64_t sh_StrRChrW(const uint64_t *a)
{
    const uint16_t *s = CW(a[0]), *end = CW(a[1]), *hit = NULL;
    if (s == NULL) return 0ULL;
    for (; *s != 0U && (end == NULL || s < end); ++s) if (*s == (uint16_t)a[2]) hit = s;
    return RET(hit);
}

static uint64_t wfind(const uint16_t *s, const uint16_t *what, int fold)
{
    const size_t n = wlen(what);
    if (s == NULL || n == 0U) return 0ULL;
    for (; *s != 0U; ++s) if (wcompare(s, what, n, fold) == 0) return RET(s);
    return 0ULL;
}
static uint64_t afind(const char *s, const char *what, int fold)
{
    const size_t n = w32_strlen(what);
    if (s == NULL || n == 0U) return 0ULL;
    for (; *s != '\0'; ++s) if (acompare(s, what, n, fold) == 0) return RET(s);
    return 0ULL;
}
static uint64_t sh_StrStrW(const uint64_t *a) { return wfind(CW(a[0]), CW(a[1]), 0); }
static uint64_t sh_StrStrIW(const uint64_t *a) { return wfind(CW(a[0]), CW(a[1]), 1); }
static uint64_t sh_StrStrA(const uint64_t *a) { return afind(CA(a[0]), CA(a[1]), 0); }
static uint64_t sh_StrStrIA(const uint64_t *a) { return afind(CA(a[0]), CA(a[1]), 1); }

static uint64_t sh_StrCpyW(const uint64_t *a)
{
    if (a[0] != 0ULL && a[1] != 0ULL) (void)wcopy(W(a[0]), CW(a[1]), SIZE_MAX);
    return a[0];
}
static uint64_t sh_StrCpyNW(const uint64_t *a)
{
    (void)wcopy(W(a[0]), CW(a[1]), count_arg(a[2]));
    return a[0];
}
static uint64_t sh_StrCatW(const uint64_t *a)
{
    if (a[0] != 0ULL && a[1] != 0ULL) (void)wcopy(W(a[0]) + wlen(CW(a[0])), CW(a[1]), SIZE_MAX);
    return a[0];
}
static uint64_t sh_StrCatBuffW(const uint64_t *a)
{
    const size_t cap = count_arg(a[2]), n = wlen(CW(a[0]));
    if (a[0] != 0ULL && n < cap) (void)wcopy(W(a[0]) + n, CW(a[1]), cap - n);
    return a[0];
}
static uint64_t sh_StrCatBuffA(const uint64_t *a)
{
    const size_t cap = count_arg(a[2]), n = w32_strlen(CA(a[0]));
    if (a[0] != 0ULL && a[1] != 0ULL && n < cap) (void)w32_strlcpy(A(a[0]) + n, CA(a[1]), cap - n);
    return a[0];
}
/* cchMax bounds the characters taken from the source, terminator included. */
static uint64_t sh_StrNCatW(const uint64_t *a)
{
    if (a[0] != 0ULL && a[1] != 0ULL) (void)wcopy(W(a[0]) + wlen(CW(a[0])), CW(a[1]), count_arg(a[2]));
    return a[0];
}

/* The caller frees the copy with LocalFree. */
static uint64_t local_copy(uint64_t src, size_t bytes)
{
    const uint64_t args[2] = { 0ULL, bytes };
    if (src == 0ULL) return 0ULL;
    const uint64_t p = win32_call_export("kernel32.dll", "LocalAlloc", args);
    if (p != 0ULL) memcpy((void *)(uintptr_t)p, (const void *)(uintptr_t)src, bytes);
    return p;
}
static uint64_t sh_StrDupW(const uint64_t *a) { return local_copy(a[0], (wlen(CW(a[0])) + 1U) * 2U); }
static uint64_t sh_StrDupA(const uint64_t *a) { return local_copy(a[0], w32_strlen(CA(a[0])) + 1U); }

static uint64_t sh_StrTrimW(const uint64_t *a)
{
    uint16_t *s = W(a[0]);
    const uint16_t *set = CW(a[1]);
    size_t from = 0U, to = wlen(s);
    const size_t whole = to;
    if (s == NULL || set == NULL) return 0ULL;
    while (from < to && wfind_char(set, s[from], 0) != 0ULL) ++from;
    while (to > from && wfind_char(set, s[to - 1U], 0) != 0ULL) --to;
    if (to - from == whole) return 0ULL;
    memmove(s, s + from, (to - from) * 2U);
    s[to - from] = 0U;
    return 1ULL;
}
static uint64_t sh_StrTrimA(const uint64_t *a)
{
    char *s = A(a[0]);
    const char *set = CA(a[1]);
    size_t from = 0U, to = w32_strlen(s);
    const size_t whole = to;
    if (s == NULL || set == NULL) return 0ULL;
    while (from < to && afind_char(set, s[from], 0) != 0ULL) ++from;
    while (to > from && afind_char(set, s[to - 1U], 0) != 0ULL) --to;
    if (to - from == whole) return 0ULL;
    memmove(s, s + from, to - from);
    s[to - from] = '\0';
    return 1ULL;
}

/* Three significant digits, cut and not rounded: "532 bytes", "1.30 KB". */
static uint64_t sh_StrFormatByteSizeW(const uint64_t *a)
{
    static const char *const units[] = { " bytes", " KB", " MB", " GB", " TB", " PB", " EB" };
    char text[40];
    size_t n = 0U;
    uint16_t *out = W(a[1]);
    const size_t cap = (size_t)(uint32_t)a[2];
    uint64_t v = a[0], rest = 0ULL;
    unsigned unit = 0U;
    if (out == NULL || cap == 0U) return 0ULL;
    if ((int64_t)v < 0) v = 0ULL;
    while (v >= 1024ULL && unit < 6U) {
        rest = v % 1024ULL;
        v /= 1024ULL;
        ++unit;
    }
    n = w32_fmt_u64(text, 0U, sizeof text, v);
    if (unit != 0U && v < 100ULL) {
        const uint64_t hundredths = rest * 100ULL / 1024ULL;
        n = w32_fmt_str(text, n, sizeof text, ".");
        n = w32_fmt_u64(text, n, sizeof text, hundredths / 10ULL);
        if (v < 10ULL) n = w32_fmt_u64(text, n, sizeof text, hundredths % 10ULL);
    }
    n = w32_fmt_str(text, n, sizeof text, units[unit]);
    size_t i = 0U;
    for (; i < n && i + 1U < cap; ++i) out[i] = (uint8_t)text[i];
    out[i] = 0U;
    return a[1];
}

/* STRRET: uType at 0, the union at 8. */
static uint64_t sh_StrRetToBufW(const uint64_t *a)
{
    const uint8_t *r = (const uint8_t *)(uintptr_t)a[0];
    uint16_t *out = W(a[2]);
    const size_t cap = (size_t)(uint32_t)a[3];
    const char *narrow = NULL;
    uint32_t type = 0U, offset = 0U;
    if (r == NULL || out == NULL || cap == 0U) return E_INVALIDARG_;
    out[0] = 0U;
    memcpy(&type, r, 4U);
    if (type == 0U) {
        uint64_t s = 0ULL;
        memcpy(&s, r + 8U, 8U);
        if (s == 0ULL) return E_INVALIDARG_;
        (void)wcopy(out, CW(s), cap);
        (void)win32_call_export("ole32.dll", "CoTaskMemFree", &s);
        return S_OK_;
    }
    if (type == 1U) {
        memcpy(&offset, r + 8U, 4U);
        if (a[1] == 0ULL) return E_INVALIDARG_;
        narrow = CA(a[1]) + offset;
    } else if (type == 2U) {
        narrow = (const char *)(r + 8U);
    } else {
        return E_INVALIDARG_;
    }
    size_t i = 0U;
    for (; narrow[i] != '\0' && i + 1U < cap; ++i) out[i] = (uint8_t)narrow[i];
    out[i] = 0U;
    return S_OK_;
}

/* --- Paths --- */

/* Characters in the root of p: "C:\" 3, "C:" 2, "\" 1, "\\server\share" up
 * to its end with one separator after it; 0 for a relative path. */
static size_t root_len(const uint16_t *p)
{
    if (is_sep(p[0]) && is_sep(p[1])) {
        size_t i = 2U;
        while (p[i] != 0U && !is_sep(p[i])) ++i;
        if (p[i] == 0U) return i;
        ++i;
        while (p[i] != 0U && !is_sep(p[i])) ++i;
        return p[i] != 0U ? i + 1U : i;
    }
    if (is_letter(p[0]) && p[1] == ':') return is_sep(p[2]) ? 3U : 2U;
    return is_sep(p[0]) ? 1U : 0U;
}

static size_t name_start(const uint16_t *p)
{
    size_t at = 0U;
    for (size_t i = 0U; p[i] != 0U; ++i)
        if ((is_sep(p[i]) || p[i] == ':') && p[i + 1U] != 0U && !is_sep(p[i + 1U])) at = i + 1U;
    return at;
}
static uint64_t sh_PathFindFileNameW(const uint64_t *a) { return a[0] != 0ULL ? RET(CW(a[0]) + name_start(CW(a[0]))) : 0ULL; }

static size_t extension_start(const uint16_t *p)
{
    size_t dot = SIZE_MAX, i = 0U;
    for (; p[i] != 0U; ++i) {
        if (p[i] == '.') dot = i;
        else if (is_sep(p[i]) || p[i] == ' ') dot = SIZE_MAX;
    }
    return dot != SIZE_MAX ? dot : i;
}
static uint64_t sh_PathFindExtensionW(const uint64_t *a) { return a[0] != 0ULL ? RET(CW(a[0]) + extension_start(CW(a[0]))) : 0ULL; }

static uint64_t sh_PathRenameExtensionW(const uint64_t *a)
{
    if (a[0] == 0ULL || a[1] == 0ULL) return 0ULL;
    const size_t at = extension_start(CW(a[0]));
    if (at + wlen(CW(a[1])) >= MAX_PATH_) return 0ULL;
    (void)wcopy(W(a[0]) + at, CW(a[1]), MAX_PATH_ - at);
    return 1ULL;
}

static uint64_t sh_PathIsRelativeW(const uint64_t *a) { return a[0] == 0ULL || root_len(CW(a[0])) == 0U; }
static uint64_t sh_PathIsUNCW(const uint64_t *a) { return a[0] != 0ULL && CW(a[0])[0] == '\\' && CW(a[0])[1] == '\\' && CW(a[0])[2] != '?'; }

static int is_root(const uint16_t *p)
{
    const size_t n = root_len(p);
    if (n == 0U || p[n] != 0U) return 0;
    if (n == 2U && p[1] == ':') return 0;                              /* "C:" */
    return !(n > 3U && is_sep(p[n - 1U]));                             /* "\\server\share\" */
}
static uint64_t sh_PathIsRootW(const uint64_t *a) { return a[0] != 0ULL && is_root(CW(a[0])); }

static uint64_t sh_PathGetDriveNumberW(const uint64_t *a)
{
    const uint16_t *p = CW(a[0]);
    return p != NULL && is_letter(p[0]) && p[1] == ':' ? (uint64_t)(wfold(p[0]) - 'a') : (uint64_t)(int64_t)-1;
}

static uint64_t sh_PathRemoveFileSpecW(const uint64_t *a)
{
    uint16_t *p = W(a[0]);
    if (p == NULL) return 0ULL;
    const size_t root = root_len(p), n = wlen(p);
    size_t cut = n;
    while (cut > root && !is_sep(p[cut - 1U])) --cut;
    while (cut > root && is_sep(p[cut - 1U])) --cut;
    p[cut] = 0U;
    return cut != n;
}

static uint64_t sh_PathStripToRootW(const uint64_t *a)
{
    uint16_t *p = W(a[0]);
    if (p == NULL) return 0ULL;
    const size_t root = root_len(p);
    if (root == 0U || (root == 2U && p[1] == ':')) {
        p[0] = 0U;
        return 0ULL;
    }
    p[root] = 0U;
    if (root > 3U && is_sep(p[root - 1U])) p[root - 1U] = 0U;
    return 1ULL;
}

/* Resolves "." and ".." without going above the root. */
static int canonicalize(uint16_t *out, const uint16_t *in)
{
    uint16_t tmp[MAX_PATH_];
    const size_t root = root_len(in);
    size_t n = 0U, i = root;
    if (wlen(in) >= MAX_PATH_) return 0;
    for (; n < root; ++n) tmp[n] = in[n] == '/' ? '\\' : in[n];
    while (in[i] != 0U) {
        size_t len = 0U;
        while (in[i + len] != 0U && !is_sep(in[i + len])) ++len;
        const int last = in[i + len] == 0U;
        if (len == 1U && in[i] == '.') {
            if (last && n > root && tmp[n - 1U] == '\\') --n;
        } else if (len == 2U && in[i] == '.' && in[i + 1U] == '.') {
            if (n > root && tmp[n - 1U] == '\\') --n;
            while (n > root && tmp[n - 1U] != '\\') --n;
            if (last && n > root) --n;
        } else {
            for (size_t k = 0U; k < len; ++k) tmp[n++] = in[i + k];
            if (!last) tmp[n++] = '\\';
        }
        i += len + (last ? 0U : 1U);
    }
    if (n == 0U) tmp[n++] = '\\';
    tmp[n] = 0U;
    memcpy(out, tmp, (n + 1U) * 2U);
    return 1;
}
static uint64_t sh_PathCanonicalizeW(const uint64_t *a)
{
    if (a[0] == 0ULL) return 0ULL;
    if (a[1] != 0ULL && canonicalize(W(a[0]), CW(a[1]))) return 1ULL;
    W(a[0])[0] = 0U;
    return 0ULL;
}

static uint64_t sh_PathAppendW(const uint64_t *a)
{
    uint16_t joined[MAX_PATH_ * 2U];
    uint16_t *p = W(a[0]);
    const uint16_t *more = CW(a[1]);
    if (p == NULL || more == NULL) return 0ULL;
    size_t n = 0U;
    if (!(is_letter(more[0]) && more[1] == ':') && !(is_sep(more[0]) && is_sep(more[1]))) {
        while (is_sep(*more)) ++more;
        n = wcopy(joined, p, MAX_PATH_);
        if (n > 0U && !is_sep(joined[n - 1U]) && *more != 0U) joined[n++] = '\\';
    }
    if (n + wlen(more) < MAX_PATH_) {
        (void)wcopy(joined + n, more, MAX_PATH_ - n);
        if (canonicalize(p, joined)) return 1ULL;
    }
    p[0] = 0U;
    return 0ULL;
}

static uint64_t sh_PathQuoteSpacesW(const uint64_t *a)
{
    uint16_t *p = W(a[0]);
    const size_t n = wlen(p);
    if (p == NULL || wfind_char(p, ' ', 0) == 0ULL || n + 3U > MAX_PATH_) return 0ULL;
    memmove(p + 1, p, n * 2U);
    p[0] = '"';
    p[n + 1U] = '"';
    p[n + 2U] = 0U;
    return 1ULL;
}
static uint64_t sh_PathUnquoteSpacesW(const uint64_t *a)
{
    uint16_t *p = W(a[0]);
    const size_t n = wlen(p);
    if (n < 2U || p[0] != '"' || p[n - 1U] != '"') return 0ULL;
    memmove(p, p + 1, (n - 2U) * 2U);
    p[n - 2U] = 0U;
    return 1ULL;
}

/* Characters of whole leading components a and b share. */
static size_t common_prefix(const uint16_t *a, const uint16_t *b)
{
    size_t i = 0U, at = 0U;
    for (;; ++i) {
        const int end_a = a[i] == 0U || is_sep(a[i]), end_b = b[i] == 0U || is_sep(b[i]);
        if (end_a && end_b) at = i;
        if (a[i] == 0U || b[i] == 0U || (wfold(a[i]) != wfold(b[i]) && !(end_a && end_b))) break;
    }
    if (at == 2U && a[1] == ':' && is_sep(a[2]) && is_sep(b[2])) at = 3U;
    return at;
}
static uint64_t sh_PathCommonPrefixW(const uint64_t *a)
{
    if (a[0] == 0ULL || a[1] == 0ULL) return 0ULL;
    const size_t n = common_prefix(CW(a[0]), CW(a[1]));
    if (a[2] != 0ULL && n < MAX_PATH_) {
        memmove(W(a[2]), CW(a[0]), n * 2U);
        W(a[2])[n] = 0U;
    }
    return n;
}
static uint64_t sh_PathIsPrefixW(const uint64_t *a)
{
    return a[0] != 0ULL && a[1] != 0ULL && common_prefix(CW(a[0]), CW(a[1])) == wlen(CW(a[0]));
}

static uint64_t sh_PathRelativePathToW(const uint64_t *a)
{
    uint16_t from[MAX_PATH_], out[MAX_PATH_];
    uint16_t *to_user = W(a[0]);
    const uint16_t *to = CW(a[3]);
    size_t n = 0U;
    if (to_user == NULL || a[1] == 0ULL || to == NULL) return 0ULL;
    to_user[0] = 0U;
    if (wlen(CW(a[1])) >= MAX_PATH_ || wlen(to) >= MAX_PATH_) return 0ULL;
    (void)wcopy(from, CW(a[1]), MAX_PATH_);
    if (((uint32_t)a[2] & 0x10U) == 0U) {
        const uint64_t arg = RET(from);
        (void)sh_PathRemoveFileSpecW(&arg);
    }
    size_t shared = common_prefix(from, to);
    if (shared == 0U) return 0ULL;
    const uint16_t *up = from + shared, *down = to + shared;
    while (is_sep(*up)) ++up;
    while (is_sep(*down)) ++down;
    if (*up == 0U) {
        out[n++] = '.';
    } else {
        for (int first = 1; *up != 0U; first = 0) {
            if (n + 4U >= MAX_PATH_) return 0ULL;
            if (!first) out[n++] = '\\';
            out[n++] = '.';
            out[n++] = '.';
            while (*up != 0U && !is_sep(*up)) ++up;
            while (is_sep(*up)) ++up;
        }
    }
    if (*down != 0U) {
        if (n + 1U + wlen(down) >= MAX_PATH_) return 0ULL;
        out[n++] = '\\';
        n += wcopy(out + n, down, MAX_PATH_ - n);
    }
    out[n] = 0U;
    (void)wcopy(to_user, out, MAX_PATH_);
    return 1ULL;
}

static int wildcard(const uint16_t *s, const uint16_t *p, const uint16_t *end)
{
    const uint16_t *star = NULL, *again = NULL;
    while (*s != 0U) {
        if (p < end && *p == '*') {
            star = ++p;
            again = s;
        } else if (p < end && (*p == '?' || wfold(*p) == wfold(*s))) {
            ++p;
            ++s;
        } else if (star != NULL) {
            p = star;
            s = ++again;
        } else {
            return 0;
        }
    }
    while (p < end && *p == '*') ++p;
    return p == end;
}
static uint64_t sh_PathMatchSpecW(const uint64_t *a)
{
    const uint16_t *spec = CW(a[1]);
    if (a[0] == 0ULL || spec == NULL) return 0ULL;
    for (;;) {
        while (*spec == ' ') ++spec;
        const uint16_t *end = spec;
        while (*end != 0U && *end != ';') ++end;
        if (end - spec == 3 && spec[0] == '*' && spec[1] == '.' && spec[2] == '*') return 1ULL;
        if (wildcard(CW(a[0]), spec, end)) return 1ULL;
        if (*end == 0U) return 0ULL;
        spec = end + 1;
    }
}

/* cchMax counts the terminator: "C:\dir\...\name", or "...name" cut short. */
static uint64_t sh_PathCompactPathExW(const uint64_t *a)
{
    uint16_t *out = W(a[0]);
    const uint16_t *in = CW(a[1]);
    const size_t cap = (size_t)(uint32_t)a[2], n = wlen(in);
    if (out == NULL || in == NULL) return 0ULL;
    if (cap == 0U) return 1ULL;
    if (n < cap) {
        (void)wcopy(out, in, cap);
        return 1ULL;
    }
    size_t at = name_start(in);
    if (at > 0U && is_sep(in[at - 1U])) --at;
    const size_t tail = n - at, room = cap - 1U;
    size_t k = 0U;
    if (tail + 3U <= room) {
        const size_t head = room - tail - 3U;
        for (; k < head; ++k) out[k] = in[k];
        for (size_t d = 0U; d < 3U; ++d) out[k++] = '.';
        (void)wcopy(out + k, in + at, cap - k);
        return 1ULL;
    }
    /* Not even the name fits: "...\" and as much of it as there is room for. */
    for (; k < 3U && k < room; ++k) out[k] = '.';
    while (k < room && k - 3U < tail) {
        out[k] = room - k <= 3U ? '.' : in[at + k - 3U];
        ++k;
    }
    out[k] = 0U;
    return 1ULL;
}

static uint32_t attributes(uint64_t path)
{
    return path != 0ULL ? (uint32_t)win32_call_export("kernel32.dll", "GetFileAttributesW", &path) : 0xFFFFFFFFU;
}
static uint64_t sh_PathFileExistsW(const uint64_t *a) { return attributes(a[0]) != 0xFFFFFFFFU; }
static uint64_t sh_PathIsDirectoryW(const uint64_t *a)
{
    const uint32_t found = attributes(a[0]);
    return found != 0xFFFFFFFFU ? found & 0x10U : 0ULL;
}

/* Puts the variable whose value starts the path back in its place. */
static uint64_t sh_PathUnExpandEnvStringsW(const uint64_t *a)
{
    static const uint16_t names[][16] = {
        { 'A','P','P','D','A','T','A',0 }, { 'U','S','E','R','P','R','O','F','I','L','E',0 },
        { 'P','r','o','g','r','a','m','F','i','l','e','s',0 }, { 'S','y','s','t','e','m','R','o','o','t',0 },
        { 'S','y','s','t','e','m','D','r','i','v','e',0 },
    };
    uint16_t value[MAX_PATH_];
    const uint16_t *path = CW(a[0]);
    uint16_t *out = W(a[1]);
    const size_t cap = (size_t)(uint32_t)a[2];
    if (path == NULL || out == NULL) return 0ULL;
    for (size_t i = 0U; i < sizeof names / sizeof names[0]; ++i) {
        const uint64_t get[3] = { RET(names[i]), RET(value), MAX_PATH_ };
        const size_t n = (size_t)win32_call_export("kernel32.dll", "GetEnvironmentVariableW", get);
        if (n == 0U || n >= MAX_PATH_ || wcompare(path, value, n, 1) != 0) continue;
        if (path[n] != 0U && !is_sep(path[n]) && !is_sep(value[n - 1U])) continue;
        if (wlen(names[i]) + 2U + wlen(path + n) >= cap) return 0ULL;
        size_t k = 0U;
        out[k++] = '%';
        k += wcopy(out + k, names[i], cap - k);
        out[k++] = '%';
        (void)wcopy(out + k, path + n, cap - k);
        return 1ULL;
    }
    return 0ULL;
}

/* --- URLs --- */

#define URL_ESCAPE_PERCENT_         0x00001000U
#define URL_ESCAPE_SEGMENT_ONLY_    0x00002000U
#define URL_ESCAPE_AS_UTF8_         0x00040000U
#define URL_UNESCAPE_INPLACE_       0x00100000U
#define URL_DONT_ESCAPE_EXTRA_INFO_ 0x02000000U
#define URL_ESCAPE_SPACES_ONLY_     0x04000000U

typedef struct { uint16_t *to; size_t cap, n; } wout_t;
static void put(wout_t *o, uint16_t c) { if (o->n < o->cap) o->to[o->n] = c; ++o->n; }
static void put_byte(wout_t *o, uint8_t b)
{
    static const char hex[] = "0123456789ABCDEF";
    put(o, '%');
    put(o, (uint8_t)hex[b >> 4U]);
    put(o, (uint8_t)hex[b & 15U]);
}

/* Terminates, sets the count and says whether it fit. */
static uint64_t finish(wout_t *o, uint32_t *count)
{
    const size_t n = o->n;
    put(o, 0U);
    if (o->n > o->cap) {
        *count = (uint32_t)o->n;
        return E_POINTER_;
    }
    *count = (uint32_t)n;
    return S_OK_;
}

static uint64_t sh_UrlEscapeW(const uint64_t *a)
{
    const uint16_t *s = CW(a[0]);
    uint32_t *count = (uint32_t *)(uintptr_t)a[2];
    const uint32_t flags = (uint32_t)a[3];
    if (s == NULL || a[1] == 0ULL || count == NULL || *count == 0U) return E_INVALIDARG_;
    if (W(a[1]) == s) return E_INVALIDARG_;
    wout_t o = { W(a[1]), *count, 0U };
    int extra = 0;
    for (; *s != 0U; ++s) {
        uint32_t c = *s;
        if ((c == '?' || c == '#') && (flags & URL_ESCAPE_SEGMENT_ONLY_) == 0U) extra = 1;
        int escape = c == ' ';
        if ((flags & URL_ESCAPE_SPACES_ONLY_) == 0U) {
            escape = c <= ' ' || c >= 0x7FU || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' ||
                     c == '`' || c == '{' || c == '|' || c == '}' ||
                     (c == '%' && (flags & URL_ESCAPE_PERCENT_) != 0U) ||
                     ((c == '/' || c == '?' || c == '#') && (flags & URL_ESCAPE_SEGMENT_ONLY_) != 0U);
        }
        if (!escape || (extra && (flags & URL_DONT_ESCAPE_EXTRA_INFO_) != 0U)) {
            put(&o, (uint16_t)c);
        } else if (c < 0x80U || (c < 0x100U && (flags & URL_ESCAPE_AS_UTF8_) == 0U)) {
            put_byte(&o, (uint8_t)c);
        } else if ((flags & URL_ESCAPE_AS_UTF8_) == 0U) {
            put(&o, (uint16_t)c); /* no byte form without the UTF-8 flag */
        } else if (c < 0x800U) {
            put_byte(&o, (uint8_t)(0xC0U | c >> 6U));
            put_byte(&o, (uint8_t)(0x80U | (c & 0x3FU)));
        } else if (c >= 0xD800U && c < 0xDC00U && s[1] >= 0xDC00U && s[1] < 0xE000U) {
            c = 0x10000U + ((c - 0xD800U) << 10U) + (uint32_t)(s[1] - 0xDC00U);
            ++s;
            put_byte(&o, (uint8_t)(0xF0U | c >> 18U));
            put_byte(&o, (uint8_t)(0x80U | (c >> 12U & 0x3FU)));
            put_byte(&o, (uint8_t)(0x80U | (c >> 6U & 0x3FU)));
            put_byte(&o, (uint8_t)(0x80U | (c & 0x3FU)));
        } else {
            if (c >= 0xD800U && c < 0xE000U) c = 0xFFFDU;
            put_byte(&o, (uint8_t)(0xE0U | c >> 12U));
            put_byte(&o, (uint8_t)(0x80U | (c >> 6U & 0x3FU)));
            put_byte(&o, (uint8_t)(0x80U | (c & 0x3FU)));
        }
    }
    return finish(&o, count);
}

static int hex_value(uint16_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = wfold(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
static uint64_t sh_UrlUnescapeW(const uint64_t *a)
{
    uint16_t *s = W(a[0]);
    uint32_t *count = (uint32_t *)(uintptr_t)a[2], own = UINT32_MAX;
    const int in_place = ((uint32_t)a[3] & URL_UNESCAPE_INPLACE_) != 0U;
    if (s == NULL || (!in_place && (a[1] == 0ULL || count == NULL || *count == 0U))) return E_INVALIDARG_;
    wout_t o = { in_place ? s : W(a[1]), in_place ? own : *count, 0U };
    int extra = 0;
    while (*s != 0U) {
        if (*s == '?' || *s == '#') extra = 1;
        if (*s == '%' && !(extra && ((uint32_t)a[3] & URL_DONT_ESCAPE_EXTRA_INFO_) != 0U)) {
            const int hi = hex_value(s[1]), lo = hi >= 0 ? hex_value(s[2]) : -1;
            if (lo >= 0) {
                s += 3;
                put(&o, (uint16_t)(hi * 16 + lo));
                continue;
            }
        }
        put(&o, *s++);
    }
    return finish(&o, in_place ? &own : count);
}

/* Edit controls here have no completion list to attach. */
static uint64_t sh_SHAutoComplete(const uint64_t *a) { (void)a; return E_NOTIMPL_; }

#define E(name, args) { "shlwapi.dll", #name, 0U, args, sh_##name }
static const win32_export_entry_t g_shlwapi_exports[] = {
    E(PathAppendW, 2U), E(PathCanonicalizeW, 2U), E(PathCommonPrefixW, 3U), E(PathCompactPathExW, 4U),
    E(PathFileExistsW, 1U), E(PathFindExtensionW, 1U), E(PathFindFileNameW, 1U), E(PathGetDriveNumberW, 1U),
    E(PathIsDirectoryW, 1U), E(PathIsPrefixW, 2U), E(PathIsRelativeW, 1U), E(PathIsRootW, 1U),
    E(PathIsUNCW, 1U), E(PathMatchSpecW, 2U), E(PathQuoteSpacesW, 1U), E(PathRelativePathToW, 5U),
    E(PathRemoveFileSpecW, 1U), E(PathRenameExtensionW, 2U), E(PathStripToRootW, 1U), E(PathUnExpandEnvStringsW, 3U),
    E(PathUnquoteSpacesW, 1U), E(SHAutoComplete, 2U), E(StrCatBuffA, 3U), E(StrCatBuffW, 3U),
    E(StrCatW, 2U), E(StrChrA, 2U), E(StrChrIA, 2U), E(StrChrIW, 2U), E(StrChrW, 2U), E(StrCmpIW, 2U),
    E(StrCmpNA, 3U), E(StrCmpNIA, 3U), E(StrCmpNIW, 3U), E(StrCmpW, 2U), E(StrCpyNW, 3U), E(StrCpyW, 2U),
    E(StrDupA, 1U), E(StrDupW, 1U), E(StrFormatByteSizeW, 3U), E(StrNCatW, 3U), E(StrRChrW, 3U),
    E(StrRetToBufW, 4U), E(StrStrA, 2U), E(StrStrIA, 2U), E(StrStrIW, 2U), E(StrStrW, 2U),
    E(StrTrimA, 2U), E(StrTrimW, 2U), E(UrlEscapeW, 4U), E(UrlUnescapeW, 4U),
};
_Static_assert(sizeof g_shlwapi_exports / sizeof g_shlwapi_exports[0] == 50U, "every SHLWAPI import of Notepad2");

const win32_export_entry_t *win32_shlwapi_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_shlwapi_exports / sizeof g_shlwapi_exports[0];
    return g_shlwapi_exports;
}
