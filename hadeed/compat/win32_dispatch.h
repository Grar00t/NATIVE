/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef HADEED_WIN32_DISPATCH_H
#define HADEED_WIN32_DISPATCH_H

#include "pe_loader.h"
#include "win32_abi.h"

#define WIN32_MAX_IMPORT_DIAG 1024U

typedef uint64_t (*win32_api_fn_t)(const uint64_t *args);

typedef struct {
    const char    *dll_name;   /* lowercase, e.g. "kernel32.dll" */
    const char    *proc_name;  /* exact Win32 export name */
    uint16_t       ordinal;    /* optional non-zero ordinal */
    uint8_t        arg_count;  /* 0..WIN32_MAX_TRAMP_ARGS */
    win32_api_fn_t fn;
} win32_export_entry_t;

typedef struct {
    char     dll_name[64];
    char     func_name[64];
    uint64_t ordinal;
    uint32_t iat_rva;
    uint32_t slot;
    uint8_t  is_ordinal;
    uint8_t  resolved;
} win32_import_diag_t;

typedef struct {
    const char *dll_name;
    const char *proc_name;
    uint32_t    slot;
    uint64_t    call_count;
    int         valid;
} win32_last_shim_t;

/* file_write flags, with the values and meaning of FAT32_WRITE_* in
 * kernel/fat32.h. */
#define WIN32_HOOK_WRITE_CREATE 0x01U /* create the file when it is missing */
#define WIN32_HOOK_WRITE_TRUNC  0x02U /* replace the whole content */
#define WIN32_HOOK_WRITE_APPEND 0x04U /* write at the end; offset is ignored */
#define WIN32_HOOK_WRITE_EXCL   0x08U /* fail with FILE_EXISTS if it exists */

#define WIN32_ERROR_NO_MORE_FILES 18U
typedef struct {
    uint32_t attributes; /* FILE_ATTRIBUTE_*, never 0 */
    uint64_t size;
    char     name[260];  /* UTF-8, the last part of the path; empty for a root */
} win32_path_info_t;

typedef struct {
    void *ctx;
    void (*log_text)(void *ctx, const char *s);
    void (*console_write)(void *ctx, int is_stderr, const char *data, size_t len);
    /* Returns WIN32_ERROR_SUCCESS (0) on success, or Win32 error code (2=NOT_FOUND, 5=ACCESS_DENIED). */
    uint32_t (*file_read)(void *ctx, const char *path, uint8_t *buf, size_t cap, size_t *out_size);
    void (*fb_fill_rect)(void *ctx, int x, int y, int w, int h, uint32_t abgr);
    void (*fb_blit_pixels)(void *ctx, int dst_x, int dst_y, int w, int h,
                           const uint32_t *src, int src_x, int src_y,
                           int src_stride_px, int src_is_bgra);
    int  (*fb_text_out)(void *ctx, int x, int y, int clip_x, int clip_y, int clip_w, int clip_h,
                        const char *utf8, uint32_t fg_abgr, uint32_t bg_abgr, int opaque);
    int  (*fb_width)(void *ctx);
    int  (*fb_height)(void *ctx);
    int  (*poll_input)(void *ctx, uint32_t *out_msg, uint64_t *out_wp, int64_t *out_lp);
    void (*abort_trap)(void *ctx, const char *reason);
    /* Time source. tick_ms is monotonic milliseconds since boot/process
     * start; unix_ms is wall-clock milliseconds since 1970, or 0 when the
     * platform has no wall clock; sleep_ms blocks the guest. Any of them
     * may be NULL: kernel32_extra then falls back to a virtual clock that
     * only Sleep and reads advance, which is what host tests without a
     * clock want. A platform with a real clock must provide all three. */
    uint64_t (*tick_ms)(void *ctx);
    uint64_t (*unix_ms)(void *ctx);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    /* Blocking cooked-mode console input: fill buf with one edited line
     * ending in '\n' (or a partial line at EOF), set *out_len, return
     * WIN32_ERROR_SUCCESS; *out_len == 0 means EOF. Return a Win32 error
     * on failure. NULL means no input source: reads fail
     * WIN32_ERROR_NOT_SUPPORTED instead of inventing input. */
    uint32_t (*console_read)(void *ctx, char *buf, size_t cap, size_t *out_len);
    /* Enforce Win32 page protection on a page-aligned range. Return
     * WIN32_ERROR_SUCCESS or a Win32 error. NULL means protection cannot
     * be enforced: VirtualProtect fails instead of reporting success. */
    uint32_t (*protect_memory)(void *ctx, uint64_t addr, uint64_t size,
                               uint32_t protect);
    /* GetMessage with an empty queue: block until poll_input may have an
     * event, then return nonzero; return 0 when no event can ever come.
     * NULL means no event source can be waited on, so GetMessage ends the
     * loop with WM_QUIT instead of spinning. Mouse messages from poll_input
     * carry screen coordinates in lParam (x low 16 bits, y high 16 bits,
     * both signed); user32 routes them to the window under the point. */
    int (*wait_input)(void *ctx);
    /* Changes to files, by the paths file_read takes. Each returns
     * WIN32_ERROR_SUCCESS or a Win32 error, and NULL means the platform
     * cannot do it. file_create makes a new empty file; file_sync flushes
     * the volume that holds path; file_delete removes a file; file_write
     * writes size bytes at offset, zero-filling any gap after the old end.
     * The caller sets *out_written to 0; file_write stores the bytes written,
     * on an error too. With size 0, CREATE and TRUNC still take effect. */
    uint32_t (*file_create)(void *ctx, const char *path);
    uint32_t (*file_sync)(void *ctx, const char *path);
    uint32_t (*file_delete)(void *ctx, const char *path);
    uint32_t (*file_write)(void *ctx, const char *path, uint64_t offset,
                           const uint8_t *data, size_t size, uint32_t flags,
                           size_t *out_written);
    /* Size of one line of text as fb_text_out draws it, and the x of the
     * insertion point before character caret. Nonzero means the line cannot
     * be laid out. NULL: a fixed 8 by 16 cell is assumed. */
    int (*text_measure)(void *ctx, const char *utf8, int caret, int *out_w,
                        int *out_h, int *out_ascent, int *out_caret_x);
    /* fb_text_out without a background into a BGRA bitmap in memory. stride
     * counts pixels and is negative when rows run upwards. NULL: text into a
     * memory DC fails. */
    int (*mem_text_out)(void *ctx, uint32_t *pixels, int stride_px, int x, int y,
                        int clip_x, int clip_y, int clip_w, int clip_h,
                        const char *utf8, uint32_t fg_abgr);
    /* Puts back what was on the screen before the guest drew there. NULL:
     * the area keeps the pixels of a window that moved away. */
    void (*fb_restore)(void *ctx, int x, int y, int w, int h);
    /* Reads one row of the screen as BGRA. NULL: raster operations that need
     * the destination fail on the screen. */
    void (*fb_read_row)(void *ctx, int x, int y, int w, uint32_t *out_bgra);
    /* wait_input that also returns, with 1, after ms milliseconds; timers
     * need it. NULL: the guest sleeps for that long instead. */
    int (*wait_input_for)(void *ctx, uint32_t ms);
    /* Minutes local time is ahead of UTC. NULL: none. */
    int (*zone_minutes)(void *ctx);
    /* What path names, by the paths file_read takes: a Win32 error, or
     * SUCCESS with *out filled in. NULL: files cannot be looked up. */
    uint32_t (*path_info)(void *ctx, const char *path, win32_path_info_t *out);
    /* Entry number index of the directory path, "." and ".." left out:
     * ERROR_NO_MORE_FILES after the last. NULL: no listing. */
    uint32_t (*dir_entry)(void *ctx, const char *path, uint32_t index, win32_path_info_t *out);
    /* Makes one directory; its parent must exist. NULL: not possible. */
    uint32_t (*dir_create)(void *ctx, const char *path);
    /* Bitmask of mounted drives (bit 0 = A:, bit 2 = C:, bit 3 = D:).
     * NULL: drive enumeration is not supported. */
    uint32_t (*drive_mask)(void *ctx);
    /* Real physical memory totals in bytes. NULL: not supported. */
    void (*mem_info)(void *ctx, uint64_t *total_bytes, uint64_t *avail_bytes);
    /* Removes one empty directory. NULL: not supported. */
    uint32_t (*dir_remove)(void *ctx, const char *path);
    /* Renames/moves a file or directory on a mounted FAT32 volume. NULL: not supported. */
    uint32_t (*file_move)(void *ctx, const char *old_path, const char *new_path);
    /* Network / HTTP / Audio hooks (NULL when unavailable). */
    uint32_t (*net_resolve)(void *ctx, const char *name, uint32_t *out_ipv4);
    uint32_t (*net_tcp_open)(void *ctx, uint32_t ipv4, uint16_t port, int *out_handle);
    uint32_t (*net_tcp_send)(void *ctx, int handle, const uint8_t *data, size_t len, size_t *out_sent);
    uint32_t (*net_tcp_recv)(void *ctx, int handle, uint8_t *buf, size_t cap, uint32_t timeout_ms, size_t *out_got);
    void (*net_tcp_close)(void *ctx, int handle);
    void (*net_poll)(void *ctx);
    uint32_t (*http_get)(void *ctx, uint32_t ipv4, uint16_t port, const char *host, const char *path,
                         uint8_t *body, size_t cap, size_t *out_len, uint32_t *out_status);
    uint32_t (*https_get)(void *ctx, uint32_t ipv4, uint16_t port, const char *host, const char *path,
                          uint8_t *body, size_t cap, size_t *out_len, uint32_t *out_status);
    uint32_t (*audio_write)(void *ctx, const int16_t *pcm_stereo, uint32_t frames, uint32_t *out_written);
    void (*audio_set_volume)(void *ctx, uint32_t percent);
    uint32_t (*audio_get_volume)(void *ctx);
    /* Direct offset-based streaming read from FAT32 (eliminates whole-file RAM caches). */
    uint32_t (*file_read_at)(void *ctx, const char *path, uint64_t offset,
                             uint8_t *buf, size_t max_bytes, size_t *out_read);
    /* Kernel native_object.c handle lifecycle hooks (file/console/socket/device/thread). */
    uint32_t (*obj_open)(void *ctx, uint32_t kind, const char *name, uint64_t meta);
    void (*obj_close)(void *ctx, uint32_t obj_id);
    /* Threading hooks backed by kernel/user_mode.c. */
    uint32_t (*thread_create)(void *ctx, uint64_t entry, uint64_t param,
                              void *stack_base, size_t stack_bytes, uint32_t *out_tid);
    uint32_t (*thread_wait)(void *ctx, uint32_t tid, uint32_t timeout_ms, uint32_t *out_exit_code);
    void (*thread_yield)(void *ctx);
    uint32_t (*thread_current_id)(void *ctx);
    uint32_t (*thread_exit_code)(void *ctx, uint32_t tid, uint32_t *out_code);
    void (*thread_exit)(void *ctx, uint32_t exit_code);
} win32_platform_hooks_t;

#define WIN32_OBJ_FILE    1U
#define WIN32_OBJ_DEVICE  2U
#define WIN32_OBJ_CONSOLE 3U
#define WIN32_OBJ_SOCKET  4U
#define WIN32_OBJ_THREAD  5U

#ifndef PE_FREESTANDING
/* Host mprotect backend for protect_memory. */
uint32_t win32_host_protect_memory(void *ctx, uint64_t addr, uint64_t size,
                                   uint32_t protect);
#endif

typedef struct {
    mem_pool_t                   *pool;
    pe_loaded_image_t             image;
    WIN32_TEB                    *teb;
    WIN32_PEB                    *peb;
    char                         *cmdline_ptr;
    char                          module_name[64];
    uint32_t                      last_error;
    int                           exited;
    uint32_t                      exit_code;
    int                           trapped;
    int                           strict_imports;
    const win32_platform_hooks_t *hooks;
} win32_runtime_t;

/* Initialize runtime state (TEB/PEB/handles/GDI/import diagnostics).
 * sse_enabled must be 1 on host (to save/restore XMM6..XMM15) and 0 on no-SSE bare-metal. */
int win32_runtime_init(
    win32_runtime_t              *rt,
    mem_pool_t                   *pool,
    const win32_platform_hooks_t *hooks,
    const char                   *module_name,
    const char                   *cmdline,
    int                           sse_enabled
);

/* Reset subsystem tables between guest runs without touching pool memory outside reset. */
void win32_runtime_set_active(win32_runtime_t *rt);
win32_runtime_t *win32_runtime_active(void);

/* Load PE32+ image via Phase 1 pe_load_image, bind IAT thunks & unresolved trap thunks,
 * populate PEB->ImageBaseAddress and annotate IAT RVAs in diagnostic table. */
int win32_load_pe_image(
    win32_runtime_t *rt,
    const uint8_t   *pe_bytes,
    size_t           pe_size
);

/* Execute the loaded PE32+ entry point (after configuring GS base on supported target). */
int win32_run_pe_image(win32_runtime_t *rt, uint64_t *out_exit_code);

/* pe_import_resolver_fn callback compatible with pe_load_image. */
void *win32_import_resolver(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint16_t    hint,
    uint64_t    ordinal,
    int        *error
);

/* Diagnostics */
uint32_t win32_dispatch_resolved_count(void);
uint32_t win32_dispatch_unresolved_count(void);
const win32_import_diag_t *win32_dispatch_get_diag(uint32_t index);
const win32_last_shim_t *win32_dispatch_last_shim(void);
void win32_dispatch_dump_unresolved(void);

/* Subsystem registration tables (kernel32_stubs.c, user32_gdi_bridge.c, msvcrt_stubs.c). */
const win32_export_entry_t *win32_kernel32_exports(size_t *out_count);
const win32_export_entry_t *win32_user32_exports(size_t *out_count);
const win32_export_entry_t *win32_user32_text_exports(size_t *out_count);
const win32_export_entry_t *win32_more_exports(size_t *out_count);
/* Code an import is bound to without the call bridge, or NULL. */
const void *win32_native_export(const char *dll_name, const char *func_name);
const win32_export_entry_t *win32_gdi32_exports(size_t *out_count);
const win32_export_entry_t *win32_msvcrt_exports(size_t *out_count);
const win32_export_entry_t *win32_extra_dlls1_exports(size_t *out_count);
const win32_export_entry_t *win32_shlwapi_exports(size_t *out_count);
const win32_export_entry_t *win32_shell32_exports(size_t *out_count);
const win32_export_entry_t *win32_msvcp60_exports(size_t *out_count);
const win32_export_entry_t *win32_media_net_exports(size_t *out_count);
void win32_media_net_reset(void);
uint64_t win32_load_disk_dll(win32_runtime_t *rt, const char *dll_name);
int win32_free_disk_dll(win32_runtime_t *rt, uint64_t handle);
void *win32_disk_dll_proc(win32_runtime_t *rt, uint64_t handle, const char *func_name, uint32_t ordinal);
int win32_is_disk_dll_handle(uint64_t handle);
const char *win32_disk_dll_path(uint64_t handle);
const void *win32_msvcp60_lookup_data(const char *dll_name, const char *func_name);
void win32_msvcp60_reset(void);
void *win32_msvcrt_lookup_data(const char *dll_name, const char *func_name);

void win32_kernel32_reset(win32_runtime_t *rt);
/* Shared console line reader (kernel32_stubs.c): serves ReadFile on stdin
 * and ReadConsoleA/W from one pending buffer, so a short guest buffer
 * gets the remainder of the line on the next call. Hook '\n' becomes
 * "\r\n" as on Windows. EOF is SUCCESS with *out_len == 0. */
uint32_t win32_console_read_line(win32_runtime_t *rt, char *buf, size_t cap, size_t *out_len);
void win32_user32_gdi_reset(win32_runtime_t *rt);
void win32_msvcrt_reset(win32_runtime_t *rt);

void win32_set_last_error(win32_runtime_t *rt, uint32_t err);
uint32_t win32_get_last_error(const win32_runtime_t *rt);

/* Platform-specific GS-base setup (MSR on ring-0 bare-metal, arch_prctl on Linux host). */
int win32_bind_teb_gs(const WIN32_TEB *teb, uint64_t *out_prev_gs);
void win32_restore_gs(uint64_t prev_gs);

#endif /* HADEED_WIN32_DISPATCH_H */
