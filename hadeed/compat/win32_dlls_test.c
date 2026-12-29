/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * shlwapi, shell32, msvcp60 and the comdlg32 dialogs, called as a guest
 * calls them, over a small file tree in memory. */
#include "user32_internal.h"
#include <stdio.h>
#include <stdlib.h>

static int g_failed, g_checks;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static struct { const char *path; uint32_t attr; uint64_t size; } g_tree[32] = {
    { "D:\\NOTES.TXT", 0x20U, 12U }, { "D:\\SRC", 0x10U, 0U }, { "D:\\SRC\\MAIN.C", 0x20U, 7U },
    { "D:\\SRC\\READ.ME", 0x21U, 3U }, { "D:\\ZERO", 0U, 0U },
};
static size_t g_tree_n = 5U;

static const char *leaf(const char *p) { const char *s = strrchr(p, '\\'); return s != NULL ? s + 1 : p; }
static uint32_t t_info(void *ctx, const char *path, win32_path_info_t *out)
{
    (void)ctx;
    size_t n = strlen(path);
    if (n == 3U && w32_strieq(path, "D:\\")) { out->attributes = 0x10U; return 0U; }
    for (size_t i = 0U; i < g_tree_n; ++i)
        if (w32_strieq(path, g_tree[i].path)) {
            out->attributes = g_tree[i].attr != 0U ? g_tree[i].attr : 0x80U;
            out->size = g_tree[i].size;
            (void)w32_strlcpy(out->name, leaf(g_tree[i].path), sizeof out->name);
            return 0U;
        }
    return WIN32_ERROR_FILE_NOT_FOUND;
}
static uint32_t t_entry(void *ctx, const char *path, uint32_t index, win32_path_info_t *out)
{
    size_t n = strlen(path);
    if (n > 0U && path[n - 1U] == '\\') --n;
    for (size_t i = 0U; i < g_tree_n; ++i) {
        const char *p = g_tree[i].path;
        if ((size_t)(leaf(p) - p) != n + 1U || strncmp(p, path, n) != 0) continue;
        if (index-- == 0U) return t_info(ctx, p, out);
    }
    return WIN32_ERROR_NO_MORE_FILES;
}
static uint32_t t_mkdir(void *ctx, const char *path)
{
    (void)ctx;
    if (g_tree_n == 32U) return WIN32_ERROR_ACCESS_DENIED;
    g_tree[g_tree_n].path = strdup(path);
    g_tree[g_tree_n++].attr = 0x10U;
    return 0U;
}

/* Scripted keys: a character is typed, '\n' is Enter, '\x1b' Escape and '\t' Tab. */
static const char *g_keys = "";
static int t_poll(void *ctx, uint32_t *msg, uint64_t *wp, int64_t *lp)
{
    static int up;
    (void)ctx;
    if (*g_keys == '\0') return 0;
    const char c = *g_keys;
    *lp = 1;
    if (up) { *msg = WIN32_WM_KEYUP; *wp = c == '\n' ? 13U : (uint8_t)c; up = 0; ++g_keys; return 1; }
    up = 1;
    *msg = (uint8_t)c >= ' ' ? WIN32_WM_CHAR : WIN32_WM_KEYDOWN;
    *wp = c == '\n' ? 13U : (uint8_t)c;
    return 1;
}
static int t_wait(void *ctx) { (void)ctx; return *g_keys != '\0'; }
static int t_w(void *ctx) { (void)ctx; return 1024; }
static int t_h(void *ctx) { (void)ctx; return 768; }

static win32_platform_hooks_t g_hooks = {
    .fb_width = t_w, .fb_height = t_h, .poll_input = t_poll, .wait_input = t_wait,
    .path_info = t_info, .dir_entry = t_entry, .dir_create = t_mkdir,
};

#define U(p) ((uint64_t)(uintptr_t)(p))
static const uint16_t *w(const char *s) /* a ring of wide strings */
{
    static uint16_t ring[8][400];
    static unsigned at;
    uint16_t *d = ring[at++ % 8U];
    (void)u32_text_out(U(d), 1, 400U, s);
    return d;
}
static int is(const void *wide, const char *utf8)
{
    char got[1200];
    (void)u32_text_in(U(wide), 1, -1, got, sizeof got);
    if (strcmp(got, utf8) == 0) return 1;
    printf("  got \"%s\", want \"%s\"\n", got, utf8);
    return 0;
}
static uint64_t sh(const char *name, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    const uint64_t args[8] = { a, b, c, d, e };
    return win32_call_export("shlwapi.dll", name, args);
}
static uint64_t shell(const char *name, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    const uint64_t args[8] = { a, b, c, d, e };
    return win32_call_export("shell32.dll", name, args);
}

static void test_strings(void)
{
    uint16_t buf[300];
    char small[16] = "ab";
    CHECK((int32_t)sh("StrCmpIW", U(w("ABC")), U(w("abc")), 0, 0, 0) == 0);
    CHECK((int32_t)sh("StrCmpW", U(w("a")), U(w("b")), 0, 0, 0) < 0);
    CHECK((int32_t)sh("StrCmpNIW", U(w("ABx")), U(w("aby")), 2, 0, 0) == 0);
    CHECK((int32_t)sh("StrCmpNA", U("abc"), U("abd"), 3, 0, 0) < 0);
    CHECK((int32_t)sh("StrCmpNIA", U("ABC"), U("abd"), 2, 0, 0) == 0);
    const uint16_t *h = w("Hello world");
    CHECK(sh("StrChrW", U(h), 'o', 0, 0, 0) == U(h + 4));
    CHECK(sh("StrRChrW", U(h), 0, 'o', 0, 0) == U(h + 7));
    CHECK(sh("StrRChrW", U(h), U(h + 6), 'o', 0, 0) == U(h + 4));
    CHECK(sh("StrChrIW", U(h), 'W', 0, 0, 0) == U(h + 6));
    CHECK(sh("StrStrW", U(h), U(w("wor")), 0, 0, 0) == U(h + 6));
    CHECK(sh("StrStrW", U(h), U(w("WOR")), 0, 0, 0) == 0);
    CHECK(sh("StrStrIW", U(h), U(w("WOR")), 0, 0, 0) == U(h + 6));
    const char *n = "Hello world";
    CHECK(sh("StrChrA", U(n), 'o', 0, 0, 0) == U(n + 4) && sh("StrChrIA", U(n), 'W', 0, 0, 0) == U(n + 6));
    CHECK(sh("StrStrA", U(n), U("wor"), 0, 0, 0) == U(n + 6) && sh("StrStrIA", U(n), U("WOR"), 0, 0, 0) == U(n + 6));
    (void)sh("StrCpyNW", U(buf), U(w("abcdef")), 4, 0, 0);
    CHECK(is(buf, "abc"));
    (void)sh("StrCatBuffW", U(buf), U(w("XYZ")), 5, 0, 0);
    CHECK(is(buf, "abcX"));
    (void)sh("StrNCatW", U(buf), U(w("123")), 3, 0, 0);
    CHECK(is(buf, "abcX12"));
    (void)sh("StrCpyW", U(buf), U(w("q")), 0, 0, 0);
    (void)sh("StrCatW", U(buf), U(w("rs")), 0, 0, 0);
    CHECK(is(buf, "qrs"));
    (void)sh("StrCatBuffA", U(small), U("cdef"), 5, 0, 0);
    CHECK(strcmp(small, "abcd") == 0);
    (void)sh("StrCpyW", U(buf), U(w("  x y \t")), 0, 0, 0);
    CHECK(sh("StrTrimW", U(buf), U(w(" \t")), 0, 0, 0) == 1 && is(buf, "x y"));
    CHECK(sh("StrTrimW", U(buf), U(w(" \t")), 0, 0, 0) == 0);
    strcpy(small, "--a-");
    CHECK(sh("StrTrimA", U(small), U("-"), 0, 0, 0) == 1 && strcmp(small, "a") == 0);
    const uint64_t dup = sh("StrDupW", U(w("copy")), 0, 0, 0, 0);
    CHECK(dup != 0 && is((void *)(uintptr_t)dup, "copy"));
    CHECK(win32_call_export("kernel32.dll", "LocalFree", &dup) == 0);
    const uint64_t dupa = sh("StrDupA", U("copy"), 0, 0, 0, 0);
    CHECK(dupa != 0 && strcmp((char *)(uintptr_t)dupa, "copy") == 0);
    (void)sh("StrFormatByteSizeW", 532, U(buf), 40, 0, 0);
    CHECK(is(buf, "532 bytes"));
    (void)sh("StrFormatByteSizeW", 1340, U(buf), 40, 0, 0);
    CHECK(is(buf, "1.30 KB"));
    (void)sh("StrFormatByteSizeW", 23506, U(buf), 40, 0, 0);
    CHECK(is(buf, "22.9 KB"));
    (void)sh("StrFormatByteSizeW", 2400016, U(buf), 40, 0, 0);
    CHECK(is(buf, "2.28 MB"));
    uint64_t strret[34] = { 2 };
    memcpy(&strret[1], "narrow", 7);
    CHECK(sh("StrRetToBufW", U(strret), 0, U(buf), 40, 0) == 0 && is(buf, "narrow"));
}

static int relative(const char *from, uint32_t from_attr, const char *to, const char *want)
{
    uint16_t buf[260];
    return sh("PathRelativePathToW", U(buf), U(w(from)), from_attr, U(w(to)), 0) == 1 && is(buf, want);
}
static int path_edit(const char *fn, const char *in, uint64_t second, uint64_t want_ret, const char *want)
{
    uint16_t buf[260];
    (void)u32_text_out(U(buf), 1, 260U, in);
    const uint64_t r = sh(fn, U(buf), second, 0, 0, 0);
    if ((r != 0) != (want_ret != 0)) printf("  %s(\"%s\") returned %d\n", fn, in, (int)r);
    return (r != 0) == (want_ret != 0) && is(buf, want);
}
static int canon(const char *in, const char *want)
{
    uint16_t buf[260];
    return sh("PathCanonicalizeW", U(buf), U(w(in)), 0, 0, 0) == 1 && is(buf, want);
}

static void test_paths(void)
{
    uint16_t buf[300];
    const uint16_t *p = w("D:\\a.b\\file.txt");
    CHECK(sh("PathFindFileNameW", U(p), 0, 0, 0, 0) == U(p + 7) && sh("PathFindExtensionW", U(p), 0, 0, 0, 0) == U(p + 11));
    p = w("D:\\a.b\\file");
    CHECK(sh("PathFindExtensionW", U(p), 0, 0, 0, 0) == U(p + 11));
    CHECK(path_edit("PathRenameExtensionW", "D:\\x.txt", U(w(".bak")), 1, "D:\\x.bak"));
    CHECK(path_edit("PathRemoveFileSpecW", "D:\\a\\b.c", 0, 1, "D:\\a") && path_edit("PathRemoveFileSpecW", "D:\\b", 0, 1, "D:\\") &&
          path_edit("PathRemoveFileSpecW", "D:\\", 0, 0, "D:\\"));
    CHECK(path_edit("PathStripToRootW", "D:\\a\\b", 0, 1, "D:\\") && path_edit("PathStripToRootW", "a\\b", 0, 0, ""));
    CHECK(path_edit("PathAppendW", "D:\\a", U(w("..\\b.c")), 1, "D:\\b.c") && path_edit("PathAppendW", "D:\\a\\", U(w("\\b")), 1, "D:\\a\\b") &&
          path_edit("PathAppendW", "D:\\a", U(w("E:\\b")), 1, "E:\\b"));
    CHECK(path_edit("PathQuoteSpacesW", "a b", 0, 1, "\"a b\"") && path_edit("PathQuoteSpacesW", "ab", 0, 0, "ab"));
    CHECK(path_edit("PathUnquoteSpacesW", "\"a b\"", 0, 1, "a b"));
    CHECK(canon("D:\\a\\.\\b\\..\\c", "D:\\a\\c") && canon("D:\\..\\..\\x", "D:\\x") && canon("D:\\a\\..", "D:\\") && canon("a\\..", "\\"));
    CHECK(sh("PathIsRootW", U(w("D:\\")), 0, 0, 0, 0) == 1 && sh("PathIsRootW", U(w("D:")), 0, 0, 0, 0) == 0 &&
          sh("PathIsRootW", U(w("\\\\srv\\share")), 0, 0, 0, 0) == 1 && sh("PathIsRootW", U(w("D:\\a")), 0, 0, 0, 0) == 0);
    CHECK(sh("PathIsRelativeW", U(w("a\\b")), 0, 0, 0, 0) == 1 && sh("PathIsRelativeW", U(w("D:\\b")), 0, 0, 0, 0) == 0);
    CHECK(sh("PathIsUNCW", U(w("\\\\srv")), 0, 0, 0, 0) == 1 && sh("PathIsUNCW", U(w("D:\\")), 0, 0, 0, 0) == 0);
    CHECK(sh("PathGetDriveNumberW", U(w("D:\\")), 0, 0, 0, 0) == 3 && (int32_t)sh("PathGetDriveNumberW", U(w("x")), 0, 0, 0, 0) == -1);
    CHECK(sh("PathCommonPrefixW", U(w("D:\\win\\desk")), U(w("d:\\win\\sys")), U(buf), 0, 0) == 6 && is(buf, "D:\\win"));
    CHECK(sh("PathCommonPrefixW", U(w("D:\\a")), U(w("D:\\b")), U(buf), 0, 0) == 3 && is(buf, "D:\\"));
    CHECK(sh("PathIsPrefixW", U(w("D:\\win")), U(w("D:\\win\\x")), 0, 0, 0) == 1 && sh("PathIsPrefixW", U(w("D:\\wi")), U(w("D:\\win")), 0, 0, 0) == 0);
    CHECK(relative("D:\\a\\b", 0x10U, "D:\\a\\c\\f.txt", "..\\c\\f.txt") && relative("D:\\a\\x.c", 0U, "D:\\a\\y.c", ".\\y.c"));
    CHECK(sh("PathMatchSpecW", U(w("Main.C")), U(w("*.txt; *.c")), 0, 0, 0) == 1 && sh("PathMatchSpecW", U(w("name")), U(w("*.*")), 0, 0, 0) == 1 &&
          sh("PathMatchSpecW", U(w("a.cpp")), U(w("*.c")), 0, 0, 0) == 0 && sh("PathMatchSpecW", U(w("abcbd")), U(w("a*b?")), 0, 0, 0) == 1);
    for (uint64_t cap = 1U; cap < 40U; ++cap) {
        (void)sh("PathCompactPathExW", U(buf), U(w("D:\\folder\\deep\\filename.txt")), cap, 0, 0);
        CHECK(u32_text_in(U(buf), 1, -1, (char[200]){ 0 }, 200) < cap);
    }
    (void)sh("PathCompactPathExW", U(buf), U(w("D:\\folder\\deep\\filename.txt")), 24, 0, 0);
    CHECK(is(buf, "D:\\fold...\\filename.txt"));
    CHECK(sh("PathFileExistsW", U(w("D:\\notes.txt")), 0, 0, 0, 0) == 1 && sh("PathFileExistsW", U(w("D:\\none")), 0, 0, 0, 0) == 0);
    CHECK(sh("PathIsDirectoryW", U(w("D:\\SRC")), 0, 0, 0, 0) != 0 && sh("PathIsDirectoryW", U(w("D:\\NOTES.TXT")), 0, 0, 0, 0) == 0);
    const uint64_t zero = U(w("D:\\ZERO")), none = U(w("D:\\none"));
    CHECK(win32_call_export("kernel32.dll", "GetFileAttributesW", &zero) == 0x80U);
    CHECK((uint32_t)win32_call_export("kernel32.dll", "GetFileAttributesW", &none) == 0xFFFFFFFFU &&
          win32_get_last_error(win32_runtime_active()) == WIN32_ERROR_FILE_NOT_FOUND);
    CHECK(sh("PathUnExpandEnvStringsW", U(w("C:\\Windows\\x")), U(buf), 260, 0, 0) == 1 && is(buf, "%SystemRoot%\\x"));
    CHECK(sh("PathUnExpandEnvStringsW", U(w("C:\\WindowsX")), U(buf), 260, 0, 0) == 0);
    uint32_t n = 300U;
    CHECK(sh("UrlEscapeW", U(w("a b<c?d e")), U(buf), U(&n), 0, 0) == 0 && is(buf, "a%20b%3Cc?d%20e") && n == 15U);
    n = 300U;
    CHECK(sh("UrlEscapeW", U(w("\xD8\xB9")), U(buf), U(&n), 0x40000U, 0) == 0 && is(buf, "%D8%B9"));
    n = 3U;
    CHECK(sh("UrlEscapeW", U(w("a b")), U(buf), U(&n), 0, 0) == 0x80004003ULL && n == 6U);
    n = 300U;
    CHECK(sh("UrlUnescapeW", U(w("a%20b%zz")), U(buf), U(&n), 0, 0) == 0 && is(buf, "a b%zz") && n == 6U);
    (void)sh("StrCpyW", U(buf), U(w("x%41y")), 0, 0, 0);
    CHECK(sh("UrlUnescapeW", U(buf), 0, 0, 0x100000U, 0) == 0 && is(buf, "xAy"));
}

static void test_shell(void)
{
    uint16_t buf[300];
    int32_t copy = 9;
    CHECK(shell("SHGetFolderPathW", 0, 5, 0, 0, U(buf)) == 0 && is(buf, "D:\\"));
    CHECK(shell("SHGetSpecialFolderPathW", 0, U(buf), 0x24, 0, 0) == 1 && is(buf, "C:\\Windows"));
    const uint16_t *target = w("D:\\NOTES.TXT");
    CHECK(shell("SHGetNewLinkInfoW", U(target), U(w("D:\\SRC")), U(buf), U(&copy), 2) == 1 && is(buf, "D:\\SRC\\NOTES.lnk") && copy == 0);
    CHECK(shell("SHCreateDirectoryExW", 0, U(w("D:\\NEW\\SUB")), 0, 0, 0) == 0 && sh("PathIsDirectoryW", U(w("D:\\NEW\\SUB")), 0, 0, 0, 0) != 0);
    CHECK(shell("SHCreateDirectoryExW", 0, U(w("D:\\NEW\\SUB")), 0, 0, 0) == WIN32_ERROR_ALREADY_EXISTS);
    CHECK(shell("SHCreateDirectoryExW", 0, U(w("NEW")), 0, 0, 0) == WIN32_ERROR_INVALID_NAME);
    uint64_t info[87];
    CHECK(shell("SHGetFileInfoW", U(target), 0, U(info), sizeof info, 0x600U) == 1 && is((uint8_t *)info + 16, "NOTES.TXT") && is((uint8_t *)info + 536, "File"));
    CHECK(shell("ShellExecuteW", 0, 0, U(w("D:\\none")), 0, 0) == 2 && shell("ShellExecuteW", 0, 0, U(target), 0, 0) == 31);
    int error = 0;
    CHECK(win32_import_resolver(win32_runtime_active(), "SHELL32.dll", NULL, 0, 180, &error) != NULL && error == 0 && win32_dispatch_unresolved_count() == 0U);
    struct { uint32_t at; int32_t x, y, nc; uint32_t wide; uint16_t names[16]; } drop = { 20U, 0, 0, 0, 1U, { 'D', ':', '\\', 'A', 0, 'B', 'C', 0, 0 } };
    const uint64_t get[2] = { 2ULL, sizeof drop };
    const uint64_t block = win32_call_export("kernel32.dll", "GlobalAlloc", get);
    memcpy((void *)(uintptr_t)win32_call_export("kernel32.dll", "GlobalLock", &block), &drop, sizeof drop);
    CHECK(shell("DragQueryFileW", block, 0xFFFFFFFFU, 0, 0, 0) == 2 && shell("DragQueryFileW", block, 1, U(buf), 300, 0) == 2 && is(buf, "BC"));
    CHECK(shell("DragQueryFileW", block, 5, U(buf), 300, 0) == 0);
}

typedef struct { uint64_t al; char *p; uint64_t len, res; } str_t;
#define STR "?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@"
static uint64_t cpp(const char *name, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    const uint64_t args[8] = { a, b, c, d, e };
    return win32_call_export("msvcp60.dll", name, args);
}
#define CTOR(s, text) (void)cpp("??0" STR "std@@QEAA@PEBDAEBV?$allocator@D@1@@Z", U(s), U(text), 0, 0, 0)
#define DTOR(s) (void)cpp("??1" STR "std@@QEAA@XZ", U(s), 0, 0, 0, 0)
static int holds(const str_t *s, const char *want) { return s->len == strlen(want) && strcmp(s->p != NULL ? s->p : "", want) == 0 && s->res >= s->len; }

static void test_cpp_string(void)
{
    str_t a, b, c;
    memset(&a, 0xCC, sizeof a);
    (void)cpp("??0" STR "std@@QEAA@AEBV?$allocator@D@1@@Z", U(&a), 0, 0, 0, 0);
    CHECK(a.p == NULL && a.len == 0 && a.res == 0);
    DTOR(&a);
    CTOR(&a, "hello world");
    CHECK(holds(&a, "hello world"));
    CHECK(cpp("?find@" STR "std@@QEBA_KPEBD_K@Z", U(&a), U("o"), 5, 0, 0) == 7 && cpp("?find@" STR "std@@QEBA_KPEBD_K@Z", U(&a), U("zz"), 0, 0, 0) == UINT64_MAX);
    (void)cpp("??0" STR "std@@QEAA@AEBV01@_K1AEBV?$allocator@D@1@@Z", U(&b), U(&a), 6, 3, 0);
    CHECK(holds(&b, "wor"));
    (void)cpp("?erase@" STR "std@@QEAAAEAV12@_K0@Z", U(&a), 5, 100, 0, 0);
    CHECK(holds(&a, "hello"));
    (void)cpp("?insert@" STR "std@@QEAAAEAV12@_KPEBD0@Z", U(&a), 1, U(a.p), 5, 0); /* from itself */
    CHECK(holds(&a, "hhelloello"));
    (void)cpp("??Y" STR "std@@QEAAAEAV01@D@Z", U(&b), 'd', 0, 0, 0);
    (void)cpp("??Y" STR "std@@QEAAAEAV01@PEBD@Z", U(&b), U("s and a tail beyond the first buffer"), 0, 0, 0);
    CHECK(holds(&b, "words and a tail beyond the first buffer"));
    (void)cpp("??0" STR "std@@QEAA@AEBV01@@Z", U(&c), U(&b), 0, 0, 0);
    CHECK(holds(&c, "words and a tail beyond the first buffer") && c.p != b.p);
    (void)cpp("??4" STR "std@@QEAAAEAV01@PEBD@Z", U(&b), U("abc"), 0, 0, 0);
    (void)cpp("??4" STR "std@@QEAAAEAV01@AEBV01@@Z", U(&c), U(&b), 0, 0, 0);
    CHECK(holds(&c, "abc"));
    CHECK(cpp("??9std@@YA_NAEBV" STR "0@0@Z", U(&b), U(&c), 0, 0, 0) == 0 && cpp("??Mstd@@YA_NAEBV" STR "0@0@Z", U(&b), U(&a), 0, 0, 0) == 1);
    CHECK(cpp("??8std@@YA_NAEBV" STR "0@PEBD@Z", U(&b), U("abc"), 0, 0, 0) == 1 && cpp("??9std@@YA_NAEBV" STR "0@PEBD@Z", U(&b), U("abd"), 0, 0, 0) == 1);
    CHECK(*(char *)(uintptr_t)cpp("??A" STR "std@@QEAAAEAD_K@Z", U(&b), 1, 0, 0, 0) == 'b');
    DTOR(&a);
    (void)cpp("??0" STR "std@@QEAA@_KDAEBV?$allocator@D@1@@Z", U(&a), 4, 'x', 0, 0);
    CHECK(holds(&a, "xxxx"));
    DTOR(&a);
    (void)cpp("??0" STR "std@@QEAA@PEBD_KAEBV?$allocator@D@1@@Z", U(&a), U("a\0b"), 3, 0, 0);
    CHECK(a.len == 3 && memcmp(a.p, "a\0b", 4) == 0);
    DTOR(&a); DTOR(&b); DTOR(&c);
    const size_t before = win32_runtime_active()->pool->offset;
    for (int i = 0; i < 100000; ++i) { CTOR(&a, "again and again"); DTOR(&a); }
    CHECK(win32_runtime_active()->pool->offset == before);
    const uint64_t *npos = win32_msvcp60_lookup_data("MSVCP60.dll", "?npos@" STR "std@@2_KB");
    const char *null = win32_msvcp60_lookup_data("msvcp60.dll", "?_C@?1??_Nullstr@" STR "std@@CAPEBDXZ@4DB");
    CHECK(npos != NULL && *npos == UINT64_MAX && null != NULL && *null == '\0');
}

static void put64(uint8_t *at, uint64_t v) { memcpy(at, &v, 8U); }
static void put32(uint8_t *at, uint32_t v) { memcpy(at, &v, 4U); }
static uint64_t file_dialog(const char *fn, const char *keys, const char *dir, uint32_t flags, uint16_t *file, uint8_t *ofn)
{
    static const uint16_t filter[] = { 'T', 0, '*', '.', 't', 'x', 't', 0, 0 };
    static uint16_t ext[] = { 't', 'x', 't', 0 };
    memset(ofn, 0, 152U);
    put32(ofn, 152U);
    put64(ofn + 24, U(filter));
    put32(ofn + 44, 1U);
    put64(ofn + 48, U(file));
    put32(ofn + 56, 260U);
    put64(ofn + 80, U(w(dir)));
    put32(ofn + 96, flags);
    put64(ofn + 104, U(ext));
    g_keys = keys;
    const uint64_t arg = U(ofn);
    return win32_call_export("comdlg32.dll", fn, &arg);
}

static void test_dialogs(void)
{
    uint8_t ofn[152];
    uint16_t file[260] = { 0 }, name_at = 0;
    CHECK(file_dialog("GetOpenFileNameW", "notes\n", "D:\\", 0x1000U, file, ofn) == 1 && is(file, "D:\\notes.txt"));
    memcpy(&name_at, ofn + 100, 2);
    CHECK(name_at == 3U);
    file[0] = 0;
    CHECK(file_dialog("GetOpenFileNameW", "\x1b", "D:\\", 0U, file, ofn) == 0 && file[0] == 0);
    CHECK(file_dialog("GetOpenFileNameW", "src\nmain.c\n", "D:\\", 0x1000U, file, ofn) == 1 && is(file, "D:\\src\\main.c"));
    file[0] = 0;
    CHECK(file_dialog("GetOpenFileNameW", "none\n\n\x1b", "D:\\", 0x1000U, file, ofn) == 0);
    CHECK(file_dialog("GetSaveFileNameW", "fresh\n", "D:\\SRC", 2U, file, ofn) == 1 && is(file, "D:\\SRC\\fresh.txt"));
    uint8_t cc[72] = { 0 };
    uint32_t ref = 0U;
    const uint64_t arg = U(cc);
    put32(cc + 40, 1U);
    put32(cc + 24, 0x00332211U);
    g_keys = "\n";
    CHECK(win32_call_export("comdlg32.dll", "ChooseColorW", &arg) == 1);
    memcpy(&ref, cc + 24, 4);
    CHECK(ref == 0x00332211U);
    uint8_t cf[104] = { 0 }, lf[92] = { 0 };
    int32_t height = -16, points = 0;
    const uint64_t farg = U(cf);
    memcpy(lf, &height, 4);
    put64(cf + 24, U(lf));
    put32(cf + 36, 0x40U);
    g_keys = "\n";
    CHECK(win32_call_export("comdlg32.dll", "ChooseFontW", &farg) == 1);
    memcpy(&points, cf + 32, 4);
    memcpy(&height, lf, 4);
    CHECK(points == 120 && height == -16);
}

/* What is not there says so: no input method, no drag and drop, no common
 * controls, no pictures in an image list, one question about the token. */
static void test_absent(void)
{
    const uint64_t none[12] = { 0 };
    CHECK(win32_call_export("imm32.dll", "ImmGetContext", none) == 0);
    CHECK(win32_call_export("imm32.dll", "ImmNotifyIME", none) == 0);
    CHECK(win32_call_export("imm32.dll", "ImmSetCompositionWindow", none) == 0);
    CHECK((uint32_t)win32_call_export("ole32.dll", "RegisterDragDrop", none) == 0x80040102U);
    CHECK((uint32_t)win32_call_export("ole32.dll", "RevokeDragDrop", none) == 0x80040102U);
    CHECK(win32_call_export("comctl32.dll", "InitCommonControlsEx", none) == 0);
    const uint64_t size[12] = { 16, 16, 0, 4, 4 };
    uint64_t list[12] = { win32_call_export("comctl32.dll", "ImageList_Create", size) };
    CHECK(list[0] != 0 && (int32_t)win32_call_export("comctl32.dll", "ImageList_AddMasked", list) == -1);
    CHECK(win32_call_export("comctl32.dll", "ImageList_Destroy", list) == 1);

    uint64_t token = 0;
    uint32_t info[4] = { 9U, 9U, 9U, 9U }, len = 0U;
    const uint64_t open[12] = { ~0ULL, 8U, U(&token) };
    CHECK(win32_call_export("advapi32.dll", "OpenProcessToken", open) == 1 && token != 0);
    uint64_t ask[12] = { token, 20U, U(info), 4U, U(&len) };
    CHECK(win32_call_export("advapi32.dll", "GetTokenInformation", ask) == 1 && info[0] == 1U && len == 4U);
    ask[3] = 2U;
    CHECK(win32_call_export("advapi32.dll", "GetTokenInformation", ask) == 0 && len == 4U);
    ask[1] = 1U; /* TokenUser */
    ask[3] = 16U;
    CHECK(win32_call_export("advapi32.dll", "GetTokenInformation", ask) == 0 &&
          win32_get_last_error(win32_runtime_active()) == WIN32_ERROR_NOT_SUPPORTED);
}

int main(void)
{
    enum { POOL = 8 << 20 };
    uint8_t *mem = aligned_alloc(4096, POOL);
    mem_pool_t pool;
    static win32_runtime_t rt;
    if (mem == NULL || mem_pool_init(&pool, mem, POOL) != ERR_OK || win32_runtime_init(&rt, &pool, &g_hooks, "t.exe", "t.exe", 1) != ERR_OK) return 2;
    test_strings();
    test_paths();
    test_shell();
    test_cpp_string();
    test_dialogs();
    test_absent();
    for (size_t i = 5U; i < g_tree_n; ++i) free((void *)(uintptr_t)g_tree[i].path);
    free(mem);
    printf("WIN32_DLLS_TEST=%s checks=%d failed=%d\n", g_failed == 0 ? "PASS" : "FAIL", g_checks, g_failed);
    return g_failed != 0;
}
