/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * SHELL32.dll over the FAT32 volume. Hadeed has no Explorer: there is no
 * tray, app bar, shell namespace object or second program to start, and the
 * functions about those report failure the way Windows does.
 *
 * An item list made here is one item, { cb, 'H', 'D', path }, and an empty
 * item. Foreign item lists are refused. */
#include "user32_internal.h"

#define MAX_PATH_    260U
#define S_OK_        0ULL
#define E_NOTIMPL_   0x80004001ULL
#define E_FAIL_      0x80004005ULL
#define E_INVALIDARG_ 0x80070057ULL
#define ATTR_DIR     0x10U
#define NO_FILE      0xFFFFFFFFU
#define ERROR_NO_ASSOCIATION_ 1155U

static uint16_t *W(uint64_t v) { return (uint16_t *)(uintptr_t)v; }
static uint64_t P(const void *p) { return (uint64_t)(uintptr_t)p; }

static size_t wlen(const uint16_t *s)
{
    size_t n = 0U;
    if (s != NULL) while (s[n] != 0U) ++n;
    return n;
}
static size_t wcopy(uint16_t *d, const uint16_t *s, size_t cap)
{
    size_t i = 0U;
    for (; i + 1U < cap && s[i] != 0U; ++i) d[i] = s[i];
    d[i] = 0U;
    return i;
}
static size_t acopy(uint16_t *d, const char *s, size_t cap)
{
    size_t i = 0U;
    for (; i + 1U < cap && s[i] != '\0'; ++i) d[i] = (uint8_t)s[i];
    d[i] = 0U;
    return i;
}
static uint32_t attributes(const uint16_t *path)
{
    const uint64_t arg = P(path);
    return (uint32_t)win32_call_export("kernel32.dll", "GetFileAttributesW", &arg);
}
static const uint16_t *file_name(const uint16_t *path)
{
    const uint64_t arg = P(path);
    return W(win32_call_export("shlwapi.dll", "PathFindFileNameW", &arg));
}
static void set_error(uint32_t e) { win32_set_last_error(win32_runtime_active(), e); }

/* --- Known folders. Documents live in the root of D:. --- */

static const char *folder(uint32_t csidl)
{
    switch (csidl & 0xFFU) {
    case 0x00U: case 0x05U: case 0x10U: /* desktop, personal, desktop directory */
    case 0x1AU: case 0x1CU: case 0x28U: /* application data, local data, profile */
        return "D:\\";
    case 0x24U: return "C:\\Windows";
    case 0x25U: return "C:\\Windows\\System32";
    default: return NULL;
    }
}
static uint64_t shell_SHGetFolderPathW(const uint64_t *a)
{
    const char *f = folder((uint32_t)a[1]);
    if (a[4] == 0ULL) return E_INVALIDARG_;
    W(a[4])[0] = 0U;
    if (f == NULL) return E_INVALIDARG_;
    (void)acopy(W(a[4]), f, MAX_PATH_);
    return S_OK_;
}
static uint64_t shell_SHGetSpecialFolderPathW(const uint64_t *a)
{
    const uint64_t args[5] = { a[0], a[2], 0ULL, 0ULL, a[1] };
    return shell_SHGetFolderPathW(args) == S_OK_;
}

/* --- Item lists --- */

static const uint16_t *pidl_path(const uint8_t *pidl)
{
    uint16_t cb = 0U;
    if (pidl == NULL) return NULL;
    memcpy(&cb, pidl, 2U);
    if (cb < 6U || cb > 4U + MAX_PATH_ * 2U || pidl[2] != 'H' || pidl[3] != 'D') return NULL;
    return (const uint16_t *)(const void *)(pidl + 4U);
}
static uint64_t pidl_new(const uint16_t *path)
{
    const size_t bytes = (wlen(path) + 1U) * 2U;
    const uint64_t total = 4U + bytes + 2U;
    uint8_t *p = (uint8_t *)(uintptr_t)win32_call_export("ole32.dll", "CoTaskMemAlloc", &total);
    const uint16_t cb = (uint16_t)(4U + bytes);
    if (p == NULL) return 0ULL;
    memset(p, 0, (size_t)total);
    memcpy(p, &cb, 2U);
    p[2] = 'H';
    p[3] = 'D';
    memcpy(p + 4U, path, bytes);
    return P(p);
}
static uint64_t shell_SHGetPathFromIDListW(const uint64_t *a)
{
    const uint16_t *path = pidl_path((const uint8_t *)(uintptr_t)a[0]);
    if (a[1] == 0ULL) return 0ULL;
    W(a[1])[0] = 0U;
    if (path == NULL) return 0ULL;
    (void)wcopy(W(a[1]), path, MAX_PATH_);
    return 1ULL;
}
/* SHGDFIL_FINDDATA only: a WIN32_FIND_DATAW of 592 bytes. */
static uint64_t shell_SHGetDataFromIDListW(const uint64_t *a)
{
    const uint16_t *path = pidl_path((const uint8_t *)(uintptr_t)a[1]);
    uint8_t *out = (uint8_t *)(uintptr_t)a[3];
    if (path == NULL || out == NULL || (uint32_t)a[2] != 1U || (int32_t)a[4] < 592) return E_INVALIDARG_;
    char utf8[MAX_PATH_ * 3U];
    win32_path_info_t info;
    (void)u32_text_in(P(path), 1, -1, utf8, sizeof utf8);
    if (win32_path_info(utf8, &info) != WIN32_ERROR_SUCCESS) return E_FAIL_;
    memset(out, 0, 592U);
    const uint32_t size = (uint32_t)info.size;
    memcpy(out, &info.attributes, 4U);
    memcpy(out + 32U, &size, 4U);
    (void)wcopy((uint16_t *)(void *)(out + 44U), file_name(path), MAX_PATH_);
    return S_OK_;
}
static uint64_t shell_SHGetDesktopFolder(const uint64_t *a)
{
    if (a[0] == 0ULL) return E_INVALIDARG_;
    *(uint64_t *)(uintptr_t)a[0] = 0ULL;
    return E_NOTIMPL_;
}

/* BROWSEINFOW: display name at 16, title at 24. */
static uint64_t shell_SHBrowseForFolderW(const uint64_t *a)
{
    const uint8_t *info = (const uint8_t *)(uintptr_t)a[0];
    uint16_t path[MAX_PATH_] = { 'D', ':', '\\', 0 };
    uint64_t owner = 0ULL, display = 0ULL, title = 0ULL;
    if (info == NULL) return 0ULL;
    memcpy(&owner, info, 8U);
    memcpy(&display, info + 16U, 8U);
    memcpy(&title, info + 24U, 8U);
    if (!win32_pick_path(owner, title, WIN32_PICK_FOLDER, NULL, path, MAX_PATH_)) return 0ULL;
    if (display != 0ULL) (void)wcopy(W(display), file_name(path), MAX_PATH_);
    return pidl_new(path);
}

/* --- Files --- */

/* SHFILEINFOW: hIcon 0, iIcon 8, dwAttributes 12, szDisplayName 16, szTypeName 536. */
static uint64_t shell_SHGetFileInfoW(const uint64_t *a)
{
    uint8_t *out = (uint8_t *)(uintptr_t)a[2];
    const uint32_t flags = (uint32_t)a[4];
    const uint16_t *path = (flags & 0x8U) != 0U ? pidl_path((const uint8_t *)(uintptr_t)a[0]) : W(a[0]);
    if (path == NULL || out == NULL || (uint32_t)a[3] < 696U) return 0ULL;
    const uint32_t attr = (flags & 0x10U) != 0U ? (uint32_t)a[1] : attributes(path); /* USEFILEATTRIBUTES */
    if (attr == NO_FILE) return 0ULL;
    memset(out, 0, 696U);
    if ((flags & 0x200U) != 0U) (void)wcopy((uint16_t *)(void *)(out + 16U), file_name(path), MAX_PATH_);
    if ((flags & 0x400U) != 0U)
        (void)acopy((uint16_t *)(void *)(out + 536U), (attr & ATTR_DIR) != 0U ? "File folder" : "File", 80U);
    if ((flags & 0x800U) != 0U) { /* SFGAO_FILESYSTEM, and SFGAO_FOLDER for a directory */
        const uint32_t sfgao = 0x40000000U | ((attr & ATTR_DIR) != 0U ? 0x20000000U : 0U);
        memcpy(out + 12U, &sfgao, 4U);
    }
    /* Icons and the system image list do not exist. */
    return (flags & (0x100U | 0x4000U)) == 0U;
}

static uint64_t shell_SHCreateDirectoryExW(const uint64_t *a)
{
    char path[MAX_PATH_ * 3U];
    if (a[1] == 0ULL || wlen(W(a[1])) >= MAX_PATH_) return WIN32_ERROR_FILENAME_EXCED_RANGE;
    const size_t n = u32_text_in(a[1], 1, -1, path, sizeof path);
    uint32_t rc = WIN32_ERROR_INVALID_NAME;
    win32_path_info_t info;
    size_t i = n > 1U && path[1] == ':' ? 2U : 0U;
    while (path[i] == '\\' || path[i] == '/') ++i;
    if (n < 2U || path[1] != ':') return WIN32_ERROR_INVALID_NAME; /* the path must be a full one */
    if (win32_path_info(path, &info) == WIN32_ERROR_SUCCESS)
        return (info.attributes & ATTR_DIR) != 0U ? WIN32_ERROR_ALREADY_EXISTS : WIN32_ERROR_FILE_EXISTS;
    while (path[i] != '\0') {
        while (path[i] != '\0' && path[i] != '\\' && path[i] != '/') ++i;
        const char kept = path[i];
        path[i] = '\0';
        rc = win32_path_info(path, &info);
        if (rc == WIN32_ERROR_SUCCESS && (info.attributes & ATTR_DIR) == 0U) rc = WIN32_ERROR_PATH_NOT_FOUND;
        else if (rc != WIN32_ERROR_SUCCESS) rc = win32_make_directory(path);
        path[i] = kept;
        if (rc != WIN32_ERROR_SUCCESS) return rc;
        while (path[i] == '\\' || path[i] == '/') ++i;
    }
    return rc;
}

/* Ordinal 180: the name a new shortcut to a[0] gets in directory a[1]. */
static uint64_t shell_SHGetNewLinkInfoW(const uint64_t *a)
{
    const uint32_t flags = (uint32_t)a[4];
    uint16_t base[MAX_PATH_], name[MAX_PATH_];
    const uint16_t *target = (flags & 0x1U) != 0U ? pidl_path((const uint8_t *)(uintptr_t)a[0]) : W(a[0]);
    int32_t *must_copy = (int32_t *)(uintptr_t)a[3];
    if (must_copy != NULL) *must_copy = 0;
    if (target == NULL || a[1] == 0ULL || a[2] == 0ULL) return 0ULL;
    size_t n = (flags & 0x2U) != 0U ? 0U : acopy(base, "Shortcut to ", MAX_PATH_);
    n += wcopy(base + n, file_name(target), MAX_PATH_ - n);
    const uint64_t strip = P(base);
    const uint64_t ext = win32_call_export("shlwapi.dll", "PathFindExtensionW", &strip);
    if (ext != 0ULL) W(ext)[0] = 0U;
    for (uint32_t i = 1U; i < 1000U; ++i) {
        char tail[24] = "";
        size_t t = 0U;
        if (i > 1U) {
            t = w32_fmt_str(tail, t, sizeof tail, " (");
            t = w32_fmt_u64(tail, t, sizeof tail, i);
            t = w32_fmt_str(tail, t, sizeof tail, ")");
        }
        t = w32_fmt_str(tail, t, sizeof tail, ".lnk");
        n = wcopy(name, W(a[1]), MAX_PATH_);
        if (n > 0U && name[n - 1U] != '\\' && n + 1U < MAX_PATH_) name[n++] = '\\';
        if (n + wlen(base) + t >= MAX_PATH_) return 0ULL;
        n += wcopy(name + n, base, MAX_PATH_ - n);
        (void)acopy(name + n, tail, MAX_PATH_ - n);
        if ((flags & 0x8U) != 0U || attributes(name) == NO_FILE) { /* SHGNLI_NOUNIQUE */
            (void)wcopy(W(a[2]), name, MAX_PATH_);
            return 1ULL;
        }
    }
    return 0ULL;
}

/* One program runs at a time, so nothing can be started from another. */
static uint32_t cannot_open(uint64_t file)
{
    return file == 0ULL || attributes(W(file)) == NO_FILE ? WIN32_ERROR_FILE_NOT_FOUND : ERROR_NO_ASSOCIATION_;
}
static uint64_t shell_ShellExecuteW(const uint64_t *a)
{
    const uint32_t e = cannot_open(a[2]);
    set_error(e);
    return e == WIN32_ERROR_FILE_NOT_FOUND ? 2ULL : 31ULL; /* SE_ERR_FNF, SE_ERR_NOASSOC */
}
/* SHELLEXECUTEINFOW: lpFile 24, hInstApp 56. */
static uint64_t shell_ShellExecuteExW(const uint64_t *a)
{
    uint8_t *info = (uint8_t *)(uintptr_t)a[0];
    uint64_t file = 0ULL;
    if (info == NULL) {
        set_error(WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    memcpy(&file, info + 24U, 8U);
    const uint32_t e = cannot_open(file);
    const uint64_t code = e == WIN32_ERROR_FILE_NOT_FOUND ? 2ULL : 31ULL;
    memcpy(info + 56U, &code, 8U);
    set_error(e);
    return 0ULL;
}

/* --- Dropped files: a global block holding DROPFILES and a list of names --- */

static uint64_t shell_DragAcceptFiles(const uint64_t *a)
{
    u32_window_t *w = u32_window(a[0]);
    if (w == NULL) return 0ULL;
    if ((uint32_t)a[1] != 0U) w->exstyle |= 0x10U;
    else w->exstyle &= ~0x10U;
    return 0ULL;
}
static uint64_t shell_DragQueryFileW(const uint64_t *a)
{
    const uint64_t handle = a[0];
    const uint32_t want = (uint32_t)a[1], cap = (uint32_t)a[3];
    const uint8_t *drop = (const uint8_t *)(uintptr_t)win32_call_export("kernel32.dll", "GlobalLock", &handle);
    uint32_t offset = 0U, wide = 0U, index = 0U;
    uint64_t result = 0ULL;
    if (drop == NULL) return 0ULL;
    memcpy(&offset, drop, 4U);
    memcpy(&wide, drop + 16U, 4U);
    const uint8_t *p = drop + offset;
    for (;; ++index) {
        size_t n = 0U;
        while (wide != 0U ? (p[n * 2U] | p[n * 2U + 1U]) != 0U : p[n] != 0U) ++n;
        if (n == 0U) break;
        if (index == want) {
            result = n;
            if (a[2] != 0ULL && cap != 0U) {
                size_t i = 0U;
                for (; i < n && i + 1U < cap; ++i)
                    W(a[2])[i] = wide != 0U ? (uint16_t)(p[i * 2U] | p[i * 2U + 1U] << 8U) : p[i];
                W(a[2])[i] = 0U;
                result = i;
            }
            break;
        }
        p += (n + 1U) * (wide != 0U ? 2U : 1U);
    }
    if (want == 0xFFFFFFFFU) result = index;
    (void)win32_call_export("kernel32.dll", "GlobalUnlock", &handle);
    return result;
}
static uint64_t shell_DragFinish(const uint64_t *a)
{
    (void)win32_call_export("kernel32.dll", "GlobalFree", a);
    return 0ULL;
}

/* --- What the desktop does not have --- */

static uint64_t shell_SHAppBarMessage(const uint64_t *a) { (void)a; return 0ULL; }
static uint64_t shell_Shell_NotifyIconW(const uint64_t *a) { (void)a; return 0ULL; }
static uint64_t shell_SHAddToRecentDocs(const uint64_t *a) { (void)a; return 0ULL; }

#define E(name, args) { "shell32.dll", #name, 0U, args, shell_##name }
static const win32_export_entry_t g_shell32_exports[] = {
    E(DragAcceptFiles, 2U), E(DragFinish, 1U), E(DragQueryFileW, 4U), E(SHAddToRecentDocs, 2U),
    E(SHAppBarMessage, 2U), E(SHBrowseForFolderW, 1U), E(SHCreateDirectoryExW, 3U), E(SHGetDataFromIDListW, 5U),
    E(SHGetDesktopFolder, 1U), E(SHGetFileInfoW, 5U), E(SHGetFolderPathW, 5U),
    { "shell32.dll", "SHGetNewLinkInfoW", 180U, 5U, shell_SHGetNewLinkInfoW },
    E(SHGetPathFromIDListW, 2U), E(SHGetSpecialFolderPathW, 4U), E(ShellExecuteExW, 1U), E(ShellExecuteW, 6U),
    E(Shell_NotifyIconW, 2U),
};
_Static_assert(sizeof g_shell32_exports / sizeof g_shell32_exports[0] == 17U, "every SHELL32 import of Notepad2");

const win32_export_entry_t *win32_shell32_exports(size_t *out_count)
{
    if (out_count != NULL) *out_count = sizeof g_shell32_exports / sizeof g_shell32_exports[0];
    return g_shell32_exports;
}
