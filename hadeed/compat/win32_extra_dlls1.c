/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "user32_internal.h"
#include "kernel32_extra.h"

/* Guest memory, which goes away with the guest. */
static void *guest_alloc(size_t bytes)
{
    const uint64_t n = bytes;
    return (void *)(uintptr_t)win32_call_export("msvcrt.dll", "malloc", &n);
}
static void guest_free(void *p)
{
    const uint64_t v = (uint64_t)(uintptr_t)p;
    (void)win32_call_export("msvcrt.dll", "free", &v);
}

static int w32x_streq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static win32_api_fn_t w32x_find_user32(const char *name) {
    size_t n = 0;
    const win32_export_entry_t *tbl = win32_user32_exports(&n);
    for (size_t i = 0; i < n; ++i) {
        if (w32x_streq(tbl[i].proc_name, name)) return tbl[i].fn;
    }
    return NULL;
}

/* ==================== ADVAPI32.dll ==================== */
#define IS_TEXT_UNICODE_ASCII16            0x0001U
#define IS_TEXT_UNICODE_REVERSE_ASCII16    0x0010U
#define IS_TEXT_UNICODE_STATISTICS         0x0002U
#define IS_TEXT_UNICODE_REVERSE_STATISTICS 0x0020U
#define IS_TEXT_UNICODE_CONTROLS           0x0004U
#define IS_TEXT_UNICODE_REVERSE_CONTROLS   0x0040U
#define IS_TEXT_UNICODE_SIGNATURE          0x0008U
#define IS_TEXT_UNICODE_REVERSE_SIGNATURE  0x0080U
#define IS_TEXT_UNICODE_ILLEGAL_CHARS      0x0100U
#define IS_TEXT_UNICODE_ODD_LENGTH         0x0200U
#define IS_TEXT_UNICODE_NULL_BYTES         0x1000U

static uint64_t adv_IsTextUnicode(const uint64_t *args) {
    const uint8_t *buf = (const uint8_t *)(uintptr_t)args[0];
    int size = (int)(int32_t)args[1];
    uint32_t *lpi = (uint32_t *)(uintptr_t)args[2];
    uint32_t mask = lpi ? *lpi : 0xFFFFU;
    uint32_t res = 0U;

    if (!buf || size < 2) {
        if (lpi) *lpi = (size & 1) ? IS_TEXT_UNICODE_ODD_LENGTH : 0U;
        return 0ULL;
    }
    if (size & 1) {
        res |= IS_TEXT_UNICODE_ODD_LENGTH;
        if (lpi) *lpi = res & mask;
        return 0ULL;
    }

    if (buf[0] == 0xFFU && buf[1] == 0xFEU) res |= IS_TEXT_UNICODE_SIGNATURE;
    if (buf[0] == 0xFEU && buf[1] == 0xFFU) res |= IS_TEXT_UNICODE_REVERSE_SIGNATURE;

    int ascii16 = 0, rev_ascii16 = 0, nulls = 0;
    int pairs = size / 2;
    for (int i = 0; i < pairs; ++i) {
        uint8_t b0 = buf[i * 2];
        uint8_t b1 = buf[i * 2 + 1];
        if (b0 == 0U || b1 == 0U) nulls = 1;
        if (b1 == 0U && b0 >= 0x20U && b0 < 0x7FU) ascii16++;
        if (b0 == 0U && b1 >= 0x20U && b1 < 0x7FU) rev_ascii16++;
    }
    if (nulls) res |= IS_TEXT_UNICODE_NULL_BYTES;
    if (ascii16 > pairs / 2) res |= IS_TEXT_UNICODE_ASCII16 | IS_TEXT_UNICODE_STATISTICS;
    if (rev_ascii16 > pairs / 2) res |= IS_TEXT_UNICODE_REVERSE_ASCII16 | IS_TEXT_UNICODE_REVERSE_STATISTICS;

    uint32_t out = res & mask;
    if (lpi) *lpi = out;
    return out ? 1ULL : 0ULL;
}

/* One process, with one token. It has every right there is, so the only thing
 * that can be asked of the token is whether it is elevated. */
#define ADV_TOKEN 0x544F4B01ULL
#define ADV_TOKEN_ELEVATION 20U

static uint64_t adv_fail(uint32_t error) {
    win32_set_last_error(win32_runtime_active(), error);
    return 0ULL;
}

static uint64_t adv_OpenProcessToken(const uint64_t *args) {
    uint64_t *tok = (uint64_t *)(uintptr_t)args[2];
    if (args[0] != ~0ULL) return adv_fail(WIN32_ERROR_INVALID_HANDLE); /* GetCurrentProcess() */
    if (!tok) return adv_fail(WIN32_ERROR_INVALID_PARAMETER);
    *tok = ADV_TOKEN;
    return 1ULL;
}

static uint64_t adv_GetTokenInformation(const uint64_t *args) {
    uint32_t info_class = (uint32_t)args[1];
    void *info = (void *)(uintptr_t)args[2];
    uint32_t len = (uint32_t)args[3];
    uint32_t *ret_len = (uint32_t *)(uintptr_t)args[4];

    if (args[0] != ADV_TOKEN) return adv_fail(WIN32_ERROR_INVALID_HANDLE);
    if (info_class != ADV_TOKEN_ELEVATION) return adv_fail(WIN32_ERROR_NOT_SUPPORTED);
    if (ret_len) *ret_len = 4U;
    if (!info || len < 4U) return adv_fail(WIN32_ERROR_INSUFFICIENT_BUFFER);
    *(uint32_t *)info = 1U;
    return 1ULL;
}

/* ==================== IMM32.dll ==================== */
/* There is no input method, so no window has an input context, and what needs
 * one fails, as on Windows for a window without one. */
static uint64_t imm_GetContext(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

static uint64_t imm_ReleaseContext(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

static uint64_t imm_GetCompositionStringW(const uint64_t *args) {
    uint16_t *buf = (uint16_t *)(uintptr_t)args[2];
    uint32_t len = (uint32_t)args[3];
    if (buf && len >= 2U) buf[0] = 0U;
    return 0ULL;
}

static uint64_t imm_SetCompositionFontA(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

static uint64_t imm_NotifyIME(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

static uint64_t imm_SetCompositionWindow(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

/* ==================== ole32.dll ==================== */
static uint64_t ole_CoInitialize(const uint64_t *args) { (void)args; return 0ULL; }
static uint64_t ole_CoUninitialize(const uint64_t *args) { (void)args; return 0ULL; }
static uint64_t ole_OleInitialize(const uint64_t *args) { (void)args; return 0ULL; }
static uint64_t ole_OleUninitialize(const uint64_t *args) { (void)args; return 0ULL; }

static uint64_t ole_CoTaskMemAlloc(const uint64_t *args) {
    size_t cb = (size_t)args[0];
    return (uint64_t)(uintptr_t)guest_alloc(cb ? cb : 1U);
}

static uint64_t ole_CoTaskMemFree(const uint64_t *args) {
    guest_free((void *)(uintptr_t)args[0]);
    return 0ULL;
}

/* Nothing can be dragged onto a window, so no drop target is taken. */
#define OLE_E_NOTIMPL 0x80004001ULL
#define OLE_DRAGDROP_E_NOTREGISTERED 0x80040100ULL
#define OLE_DRAGDROP_E_INVALIDHWND 0x80040102ULL

static uint64_t ole_window_or(const uint64_t *args, uint64_t otherwise) {
    const win32_api_fn_t is_window = w32x_find_user32("IsWindow");
    const uint64_t window[1] = { args[0] };
    return is_window && is_window(window) ? otherwise : OLE_DRAGDROP_E_INVALIDHWND;
}
static uint64_t ole_RegisterDragDrop(const uint64_t *args) { return ole_window_or(args, OLE_E_NOTIMPL); }
static uint64_t ole_RevokeDragDrop(const uint64_t *args) { return ole_window_or(args, OLE_DRAGDROP_E_NOTREGISTERED); }
static uint64_t ole_DoDragDrop(const uint64_t *args) {
    uint32_t *effect = (uint32_t *)(uintptr_t)args[3];
    if (effect) *effect = 0U;
    return 0x00040101ULL; /* DRAGDROP_S_CANCEL */
}

static uint64_t ole_CoCreateInstance(const uint64_t *args) {
    uint64_t *ppv = (uint64_t *)(uintptr_t)args[4];
    if (ppv) *ppv = 0ULL;
    return 0x80040154ULL; /* REGDB_E_CLASSNOTREG */
}

/* ==================== COMDLG32.dll ==================== */

#define PATH_UNITS 260U
#define PATH_BYTES (PATH_UNITS * 3U)
#define DLG_ID_LIST 100U
#define DLG_ID_EDIT 101U
#define DLG_OK      1
#define DLG_CANCEL  2
#define LB_ADD      0x180U
#define LB_INSERT   0x181U
#define LB_RESET    0x184U
#define LB_SETSEL   0x186U
#define LB_GETSEL   0x188U
#define LB_GETTEXT_ 0x189U
#define CDERR_NONE  0U

/* A modal window with a line of text, a list, an edit field and two buttons. */
typedef struct {
    win32_hwnd_t box, label, list, edit, owner;
    int owner_was_enabled;
    int selected; /* list row last seen */
} dialog_t;

static uint64_t ptr64(const void *p) { return (uint64_t)(uintptr_t)p; }

static int dialog_open(dialog_t *d, uint64_t owner, const char *title, const char *ok, int cy_list)
{
    win32_runtime_t *rt = win32_runtime_active();
    memset(d, 0, sizeof *d);
    d->selected = -1;
    if (rt == NULL || rt->hooks == NULL || rt->hooks->wait_input == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED); /* nobody could answer */
        return 0;
    }
    const win32_platform_hooks_t *h = rt->hooks;
    const int pad = 14, cx = 520, cy = pad + 24 + cy_list + 10 + 28 + 14 + 32 + pad;
    const int w = cx + 2 * U32_BORDER_W, full = cy + 2 * U32_BORDER_W + U32_CAPTION_H;
    const int sw = h->fb_width != NULL ? h->fb_width(h->ctx) : 1024, sh = h->fb_height != NULL ? h->fb_height(h->ctx) : 768;
    const uint32_t child = WS_CHILD_ | WIN32_WS_VISIBLE;
    d->owner = owner;
    d->box = u32_create(0U, "#32770", 0ULL, title, WS_CAPTION_ | WS_SYSMENU_ | WS_POPUP_, (sw - w) / 2, (sh - full) / 2,
                        w, full, owner, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    if (d->box == 0ULL) return 0;
    int y = pad;
    d->label = u32_create(0U, "STATIC", 0ULL, "", child, pad, y, cx - 2 * pad, 22, d->box, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    y += 24;
    d->list = u32_create(WS_EX_CLIENTEDGE_, "LISTBOX", 0ULL, "", child | WS_TABSTOP_ | WS_BORDER_ | 1U, pad, y, cx - 2 * pad, cy_list,
                         d->box, DLG_ID_LIST, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    y += cy_list + 10;
    d->edit = u32_create(WS_EX_CLIENTEDGE_, "EDIT", 0ULL, "", child | WS_TABSTOP_ | WS_BORDER_ | 0x80U, pad, y, cx - 2 * pad, 28,
                         d->box, DLG_ID_EDIT, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    y += 28 + 14;
    const win32_hwnd_t yes = u32_create(0U, "BUTTON", 0ULL, ok, child | WS_TABSTOP_ | 1U, cx - pad - 202, y, 96, 32,
                                        d->box, (uint64_t)DLG_OK, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    const win32_hwnd_t no = u32_create(0U, "BUTTON", 0ULL, "Cancel", child | WS_TABSTOP_, cx - pad - 96, y, 96, 32,
                                       d->box, (uint64_t)DLG_CANCEL, 0ULL, 0ULL, 0ULL, 0ULL, 0);
    u32_window_t *box = u32_window(d->box);
    if (box == NULL || d->label == 0ULL || d->list == 0ULL || d->edit == 0ULL || yes == 0ULL || no == 0ULL) {
        u32_destroy(d->box);
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    box->count = 2;
    box->last_focus = d->edit;
    u32_window_t *o = u32_window(owner);
    d->owner_was_enabled = o != NULL && o->enabled;
    if (d->owner_was_enabled) o->enabled = 0U;
    (void)u32_show(d->box, WIN32_SW_SHOW);
    return 1;
}

/* Runs until a button is chosen (DLG_OK or DLG_CANCEL) or the list row
 * changes (0). A double click on a row chooses OK. */
static int dialog_run(dialog_t *d)
{
    u32_window_t *w = NULL;
    while ((w = u32_window(d->box)) != NULL) {
        WIN32_MSG m;
        if (w->state != 0) {
            const int state = w->state;
            w->state = 0;
            return state;
        }
        const int row = (int)(int32_t)u32_send(d->list, LB_GETSEL, 0ULL, 0ULL, 0);
        if (row != d->selected) {
            d->selected = row;
            if (row >= 0) return 0;
        }
        if (!u32_get_message(&m, 0ULL, 0U, 0U)) {
            u32_repost_quit(m.wParam);
            return DLG_CANCEL;
        }
        const int chosen = m.message == WM_LBUTTONDBLCLK_ && m.hwnd == d->list;
        if (!u32_dialog_message(d->box, &m, 0)) {
            (void)u32_translate(&m);
            (void)u32_dispatch(&m, 0);
        }
        if (chosen && u32_send(d->list, LB_GETSEL, 0ULL, 0ULL, 0) != UINT64_MAX) return DLG_OK;
    }
    return DLG_CANCEL;
}

static void dialog_close(dialog_t *d)
{
    u32_window_t *o = u32_window(d->owner);
    if (o != NULL && d->owner_was_enabled) o->enabled = 1U;
    u32_destroy(d->box);
}

static void set_text(win32_hwnd_t h, const char *utf8) { (void)u32_send(h, WM_SETTEXT_, 0ULL, ptr64(utf8), 0); }
static void row_text(const dialog_t *d, char *out, size_t cap)
{
    char row[PATH_BYTES + 4U] = "";
    if (d->selected >= 0) (void)u32_send(d->list, LB_GETTEXT_, (uint64_t)d->selected, ptr64(row), 0);
    (void)w32_strlcpy(out, row, cap);
}

/* --- File picker --- */

static int is_slash(char c) { return c == '\\' || c == '/'; }

/* "X:\dir" without a separator at its end, except for the root. */
static void trim_slash(char *p)
{
    size_t n = w32_strlen(p);
    while (n > 3U && is_slash(p[n - 1U])) p[--n] = '\0';
}
static void go_up(char *dir)
{
    size_t n = w32_strlen(dir);
    while (n > 3U && !is_slash(dir[n - 1U])) --n;
    dir[n] = '\0';
    trim_slash(dir);
}
/* what, taken from dir unless it is a full path. Returns 0 when too long. */
static int join(char *out, size_t cap, const char *dir, const char *what)
{
    size_t n = 0U;
    if (!(what[0] != '\0' && what[1] == ':')) {
        n = w32_strlcpy(out, dir, cap);
        if (is_slash(what[0])) n = n > 2U ? 2U : n;
        else if (n > 0U && !is_slash(out[n - 1U]) && n + 1U < cap) out[n++] = '\\';
    }
    if (n + w32_strlen(what) >= cap) return 0;
    (void)w32_strlcpy(out + n, what, cap - n);
    return 1;
}
static int is_directory(const char *path)
{
    win32_path_info_t info;
    return win32_path_info(path, &info) == WIN32_ERROR_SUCCESS && (info.attributes & 0x10U) != 0U;
}

static int matches(const char *name, const uint16_t *filter)
{
    uint16_t wide[PATH_UNITS];
    if (filter == NULL || filter[0] == 0U) return 1;
    (void)u32_text_out(ptr64(wide), 1, PATH_UNITS, name);
    const uint64_t args[2] = { ptr64(wide), ptr64(filter) };
    return win32_call_export("shlwapi.dll", "PathMatchSpecW", args) != 0ULL;
}

static void fill_list(dialog_t *d, const char *dir, int mode, const uint16_t *filter)
{
    const win32_runtime_t *rt = win32_runtime_active();
    char row[PATH_BYTES + 4U];
    win32_path_info_t e;
    uint32_t folders = 0U;
    set_text(d->label, dir);
    (void)u32_send(d->list, LB_RESET, 0ULL, 0ULL, 0);
    d->selected = -1;
    if (w32_strlen(dir) > 3U) {
        (void)u32_send(d->list, LB_ADD, 0ULL, ptr64("[..]"), 0);
        ++folders;
    }
    if (rt->hooks->dir_entry == NULL) return;
    memset(&e, 0, sizeof e);
    for (uint32_t i = 0U; rt->hooks->dir_entry(rt->hooks->ctx, dir, i, &e) == WIN32_ERROR_SUCCESS; ++i) {
        if ((e.attributes & 0x6U) != 0U) continue; /* hidden, system */
        if ((e.attributes & 0x10U) != 0U) {
            size_t n = w32_fmt_str(row, 0U, sizeof row, "[");
            n = w32_fmt_str(row, n, sizeof row, e.name);
            (void)w32_fmt_str(row, n, sizeof row, "]");
            (void)u32_send(d->list, LB_INSERT, folders++, ptr64(row), 0);
        } else if (mode != WIN32_PICK_FOLDER && matches(e.name, filter)) {
            if ((int64_t)u32_send(d->list, LB_ADD, 0ULL, ptr64(e.name), 0) < 0) break; /* no room for more */
        }
    }
}

/* path in and out, UTF-8. flags are OFN_ ones; extension without its dot. */
static int pick(uint64_t owner, const char *title, int mode, const uint16_t *filter, uint32_t flags,
                const char *extension, const char *start_dir, char *path, size_t cap)
{
    static const char *const verbs[] = { "Open", "Save", "Choose" };
    char dir[PATH_BYTES] = "D:\\", name[PATH_BYTES], full[PATH_BYTES];
    uint16_t own_filter[64];
    dialog_t d;
    int picked = 0;
    size_t cut = 0U;

    if (start_dir != NULL && start_dir[0] != '\0' && start_dir[1] == ':' && is_directory(start_dir))
        (void)w32_strlcpy(dir, start_dir, sizeof dir);
    (void)w32_strlcpy(name, path, sizeof name);
    if (mode == WIN32_PICK_FOLDER) {
        if (name[0] != '\0' && is_directory(name)) (void)w32_strlcpy(dir, name, sizeof dir);
        name[0] = '\0';
    } else {
        for (size_t i = 0U; name[i] != '\0'; ++i) if (is_slash(name[i])) cut = i + 1U;
        if (cut != 0U && name[1] == ':') {
            (void)w32_strlcpy(full, name, sizeof full);
            full[cut] = '\0';
            if (is_directory(full)) (void)w32_strlcpy(dir, full, sizeof dir);
        }
        if (cut != 0U) memmove(name, name + cut, w32_strlen(name + cut) + 1U);
    }
    trim_slash(dir);
    if (!dialog_open(&d, owner, title, verbs[mode], 260)) return 0;
    fill_list(&d, dir, mode, filter);
    set_text(d.edit, name);

    for (;;) {
        const int what = dialog_run(&d);
        if (what == DLG_CANCEL) break;
        row_text(&d, full, sizeof full);
        const size_t row_n = w32_strlen(full);
        const int folder_row = row_n > 2U && full[0] == '[' && full[row_n - 1U] == ']';
        if (what == 0) { /* another row: show its name */
            if (!folder_row) set_text(d.edit, full);
            else if (mode != WIN32_PICK_SAVE) set_text(d.edit, "");
            continue;
        }
        (void)u32_send(d.edit, WM_GETTEXT_, sizeof name, ptr64(name), 0);
        if (folder_row && (name[0] == '\0' || u32_focus() == d.list)) {
            full[row_n - 1U] = '\0';
            if (w32_streq(full + 1, "..")) go_up(dir);
            else if (join(name, sizeof name, dir, full + 1)) (void)w32_strlcpy(dir, name, sizeof dir);
            fill_list(&d, dir, mode, filter);
            continue;
        }
        if (mode == WIN32_PICK_FOLDER && name[0] == '\0') {
            (void)w32_strlcpy(path, dir, cap);
            picked = 1;
            break;
        }
        if (name[0] == '\0') continue;
        int wild = 0;
        for (size_t i = 0U; name[i] != '\0'; ++i) wild |= name[i] == '*' || name[i] == '?';
        if (wild) { /* a pattern replaces the filter */
            (void)u32_text_out(ptr64(own_filter), 1, 64U, name);
            filter = own_filter;
            fill_list(&d, dir, mode, filter);
            continue;
        }
        if (!join(full, sizeof full, dir, name)) {
            (void)u32_message_box(d.box, "The path is too long.", title, 0x30U);
            continue;
        }
        if (is_directory(full)) {
            trim_slash(full);
            (void)w32_strlcpy(dir, full, sizeof dir);
            if (mode == WIN32_PICK_FOLDER) {
                (void)w32_strlcpy(path, dir, cap);
                picked = 1;
                break;
            }
            set_text(d.edit, "");
            fill_list(&d, dir, mode, filter);
            continue;
        }
        win32_path_info_t info;
        uint32_t err = win32_path_info(full, &info);
        if (err != WIN32_ERROR_SUCCESS && extension != NULL && extension[0] != '\0') {
            int dotted = 0;
            for (size_t i = 0U; full[i] != '\0'; ++i) dotted = full[i] == '.' ? 1 : is_slash(full[i]) ? 0 : dotted;
            const size_t n = w32_strlen(full);
            if (!dotted && n + 1U + w32_strlen(extension) < sizeof full) {
                full[n] = '.';
                (void)w32_strlcpy(full + n + 1U, extension, sizeof full - n - 1U);
                err = win32_path_info(full, &info);
            }
        }
        if (mode == WIN32_PICK_FOLDER || (mode == WIN32_PICK_OPEN && err != WIN32_ERROR_SUCCESS && (flags & 0x1000U) != 0U)) {
            (void)u32_message_box(d.box, "There is no file or folder with this name.", title, 0x30U);
            continue;
        }
        if (err != WIN32_ERROR_SUCCESS) { /* a new file needs its directory */
            (void)w32_strlcpy(name, full, sizeof name);
            go_up(name);
            if (!is_directory(name)) {
                (void)u32_message_box(d.box, "There is no such folder.", title, 0x30U);
                continue;
            }
        } else if (mode == WIN32_PICK_SAVE && (flags & 0x2U) != 0U &&
                   u32_message_box(d.box, "The file exists. Replace it?", title, 0x134U) != 6ULL) {
            continue;
        }
        (void)w32_strlcpy(path, full, cap);
        picked = 1;
        break;
    }
    dialog_close(&d);
    return picked;
}

int win32_pick_path(uint64_t owner, uint64_t wide_title, int mode, const uint16_t *filter,
                    uint16_t *path, size_t cap)
{
    char title[128], utf8[PATH_BYTES];
    (void)u32_text_in(wide_title, 1, -1, title, sizeof title);
    (void)u32_text_in(ptr64(path), 1, -1, utf8, sizeof utf8);
    if (!pick(owner, title[0] != '\0' ? title : "Choose a folder", mode, filter, 0U, NULL, NULL, utf8, sizeof utf8)) return 0;
    if (u32_text_units(utf8, 1) >= cap) return 0;
    (void)u32_text_out(ptr64(path), 1, cap, utf8);
    return 1;
}

static uint32_t g_dialog_error; /* CommDlgExtendedError */

/* OPENFILENAMEW on x64: owner 8, filter 24, filter index 44, file 48 and its
 * size 56, file title 64 and its size 72, initial directory 80, title 88,
 * flags 96, name offset 100, extension offset 102, default extension 104. */
static uint64_t file_dialog(uint64_t arg, int mode)
{
    uint8_t *o = (uint8_t *)(uintptr_t)arg;
    uint64_t owner = 0ULL, filter = 0ULL, file = 0ULL, file_title = 0ULL, start = 0ULL, title = 0ULL, ext = 0ULL;
    uint32_t index = 0U, cap = 0U, title_cap = 0U, flags = 0U;
    char path[PATH_BYTES], dir[PATH_BYTES], heading[128], extension[32];
    g_dialog_error = CDERR_NONE;
    if (o == NULL) {
        g_dialog_error = 2U; /* CDERR_INITIALIZATION */
        return 0ULL;
    }
    memcpy(&owner, o + 8U, 8U);
    memcpy(&filter, o + 24U, 8U);
    memcpy(&index, o + 44U, 4U);
    memcpy(&file, o + 48U, 8U);
    memcpy(&cap, o + 56U, 4U);
    memcpy(&file_title, o + 64U, 8U);
    memcpy(&title_cap, o + 72U, 4U);
    memcpy(&start, o + 80U, 8U);
    memcpy(&title, o + 88U, 8U);
    memcpy(&flags, o + 96U, 4U);
    memcpy(&ext, o + 104U, 8U);
    if (file == 0ULL || cap == 0U) {
        g_dialog_error = 0x3003U; /* FNERR_BUFFERTOOSMALL */
        return 0ULL;
    }
    const uint16_t *pattern = NULL; /* pairs of name and pattern, ended by an empty string */
    if (filter != 0ULL) {
        const uint16_t *f = (const uint16_t *)(uintptr_t)filter;
        for (uint32_t i = 1U; *f != 0U; ++i) {
            while (*f++ != 0U) { }
            if (i == (index != 0U ? index : 1U)) pattern = f;
            if (*f == 0U) break;
            while (*f++ != 0U) { }
        }
    }
    (void)u32_text_in(file, 1, -1, path, sizeof path);
    (void)u32_text_in(start, 1, -1, dir, sizeof dir);
    (void)u32_text_in(title, 1, -1, heading, sizeof heading);
    (void)u32_text_in(ext, 1, -1, extension, sizeof extension);
    if (heading[0] == '\0') (void)w32_strlcpy(heading, mode == WIN32_PICK_SAVE ? "Save As" : "Open", sizeof heading);
    if (!pick(owner, heading, mode, pattern, flags, extension, dir, path, sizeof path)) return 0ULL;
    const size_t units = u32_text_units(path, 1);
    if (units + 1U > cap) {
        g_dialog_error = 0x3003U;
        *(uint16_t *)(uintptr_t)file = (uint16_t)(units + 1U);
        return 0ULL;
    }
    (void)u32_text_out(file, 1, cap, path);
    const uint16_t *wide = (const uint16_t *)(uintptr_t)file;
    uint16_t name_at = 0U, ext_at = 0U;
    for (uint16_t i = 0U; wide[i] != 0U; ++i) {
        if (wide[i] == '\\' || wide[i] == '/') {
            name_at = (uint16_t)(i + 1U);
            ext_at = 0U;
        } else if (wide[i] == '.') {
            ext_at = (uint16_t)(i + 1U);
        }
    }
    memcpy(o + 100U, &name_at, 2U);
    memcpy(o + 102U, &ext_at, 2U);
    if (file_title != 0ULL && title_cap > units - name_at) {
        uint16_t *t = (uint16_t *)(uintptr_t)file_title;
        memcpy(t, wide + name_at, (units - name_at + 1U) * 2U);
    }
    return 1ULL;
}
static uint64_t cdlg_GetOpenFileNameW(const uint64_t *args) { return file_dialog(args[0], WIN32_PICK_OPEN); }
static uint64_t cdlg_GetSaveFileNameW(const uint64_t *args) { return file_dialog(args[0], WIN32_PICK_SAVE); }
static uint64_t cdlg_CommDlgExtendedError(const uint64_t *args) { (void)args; return g_dialog_error; }

/* --- Colours: names to pick from, or RRGGBB typed in --- */

static const struct { const char *name; uint32_t rgb; } g_colors[] = {
    { "Black", 0x000000U }, { "Maroon", 0x800000U }, { "Green", 0x008000U }, { "Olive", 0x808000U },
    { "Navy", 0x000080U }, { "Purple", 0x800080U }, { "Teal", 0x008080U }, { "Gray", 0x808080U },
    { "Silver", 0xC0C0C0U }, { "Red", 0xFF0000U }, { "Lime", 0x00FF00U }, { "Yellow", 0xFFFF00U },
    { "Blue", 0x0000FFU }, { "Fuchsia", 0xFF00FFU }, { "Aqua", 0x00FFFFU }, { "White", 0xFFFFFFU },
};
#define COLOR_COUNT (sizeof g_colors / sizeof g_colors[0])

static void hex_color(char out[7], uint32_t rgb)
{
    static const char digits[] = "0123456789ABCDEF";
    for (unsigned i = 0U; i < 6U; ++i) out[i] = digits[rgb >> (20U - 4U * i) & 15U];
    out[6] = '\0';
}
static int parse_color(const char *s, uint32_t *rgb)
{
    uint32_t v = 0U;
    unsigned n = 0U;
    if (*s == '#') ++s;
    for (; s[n] != '\0'; ++n) {
        const char c = w32_tolower(s[n]);
        if (n == 6U || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
        v = v << 4U | (uint32_t)(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    *rgb = v;
    return n == 6U;
}
static uint32_t swap_rb(uint32_t c) { return (c & 0xFF00U) | (c >> 16U & 0xFFU) | (c & 0xFFU) << 16U; }

/* CHOOSECOLORW on x64: owner 8, result 24, custom colours 32, flags 40. */
static uint64_t cdlg_ChooseColorW(const uint64_t *args)
{
    uint8_t *c = (uint8_t *)(uintptr_t)args[0];
    uint64_t owner = 0ULL, custom = 0ULL;
    uint32_t flags = 0U, ref = 0U, rgb = 0U;
    char text[64];
    dialog_t d;
    uint64_t ok = 0ULL;
    g_dialog_error = CDERR_NONE;
    if (c == NULL) {
        g_dialog_error = 2U;
        return 0ULL;
    }
    memcpy(&owner, c + 8U, 8U);
    memcpy(&ref, c + 24U, 4U);
    memcpy(&custom, c + 32U, 8U);
    memcpy(&flags, c + 40U, 4U);
    if ((flags & 1U) != 0U) rgb = swap_rb(ref); /* CC_RGBINIT */
    if (!dialog_open(&d, owner, "Color", "OK", 240)) return 0ULL;
    set_text(d.label, "Choose a color, or type it as RRGGBB:");
    for (size_t i = 0U; i < COLOR_COUNT; ++i) (void)u32_send(d.list, LB_ADD, 0ULL, ptr64(g_colors[i].name), 0);
    for (unsigned i = 0U; custom != 0ULL && i < 16U; ++i) {
        size_t n = w32_fmt_str(text, 0U, sizeof text, "Custom ");
        n = w32_fmt_u64(text, n, sizeof text, i + 1U);
        (void)u32_send(d.list, LB_ADD, 0ULL, ptr64(text), 0);
    }
    hex_color(text, rgb);
    set_text(d.edit, text);
    for (;;) {
        const int what = dialog_run(&d);
        if (what == DLG_CANCEL) break;
        if (what == 0) {
            uint32_t v = 0U;
            if ((size_t)d.selected < COLOR_COUNT) v = g_colors[d.selected].rgb;
            else memcpy(&v, (const uint8_t *)(uintptr_t)custom + 4U * ((size_t)d.selected - COLOR_COUNT), 4U);
            hex_color(text, (size_t)d.selected < COLOR_COUNT ? v : swap_rb(v));
            set_text(d.edit, text);
            continue;
        }
        (void)u32_send(d.edit, WM_GETTEXT_, sizeof text, ptr64(text), 0);
        if (parse_color(text, &rgb)) {
            ref = swap_rb(rgb);
            memcpy(c + 24U, &ref, 4U);
            ok = 1ULL;
            break;
        }
        (void)u32_message_box(d.box, "Type six digits from 0 to F, such as 1F6FEB.", "Color", 0x30U);
    }
    dialog_close(&d);
    return ok;
}

/* CHOOSEFONTW on x64: owner 8, LOGFONTW 24, size in tenths of a point 32,
 * flags 36, size limits 92 and 96. Hadeed has one face, so the size is what
 * there is to choose. A logical inch is 96 pixels. */
static uint64_t cdlg_ChooseFontW(const uint64_t *args)
{
    static const uint8_t sizes[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72 };
    uint8_t *c = (uint8_t *)(uintptr_t)args[0];
    uint64_t owner = 0ULL, font = 0ULL;
    uint32_t flags = 0U, low = 1U, high = 400U, points = 10U;
    char text[64];
    dialog_t d;
    uint64_t ok = 0ULL;
    g_dialog_error = CDERR_NONE;
    if (c != NULL) memcpy(&font, c + 24U, 8U);
    if (font == 0ULL) {
        g_dialog_error = 2U;
        return 0ULL;
    }
    memcpy(&owner, c + 8U, 8U);
    memcpy(&flags, c + 36U, 4U);
    if ((flags & 0x2000U) != 0U) { /* CF_LIMITSIZE */
        memcpy(&low, c + 92U, 4U);
        memcpy(&high, c + 96U, 4U);
    }
    if ((flags & 0x40U) != 0U) { /* CF_INITTOLOGFONTSTRUCT */
        int32_t height = 0;
        memcpy(&height, (const uint8_t *)(uintptr_t)font, 4U);
        const uint32_t px = height < 0 ? 0U - (uint32_t)height : (uint32_t)height;
        if (px != 0U && px < 1000U) points = (px * 72U + 48U) / 96U;
    }
    if (!dialog_open(&d, owner, "Font", "OK", 240)) return 0ULL;
    set_text(d.label, "Size in points:");
    for (size_t i = 0U; i < sizeof sizes; ++i) {
        (void)w32_fmt_u64(text, 0U, sizeof text, sizes[i]);
        (void)u32_send(d.list, LB_ADD, 0ULL, ptr64(text), 0);
    }
    (void)w32_fmt_u64(text, 0U, sizeof text, points);
    set_text(d.edit, text);
    for (;;) {
        const int what = dialog_run(&d);
        if (what == DLG_CANCEL) break;
        if (what == 0) {
            row_text(&d, text, sizeof text);
            set_text(d.edit, text);
            continue;
        }
        (void)u32_send(d.edit, WM_GETTEXT_, sizeof text, ptr64(text), 0);
        uint32_t v = 0U;
        size_t n = 0U;
        for (; n < 4U && text[n] >= '0' && text[n] <= '9'; ++n) v = v * 10U + (uint32_t)(text[n] - '0');
        if (n != 0U && text[n] == '\0' && v >= low && v <= high) {
            const int32_t height = -(int32_t)((v * 96U + 36U) / 72U), tenths = (int32_t)(v * 10U);
            const uint16_t type = 0x2000U; /* SCREEN_FONTTYPE */
            memcpy((uint8_t *)(uintptr_t)font, &height, 4U);
            memcpy(c + 32U, &tenths, 4U);
            memcpy(c + 88U, &type, 2U);
            ok = 1ULL;
            break;
        }
        (void)u32_message_box(d.box, "This is not a size the program accepts.", "Font", 0x30U);
    }
    dialog_close(&d);
    return ok;
}

/* There is no printer: the error a machine without one gives. */
static uint64_t cdlg_no_printer(const uint64_t *args)
{
    (void)args;
    g_dialog_error = 0x1008U; /* PDERR_NODEFAULTPRN */
    return 0ULL;
}

/* ==================== COMCTL32.dll ==================== */
typedef struct {
    int cx;
    int cy;
    uint32_t flags;
    int count;
} w32_himl_t;

/* No common control class is registered here: a window of one cannot be made. */
static uint64_t cctl_InitCommonControlsEx(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

static uint64_t cctl_ImageList_Create(const uint64_t *args) {
    w32_himl_t *iml = (w32_himl_t *)guest_alloc(sizeof(w32_himl_t));
    if (!iml) return 0ULL;
    iml->cx = (int)(int32_t)args[0];
    iml->cy = (int)(int32_t)args[1];
    iml->flags = (uint32_t)args[2];
    iml->count = 0;
    return (uint64_t)(uintptr_t)iml;
}

static uint64_t cctl_ImageList_Destroy(const uint64_t *args) {
    w32_himl_t *iml = (w32_himl_t *)(uintptr_t)args[0];
    if (!iml) return 0ULL;
    guest_free(iml);
    return 1ULL;
}

/* An image list holds no pictures here, so none can be added. */
static uint64_t cctl_ImageList_AddMasked(const uint64_t *args) {
    (void)args;
    return (uint64_t)(int64_t)-1;
}

static uint64_t cctl_CreateStatusWindowW(const uint64_t *args) {
    win32_api_fn_t cw = w32x_find_user32("CreateWindowExW");
    if (!cw) return 0ULL;
    static const uint16_t cls[] = { 'm','s','c','t','l','s','_','s','t','a','t','u','s','b','a','r','3','2', 0 };
    uint64_t cw_args[12] = {
        0ULL,
        (uint64_t)(uintptr_t)cls,
        args[1], /* lpszText */
        args[0], /* style */
        0ULL, 0ULL, 0ULL, 22ULL,
        args[2], /* hwndParent */
        args[3], /* wID */
        0ULL, 0ULL
    };
    return cw(cw_args);
}

static uint64_t cctl_CreateMappedBitmap(const uint64_t *args) {
    (void)args;
    return 0ULL;
}

static const win32_export_entry_t g_extra_dlls1_exports[] = {
    /* ADVAPI32.dll */
    { "advapi32.dll", "IsTextUnicode",       0U, 3U, adv_IsTextUnicode },
    { "advapi32.dll", "OpenProcessToken",    0U, 3U, adv_OpenProcessToken },
    { "advapi32.dll", "GetTokenInformation", 0U, 5U, adv_GetTokenInformation },

    /* IMM32.dll */
    { "imm32.dll", "ImmGetContext",            0U, 1U, imm_GetContext },
    { "imm32.dll", "ImmReleaseContext",        0U, 2U, imm_ReleaseContext },
    { "imm32.dll", "ImmGetCompositionStringW", 0U, 4U, imm_GetCompositionStringW },
    { "imm32.dll", "ImmSetCompositionFontA",   0U, 2U, imm_SetCompositionFontA },
    { "imm32.dll", "ImmNotifyIME",             0U, 4U, imm_NotifyIME },
    { "imm32.dll", "ImmSetCompositionWindow",  0U, 2U, imm_SetCompositionWindow },

    /* ole32.dll */
    { "ole32.dll", "CoInitialize",     0U, 1U, ole_CoInitialize },
    { "ole32.dll", "CoUninitialize",   0U, 0U, ole_CoUninitialize },
    { "ole32.dll", "OleInitialize",    0U, 1U, ole_OleInitialize },
    { "ole32.dll", "OleUninitialize",  0U, 0U, ole_OleUninitialize },
    { "ole32.dll", "CoTaskMemAlloc",   0U, 1U, ole_CoTaskMemAlloc },
    { "ole32.dll", "CoTaskMemFree",    0U, 1U, ole_CoTaskMemFree },
    { "ole32.dll", "RegisterDragDrop", 0U, 2U, ole_RegisterDragDrop },
    { "ole32.dll", "RevokeDragDrop",   0U, 1U, ole_RevokeDragDrop },
    { "ole32.dll", "DoDragDrop",       0U, 4U, ole_DoDragDrop },
    { "ole32.dll", "CoCreateInstance", 0U, 5U, ole_CoCreateInstance },

    /* COMDLG32.dll */
    { "comdlg32.dll", "CommDlgExtendedError", 0U, 0U, cdlg_CommDlgExtendedError },
    { "comdlg32.dll", "GetOpenFileNameW", 0U, 1U, cdlg_GetOpenFileNameW },
    { "comdlg32.dll", "GetSaveFileNameW", 0U, 1U, cdlg_GetSaveFileNameW },
    { "comdlg32.dll", "ChooseColorW",     0U, 1U, cdlg_ChooseColorW },
    { "comdlg32.dll", "ChooseFontW",      0U, 1U, cdlg_ChooseFontW },
    { "comdlg32.dll", "PrintDlgW",        0U, 1U, cdlg_no_printer },
    { "comdlg32.dll", "PageSetupDlgW",    0U, 1U, cdlg_no_printer },

    /* COMCTL32.dll */
    { "comctl32.dll", "InitCommonControlsEx", 0U, 1U, cctl_InitCommonControlsEx },
    { "comctl32.dll", "ImageList_Create",     0U, 5U, cctl_ImageList_Create },
    { "comctl32.dll", "ImageList_Destroy",    0U, 1U, cctl_ImageList_Destroy },
    { "comctl32.dll", "ImageList_AddMasked",  0U, 3U, cctl_ImageList_AddMasked },
    { "comctl32.dll", "CreateStatusWindowW",  0U, 4U, cctl_CreateStatusWindowW },
    { "comctl32.dll", "CreateMappedBitmap",   8U, 5U, cctl_CreateMappedBitmap }
};

const win32_export_entry_t *win32_extra_dlls1_exports(size_t *out_count) {
    if (out_count) *out_count = sizeof(g_extra_dlls1_exports) / sizeof(g_extra_dlls1_exports[0]);
    return g_extra_dlls1_exports;
}
