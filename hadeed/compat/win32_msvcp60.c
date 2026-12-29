/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * msvcp60.dll: std::basic_string<char> as Visual C++ 6 lays it out on x64.
 * Notepad2.exe shows the layout: its vectors of strings step by 32 bytes, it
 * reads the characters at 8 (a null pointer stands for ""), and it passes the
 * count it reads at 0x10 back to insert(). It never touches the bytes before
 * the characters, where the original kept a share count, so every string here
 * owns its characters. */
#include "win32_internal.h"

typedef struct {
    uint64_t allocator; /* one byte, padded */
    char    *ptr;
    uint64_t len;
    uint64_t res;       /* characters that fit, without the terminator */
} string_t;
_Static_assert(sizeof(string_t) == 32U && offsetof(string_t, ptr) == 8U && offsetof(string_t, len) == 16U &&
               offsetof(string_t, res) == 24U, "Visual C++ 6 string layout");

static const uint64_t g_npos = UINT64_MAX;
static const char g_nullstr[1] = { '\0' };

/* The guest pool cannot take memory back, so buffers are powers of two and
 * freed ones are kept for the next string of that size. */
#define MIN_SHIFT 5U
#define CLASSES   27U
static void *g_free[CLASSES];

void win32_msvcp60_reset(void) { memset(g_free, 0, sizeof g_free); }

static unsigned class_of(uint64_t bytes)
{
    unsigned c = 0U;
    while (c < CLASSES && (1ULL << (c + MIN_SHIFT)) < bytes) ++c;
    return c;
}

/* What an exception nobody catches does. */
static void fail(const char *what)
{
    w32_log(win32_runtime_active(), what);
    (void)win32_call_export("msvcrt.dll", "abort", NULL);
}

static char *take(uint64_t chars, uint64_t *res)
{
    const unsigned c = chars < UINT64_MAX ? class_of(chars + 1ULL) : CLASSES;
    void *p = NULL;
    if (c < CLASSES) {
        const uint64_t bytes = 1ULL << (c + MIN_SHIFT);
        if (g_free[c] != NULL) {
            p = g_free[c];
            memcpy(&g_free[c], p, sizeof g_free[c]);
        } else {
            p = (void *)(uintptr_t)win32_call_export("msvcrt.dll", "malloc", &bytes);
        }
        *res = bytes - 1ULL;
    }
    if (p == NULL) fail("WIN32_MSVCP60 out of memory\n");
    return (char *)p;
}

static void give(char *p, uint64_t res)
{
    if (p == NULL) return;
    const unsigned c = class_of(res + 1ULL);
    memcpy(p, &g_free[c], sizeof g_free[c]);
    g_free[c] = p;
}

static string_t *S(uint64_t v) { return (string_t *)(uintptr_t)v; }
static const char *text(const string_t *s) { return s->ptr != NULL ? s->ptr : g_nullstr; }
static uint64_t ret(const string_t *s) { return (uint64_t)(uintptr_t)s; }

/* Replaces cut characters at pos with n from src, which may be part of s. */
static void splice(string_t *s, uint64_t pos, uint64_t cut, const char *src, uint64_t n)
{
    if (pos > s->len) {
        fail("WIN32_MSVCP60 invalid string position\n");
        return;
    }
    if (cut > s->len - pos) cut = s->len - pos;
    const uint64_t rest = s->len - pos - cut;
    if (n > (UINT64_MAX >> 2U) - pos - rest) {
        fail("WIN32_MSVCP60 string too long\n");
        return;
    }
    const uint64_t len = pos + n + rest;
    const int inside = n != 0ULL && s->ptr != NULL && src >= s->ptr && src <= s->ptr + s->len;
    if (len > s->res || s->ptr == NULL || inside) {
        uint64_t res = 0ULL;
        if (len == 0ULL && s->ptr == NULL) return;
        char *p = take(len, &res);
        if (p == NULL) return;
        memcpy(p, text(s), (size_t)pos);
        if (n != 0ULL) memcpy(p + pos, src, (size_t)n);
        memcpy(p + pos + n, text(s) + pos + cut, (size_t)rest);
        give(s->ptr, s->res);
        s->ptr = p;
        s->res = res;
    } else {
        memmove(s->ptr + pos + n, s->ptr + pos + cut, (size_t)rest);
        if (n != 0ULL) memcpy(s->ptr + pos, src, (size_t)n);
    }
    s->len = len;
    s->ptr[len] = '\0';
}

static string_t *fresh(uint64_t v)
{
    memset(S(v), 0, sizeof(string_t));
    return S(v);
}

/* --- Constructors and the destructor --- */

static uint64_t s_ctor(const uint64_t *a) { return ret(fresh(a[0])); }
static uint64_t s_ctor_copy(const uint64_t *a)
{
    string_t *s = fresh(a[0]);
    splice(s, 0ULL, 0ULL, text(S(a[1])), S(a[1])->len);
    return ret(s);
}
static uint64_t s_ctor_cstr(const uint64_t *a)
{
    string_t *s = fresh(a[0]);
    const char *from = (const char *)(uintptr_t)a[1];
    splice(s, 0ULL, 0ULL, from, w32_strlen(from));
    return ret(s);
}
static uint64_t s_ctor_buffer(const uint64_t *a)
{
    string_t *s = fresh(a[0]);
    splice(s, 0ULL, 0ULL, (const char *)(uintptr_t)a[1], a[2]);
    return ret(s);
}
static uint64_t s_ctor_fill(const uint64_t *a)
{
    string_t *s = fresh(a[0]);
    uint64_t res = 0ULL;
    if (a[1] == 0ULL) return ret(s);
    char *p = take(a[1], &res);
    if (p == NULL) return ret(s);
    memset(p, (int)(uint8_t)a[2], (size_t)a[1]);
    p[a[1]] = '\0';
    s->ptr = p;
    s->len = a[1];
    s->res = res;
    return ret(s);
}
static uint64_t s_ctor_substr(const uint64_t *a)
{
    string_t *s = fresh(a[0]);
    const string_t *from = S(a[1]);
    if (a[2] > from->len) {
        fail("WIN32_MSVCP60 invalid string position\n");
        return ret(s);
    }
    const uint64_t left = from->len - a[2];
    splice(s, 0ULL, 0ULL, text(from) + a[2], a[3] < left ? a[3] : left);
    return ret(s);
}
static uint64_t s_dtor(const uint64_t *a)
{
    string_t *s = S(a[0]);
    give(s->ptr, s->res);
    s->ptr = NULL;
    s->len = s->res = 0ULL;
    return 0ULL;
}

/* --- Changes --- */

static uint64_t s_assign(const uint64_t *a)
{
    string_t *s = S(a[0]);
    if (a[0] != a[1]) splice(s, 0ULL, s->len, text(S(a[1])), S(a[1])->len);
    return a[0];
}
static uint64_t s_assign_cstr(const uint64_t *a)
{
    const char *from = (const char *)(uintptr_t)a[1];
    splice(S(a[0]), 0ULL, S(a[0])->len, from, w32_strlen(from));
    return a[0];
}
static uint64_t s_append_cstr(const uint64_t *a)
{
    const char *from = (const char *)(uintptr_t)a[1];
    splice(S(a[0]), S(a[0])->len, 0ULL, from, w32_strlen(from));
    return a[0];
}
static uint64_t s_append_char(const uint64_t *a)
{
    const char c = (char)(uint8_t)a[1];
    splice(S(a[0]), S(a[0])->len, 0ULL, &c, 1ULL);
    return a[0];
}
static uint64_t s_erase(const uint64_t *a)
{
    splice(S(a[0]), a[1], a[2], NULL, 0ULL);
    return a[0];
}
static uint64_t s_insert(const uint64_t *a)
{
    splice(S(a[0]), a[1], 0ULL, (const char *)(uintptr_t)a[2], a[3]);
    return a[0];
}

/* --- Reading --- */

/* The character may be written through, so an empty string gets a buffer. */
static uint64_t s_index(const uint64_t *a)
{
    string_t *s = S(a[0]);
    if (s->ptr == NULL && (s->ptr = take(0ULL, &s->res)) != NULL) s->ptr[0] = '\0';
    if (s->ptr == NULL) return 0ULL;
    return (uint64_t)(uintptr_t)(s->ptr + (a[1] <= s->len ? a[1] : s->len));
}

static uint64_t s_find(const uint64_t *a)
{
    const string_t *s = S(a[0]);
    const char *what = (const char *)(uintptr_t)a[1];
    const uint64_t n = w32_strlen(what);
    if (a[2] > s->len || n > s->len) return g_npos;
    for (uint64_t at = a[2]; at <= s->len - n; ++at) {
        uint64_t i = 0ULL;
        while (i < n && text(s)[at + i] == what[i]) ++i;
        if (i == n) return at;
    }
    return g_npos;
}

static int compare(const string_t *s, const char *b, uint64_t n)
{
    const char *p = text(s);
    for (uint64_t i = 0ULL; i < s->len && i < n; ++i)
        if (p[i] != b[i]) return (unsigned char)p[i] < (unsigned char)b[i] ? -1 : 1;
    return s->len < n ? -1 : s->len > n;
}
static int compare_strings(const uint64_t *a) { return compare(S(a[0]), text(S(a[1])), S(a[1])->len); }
static int compare_cstr(const uint64_t *a)
{
    const char *b = (const char *)(uintptr_t)a[1];
    return compare(S(a[0]), b, w32_strlen(b));
}
static uint64_t s_ne(const uint64_t *a) { return compare_strings(a) != 0; }
static uint64_t s_lt(const uint64_t *a) { return compare_strings(a) < 0; }
static uint64_t s_eq_cstr(const uint64_t *a) { return compare_cstr(a) == 0; }
static uint64_t s_ne_cstr(const uint64_t *a) { return compare_cstr(a) != 0; }

/* One guest thread runs, so the library lock is always free. */
static uint64_t s_lockit(const uint64_t *a) { return a[0]; }
static uint64_t s_unlockit(const uint64_t *a) { (void)a; return 0ULL; }

#define STR "?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@"
#define ARG "AEBV" STR "0@"
#define E(name, args, fn) { "msvcp60.dll", name, 0U, args, fn }
static const win32_export_entry_t g_msvcp60_exports[] = {
    E("??0" STR "std@@QEAA@AEBV?$allocator@D@1@@Z", 2U, s_ctor),
    E("??0" STR "std@@QEAA@AEBV01@@Z", 2U, s_ctor_copy),
    E("??0" STR "std@@QEAA@PEBDAEBV?$allocator@D@1@@Z", 3U, s_ctor_cstr),
    E("??0" STR "std@@QEAA@PEBD_KAEBV?$allocator@D@1@@Z", 4U, s_ctor_buffer),
    E("??0" STR "std@@QEAA@_KDAEBV?$allocator@D@1@@Z", 4U, s_ctor_fill),
    E("??0" STR "std@@QEAA@AEBV01@_K1AEBV?$allocator@D@1@@Z", 5U, s_ctor_substr),
    E("??1" STR "std@@QEAA@XZ", 1U, s_dtor),
    E("??4" STR "std@@QEAAAEAV01@AEBV01@@Z", 2U, s_assign),
    E("??4" STR "std@@QEAAAEAV01@PEBD@Z", 2U, s_assign_cstr),
    E("??Y" STR "std@@QEAAAEAV01@PEBD@Z", 2U, s_append_cstr),
    E("??Y" STR "std@@QEAAAEAV01@D@Z", 2U, s_append_char),
    E("??A" STR "std@@QEAAAEAD_K@Z", 2U, s_index),
    E("?erase@" STR "std@@QEAAAEAV12@_K0@Z", 3U, s_erase),
    E("?insert@" STR "std@@QEAAAEAV12@_KPEBD0@Z", 4U, s_insert),
    E("?find@" STR "std@@QEBA_KPEBD_K@Z", 3U, s_find),
    E("??9std@@YA_N" ARG "0@Z", 2U, s_ne),
    E("??Mstd@@YA_N" ARG "0@Z", 2U, s_lt),
    E("??8std@@YA_N" ARG "PEBD@Z", 2U, s_eq_cstr),
    E("??9std@@YA_N" ARG "PEBD@Z", 2U, s_ne_cstr),
    E("??0_Lockit@std@@QEAA@XZ", 1U, s_lockit),
    E("??1_Lockit@std@@QEAA@XZ", 1U, s_unlockit),
};
/* With the two data exports below, the 23 names Notepad2 imports. */
_Static_assert(sizeof g_msvcp60_exports / sizeof g_msvcp60_exports[0] == 21U, "msvcp60 functions");

const win32_export_entry_t *win32_msvcp60_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_msvcp60_exports / sizeof g_msvcp60_exports[0];
    return g_msvcp60_exports;
}

const void *win32_msvcp60_lookup_data(const char *dll_name, const char *func_name)
{
    if (!w32_strieq(dll_name, "msvcp60.dll")) return NULL;
    if (w32_streq(func_name, "?npos@" STR "std@@2_KB")) return &g_npos;
    if (w32_streq(func_name, "?_C@?1??_Nullstr@" STR "std@@CAPEBDXZ@4DB")) return g_nullstr;
    return NULL;
}
