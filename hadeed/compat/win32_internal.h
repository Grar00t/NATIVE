/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_WIN32_INTERNAL_H
#define HADEED_WIN32_INTERNAL_H

#include "win32_dispatch.h"

#ifndef PE_FREESTANDING
#include <string.h>
#endif

static inline size_t w32_strlen(const char *s) {
    size_t n = 0U;
    if (s == NULL) {
        return 0U;
    }
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static inline char w32_tolower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static inline int w32_streq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static inline int w32_strieq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && w32_tolower(*a) == w32_tolower(*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static inline size_t w32_strlcpy(char *dst, const char *src, size_t cap) {
    if (dst == NULL || cap == 0U) {
        return 0U;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return 0U;
    }
    size_t i = 0U;
    while (src[i] != '\0' && (i + 1U) < cap) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return i;
}

static inline size_t w32_fmt_str(char *buf, size_t pos, size_t cap, const char *s) {
    if (buf == NULL || cap == 0U || s == NULL) {
        return pos;
    }
    while (*s != '\0' && (pos + 1U) < cap) {
        buf[pos++] = *s++;
    }
    buf[pos] = '\0';
    return pos;
}

static inline size_t w32_fmt_u64(char *buf, size_t pos, size_t cap, uint64_t val) {
    char tmp[24];
    size_t n = 0U;
    if (buf == NULL || cap == 0U) {
        return pos;
    }
    do {
        tmp[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    } while (val != 0ULL && n < sizeof(tmp));
    while (n > 0U && (pos + 1U) < cap) {
        buf[pos++] = tmp[--n];
    }
    buf[pos] = '\0';
    return pos;
}

static inline size_t w32_fmt_hex(char *buf, size_t pos, size_t cap, uint64_t val) {
    static const char hex[] = "0123456789abcdef";
    char tmp[16];
    size_t n = 0U;
    if (buf == NULL || cap == 0U) {
        return pos;
    }
    do {
        tmp[n++] = hex[val & 0xFU];
        val >>= 4U;
    } while (val != 0ULL && n < sizeof(tmp));
    while (n > 0U && (pos + 1U) < cap) {
        buf[pos++] = tmp[--n];
    }
    buf[pos] = '\0';
    return pos;
}

static inline void w32_log(const win32_runtime_t *rt, const char *s) {
    if (rt != NULL && rt->hooks != NULL && rt->hooks->log_text != NULL && s != NULL) {
        rt->hooks->log_text(rt->hooks->ctx, s);
    }
}

/* Shared page-protection tracking (win32_dispatch.c): one record per
 * VirtualAlloc region or VirtualProtect range, latest record wins.
 * VirtualQuery reports these records, so reserve/commit/decommit/free
 * state is what the protect_memory backend actually enforced. */
typedef struct {
    uint64_t base;
    uint64_t size;
    uint64_t allocation_base;
    uint32_t protect;
    uint32_t allocation_protect;
    uint32_t state; /* MEM_COMMIT 0x1000, MEM_RESERVE 0x2000, MEM_FREE 0x10000 */
    uint32_t type;  /* MEM_PRIVATE 0x20000, MEM_IMAGE 0x1000000, 0 when free */
} win32_protect_range_t;

int  win32_protect_valid(uint32_t protect);
int  win32_protect_track_mergeable(const win32_protect_range_t *range);
void win32_protect_track_record(const win32_protect_range_t *range);
int  win32_protect_track_find(uint64_t addr, win32_protect_range_t *out_range);
void win32_protect_track_reset(void);

/* Internal kernel32 handle introspection (kernel32_stubs.c). */
uint32_t win32_kernel32_handle_file_type(win32_handle_t h);

/* Blocks the guest for ms milliseconds by the same means Sleep uses (the
 * platform sleep hook, else the tick clock, else the virtual clock). Defined
 * in kernel32_extra.c; used by waits that can only time out. */
void win32_guest_sleep_ms(uint32_t ms);

/* The clock GetTickCount reads. */
uint64_t win32_guest_now_ms(void);

/* Calls a function another DLL exports here; 0 when there is none. args must
 * hold as many values as that function takes. (win32_dispatch.c) */
uint64_t win32_call_export(const char *dll_name, const char *func_name, const uint64_t *args);

/* The path_info and dir_create hooks of the running guest (kernel32_extra.c). */
uint32_t win32_path_info(const char *path, win32_path_info_t *out);
uint32_t win32_make_directory(const char *path);

/* A modal window to choose a file or folder (win32_extra_dlls1.c). path holds
 * the first choice and gets the full path chosen; filter is a pattern list
 * such as "*.txt;*.c", or NULL. Returns 0 when cancelled. */
#define WIN32_PICK_OPEN   0
#define WIN32_PICK_SAVE   1
#define WIN32_PICK_FOLDER 2
int win32_pick_path(uint64_t owner, uint64_t wide_title, int mode, const uint16_t *filter,
                    uint16_t *path, size_t cap);

/* Module lifecycle (kernel32_extra.c): a registered system DLL is loaded
 * when pinned (kernel32), explicitly LoadLibrary'd, or bound through the
 * PE import table. win32_module_loaded_handle returns 0 for unknown or
 * not-loaded modules. */
uint64_t win32_module_loaded_handle(const char *name);
void win32_module_note_import(const char *dll_name);

/* Resolve an already-registered export and bind a callable Win64 thunk for it.
 * Implemented in win32_dispatch.c; used by GetProcAddress. */
void *win32_resolve_import(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint64_t    ordinal,
    int        *error
);

#endif /* HADEED_WIN32_INTERNAL_H */
