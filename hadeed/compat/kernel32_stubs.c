/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"
#include "user32_internal.h"

#define K32_MAX_HANDLES      64U
#define K32_MAX_VALLOCS      32U
#define K32_MAX_HEAP_BLOCKS  128U
#define K32_MAX_THREADS      16U
#define K32_THREAD_STACK_SZ  65536U
/* Fallback RAM ceiling used ONLY when a host unit test supplies no streaming
 * file_read_at hook. On real FAT32 (file_read_at != NULL) there is no cap. */
#define K32_FALLBACK_MAX_FILE_BYTES (16U * 1024U * 1024U)

typedef enum {
    HND_NONE = 0,
    HND_CONSOLE_IN,
    HND_CONSOLE_OUT,
    HND_CONSOLE_ERR,
    HND_FILE,
    HND_MUTEX,
    HND_EVENT,
    HND_THREAD
} k32_handle_kind_t;

#define K32_MAX_PATH_BYTES   260U

typedef struct {
    k32_handle_kind_t kind;
    uint32_t          gen;
    size_t            pos;
    uint32_t          granted_access; /* normalized specific+standard rights */
    uint32_t          share_mode;
    uint8_t           inherit;
    uint32_t          sync_idx;       /* g_sync index when kind is HND_MUTEX or HND_EVENT */
    uint32_t          file_idx;       /* g_files index when kind is HND_FILE */
    uint32_t          thread_idx;     /* g_threads index when kind is HND_THREAD */
    uint32_t          native_obj_id;  /* kernel/native_object.c object id */
} k32_handle_entry_t;

/* An open file. When streaming == 1 (real FAT32 via file_read_at), ReadFile
 * and WriteFile stream directly to/from FAT32 with zero RAM file cache. */
typedef struct {
    uint8_t *data;
    size_t   size;
    size_t   cap;
    uint32_t refs;
    uint8_t  streaming;
    char     path[K32_MAX_PATH_BYTES];
} k32_file_t;

typedef struct {
    uint8_t  active;
    uint8_t  done;
    uint8_t  kernel_backed;
    uint32_t tid;
    uint32_t exit_code;
    uint64_t entry;
    uint64_t param;
} k32_thread_t;

/* Mutex and event objects. A handle points at one through sync_idx and the
 * object counts its handles; named objects are found again by name. There is
 * one thread, so a mutex is always held by the caller: it is signaled while
 * recursion is 0 and no owner is recorded. */
#define K32_MAX_SYNC         64U
#define K32_SYNC_NAME_MAX    260U
/* A key is the name's characters with each non-ASCII one (and each '%')
 * written as %XXXX, so it is always ASCII: at most 5 bytes per character. */
#define K32_SYNC_NAME_BYTES  (K32_SYNC_NAME_MAX * 5U + 1U)

typedef struct {
    uint8_t  active;
    uint8_t  is_mutex;
    uint8_t  manual_reset;   /* events only */
    uint8_t  signaled;       /* events only; a mutex is signaled when recursion == 0 */
    uint32_t refs;
    uint32_t recursion;      /* mutexes only */
    char     name[K32_SYNC_NAME_BYTES];  /* canonical key, empty when unnamed */
} k32_sync_t;

typedef struct {
    uint8_t *base;
    size_t   size;
    uint32_t protect; /* flProtect given at reserve time */
    uint8_t  active;
    uint8_t  committed;
} k32_valloc_entry_t;

typedef struct {
    uint8_t *ptr;
    size_t   size;
    size_t   req_size;
    uint8_t  active;
} k32_heap_entry_t;

static k32_handle_entry_t g_handles[K32_MAX_HANDLES];
static k32_file_t g_files[K32_MAX_HANDLES]; /* each has a handle, so a free handle means a free file */
static k32_sync_t g_sync[K32_MAX_SYNC];
static k32_thread_t g_threads[K32_MAX_THREADS];
static uint32_t g_next_host_tid = 2U;
#define K32_CONSOLE_PENDING_BYTES 1024U
static char   g_console_pending[K32_CONSOLE_PENDING_BYTES];
static size_t g_console_pending_len;
static size_t g_console_pending_pos;
static k32_valloc_entry_t g_vallocs[K32_MAX_VALLOCS];
static k32_heap_entry_t   g_heap_blocks[K32_MAX_HEAP_BLOCKS];

static win32_handle_t encode_handle(uint32_t idx, uint32_t gen) {
    return ((uint64_t)gen << 16U) | (uint64_t)(0x100U + idx);
}

static k32_handle_entry_t *resolve_handle(win32_handle_t h) {
    if (h == 0ULL || h == WIN32_INVALID_HANDLE_VALUE) {
        return NULL;
    }
    const uint64_t low = h & 0xFFFFULL;
    const uint64_t gen = h >> 16U;
    if (low < 0x100ULL || low >= (0x100ULL + K32_MAX_HANDLES)) {
        return NULL;
    }
    const uint32_t idx = (uint32_t)(low - 0x100ULL);
    if (g_handles[idx].kind == HND_NONE || (uint64_t)g_handles[idx].gen != gen) {
        return NULL;
    }
    return &g_handles[idx];
}

uint32_t win32_kernel32_handle_file_type(win32_handle_t h) {
    const k32_handle_entry_t *ent = resolve_handle(h);

    if (ent == NULL) {
        return WIN32_FILE_TYPE_UNKNOWN;
    }
    switch (ent->kind) {
        case HND_CONSOLE_IN:
        case HND_CONSOLE_OUT:
        case HND_CONSOLE_ERR:
            return WIN32_FILE_TYPE_CHAR;
        case HND_FILE:
            return WIN32_FILE_TYPE_DISK;
        default:
            return WIN32_FILE_TYPE_UNKNOWN;
    }
}

void win32_kernel32_reset(win32_runtime_t *rt) {
    if (rt != NULL && rt->hooks != NULL && rt->hooks->obj_close != NULL) {
        for (uint32_t i = 0U; i < K32_MAX_HANDLES; ++i) {
            if (g_handles[i].native_obj_id != 0U) {
                rt->hooks->obj_close(rt->hooks->ctx, g_handles[i].native_obj_id);
            }
        }
    }
    memset(g_handles, 0, sizeof(g_handles));
    memset(g_files, 0, sizeof(g_files));
    memset(g_sync, 0, sizeof(g_sync));
    memset(g_threads, 0, sizeof(g_threads));
    memset(g_vallocs, 0, sizeof(g_vallocs));
    memset(g_heap_blocks, 0, sizeof(g_heap_blocks));
    g_next_host_tid = 2U;
    g_console_pending_len = 0U;
    g_console_pending_pos = 0U;
    for (uint32_t i = 0U; i < K32_MAX_HANDLES; ++i) {
        g_handles[i].gen = 1U;
    }
    g_handles[0].kind = HND_CONSOLE_IN;
    g_handles[1].kind = HND_CONSOLE_OUT;
    g_handles[2].kind = HND_CONSOLE_ERR;
    if (rt != NULL && rt->hooks != NULL && rt->hooks->obj_open != NULL) {
        g_handles[0].native_obj_id = rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_CONSOLE, "stdin", 0ULL);
        g_handles[1].native_obj_id = rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_CONSOLE, "stdout", 1ULL);
        g_handles[2].native_obj_id = rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_CONSOLE, "stderr", 2ULL);
    }
}

static uint64_t k32_GetLastError(const uint64_t *args) {
    (void)args;
    return (uint64_t)win32_get_last_error(win32_runtime_active());
}

static uint64_t k32_SetLastError(const uint64_t *args) {
    win32_set_last_error(win32_runtime_active(), (uint32_t)args[0]);
    return 0ULL;
}

static uint64_t k32_GetCommandLineA(const uint64_t *args) {
    (void)args;
    win32_runtime_t *rt = win32_runtime_active();
    if (rt == NULL || rt->cmdline_ptr == NULL) {
        return 0ULL;
    }
    return (uint64_t)(uintptr_t)rt->cmdline_ptr;
}

static uint64_t k32_GetModuleHandleA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const char *name = (const char *)(uintptr_t)args[0];
    if (rt == NULL || rt->peb == NULL) {
        return 0ULL;
    }
    if (name == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return rt->peb->ImageBaseAddress;
    }
    const char *base = name;
    for (const char *p = name; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    if (w32_strieq(base, rt->module_name)) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return rt->peb->ImageBaseAddress;
    }
    const uint64_t module = win32_module_loaded_handle(name);
    if (module != 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return module;
    }
    win32_set_last_error(rt, WIN32_ERROR_MOD_NOT_FOUND);
    return 0ULL;
}

static uint64_t k32_ExitProcess(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t code = (uint32_t)args[0];
    if (rt != NULL) {
        rt->exited = 1;
        rt->exit_code = code;
    }
    win32_guest_exit(code);
}

#define K32_PAGE_NOACCESS 0x01U
#define K32_PAGE_READWRITE 0x04U
#define K32_MEM_STATE_COMMIT 0x1000U
#define K32_MEM_STATE_RESERVE 0x2000U
#define K32_MEM_STATE_FREE 0x10000U
#define K32_MEM_TYPE_PRIVATE 0x20000U
/* flAllocationType bits recognized but not enforceable here:
 * MEM_RESET, MEM_TOP_DOWN, MEM_WRITE_WATCH, MEM_PHYSICAL,
 * MEM_RESET_UNDO, MEM_LARGE_PAGES. */
#define K32_MEM_UNSUPPORTED_TYPE \
    (0x00080000U | 0x00100000U | 0x00200000U | 0x00400000U | \
     0x01000000U | 0x20000000U)

/* Protections the protect_memory backends actually enforce. Write-copy
 * and execute-only are valid Win32 values we cannot enforce, so they
 * fail instead of reporting success. */
static int k32_protect_enforceable(uint32_t protect)
{
    return protect == 0x01U || protect == 0x02U || protect == 0x04U ||
           protect == 0x20U || protect == 0x40U;
}

/* Enforce protect on [base, base+size) and record the resulting state
 * for VirtualQuery. Returns a Win32 error, 0 on success. */
static uint32_t k32_valloc_apply(win32_runtime_t *rt, uint64_t base,
                                 uint64_t size, uint32_t protect,
                                 uint32_t state, uint64_t alloc_base,
                                 uint32_t alloc_protect)
{
    if (rt->hooks == NULL || rt->hooks->protect_memory == NULL) {
        return WIN32_ERROR_NOT_SUPPORTED;
    }
    win32_protect_range_t range;
    range.base = base;
    range.size = size;
    range.allocation_base = alloc_base;
    range.protect = protect;
    range.allocation_protect = alloc_protect;
    range.state = state;
    range.type = (state == K32_MEM_STATE_FREE) ? 0U : K32_MEM_TYPE_PRIVATE;
    if (!win32_protect_track_mergeable(&range)) {
        return WIN32_ERROR_NOT_SUPPORTED;
    }
    const uint32_t err =
        rt->hooks->protect_memory(rt->hooks->ctx, base, size, protect);
    if (err != 0U) {
        return err;
    }
    win32_protect_track_record(&range);
    return WIN32_ERROR_SUCCESS;
}

static uint64_t k32_VirtualAlloc(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t req_addr = args[0];
    const size_t req_size = (size_t)args[1];
    const uint32_t alloc_type = (uint32_t)args[2];
    const uint32_t protect = (uint32_t)args[3];

    if (rt == NULL || rt->pool == NULL) {
        return 0ULL;
    }
    if (args[1] > 0x40000000ULL || req_size == 0U ||
        args[2] > UINT32_MAX || args[3] > UINT32_MAX ||
        !win32_protect_valid(protect) ||
        (alloc_type & (WIN32_MEM_COMMIT | WIN32_MEM_RESERVE)) == 0U ||
        (alloc_type & ~(WIN32_MEM_COMMIT | WIN32_MEM_RESERVE |
                        K32_MEM_UNSUPPORTED_TYPE)) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if ((alloc_type & K32_MEM_UNSUPPORTED_TYPE) != 0U ||
        !k32_protect_enforceable(protect)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return 0ULL;
    }
    const size_t aligned = (req_size + 4095U) & ~(size_t)4095U;

    if (req_addr != 0ULL) {
        /* Commit inside an existing reservation. The bump pool cannot
         * honor an arbitrary reserve address, so that fails honestly. */
        if ((alloc_type & WIN32_MEM_COMMIT) == 0U) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_ADDRESS);
            return 0ULL;
        }
        const uint64_t commit_base = req_addr & ~0xFFFULL;
        for (uint32_t i = 0U; i < K32_MAX_VALLOCS; ++i) {
            const uint64_t base = (uint64_t)(uintptr_t)g_vallocs[i].base;
            if (!g_vallocs[i].active || commit_base < base ||
                commit_base - base >= g_vallocs[i].size ||
                aligned > g_vallocs[i].size - (size_t)(commit_base - base)) {
                continue;
            }
            win32_protect_range_t range;
            range.base = commit_base;
            range.size = aligned;
            range.allocation_base = base;
            range.protect = protect;
            range.allocation_protect = g_vallocs[i].protect;
            range.state = K32_MEM_STATE_COMMIT;
            range.type = K32_MEM_TYPE_PRIVATE;
            if (rt->hooks == NULL || rt->hooks->protect_memory == NULL ||
                !win32_protect_track_mergeable(&range)) {
                win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
                return 0ULL;
            }
            /* Newly committed pages read as zero, already-committed
             * pages keep contents. Zero under temporary RW, then
             * apply the requested protection for real. */
            uint32_t err = rt->hooks->protect_memory(
                rt->hooks->ctx, commit_base, aligned, K32_PAGE_READWRITE);
            if (err != 0U) {
                win32_set_last_error(rt, err);
                return 0ULL;
            }
            for (size_t off = 0U; off < aligned; off += 4096U) {
                win32_protect_range_t tracked;
                if (!win32_protect_track_find(commit_base + off, &tracked) ||
                    tracked.state != K32_MEM_STATE_COMMIT) {
                    scrub_avx512(
                        (uint8_t *)(uintptr_t)(commit_base + off), 4096U, 0U);
                }
            }
            err = k32_valloc_apply(rt, commit_base, aligned, protect,
                                   K32_MEM_STATE_COMMIT, base,
                                   g_vallocs[i].protect);
            if (err != 0U) {
                (void)k32_valloc_apply(rt, commit_base, aligned,
                                       K32_PAGE_NOACCESS,
                                       K32_MEM_STATE_RESERVE, base,
                                       g_vallocs[i].protect);
                win32_set_last_error(rt, err);
                return 0ULL;
            }
            g_vallocs[i].committed = 1U;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return commit_base;
        }
        win32_set_last_error(rt, WIN32_ERROR_INVALID_ADDRESS);
        return 0ULL;
    }

    uint32_t slot = K32_MAX_VALLOCS;
    for (uint32_t i = 0U; i < K32_MAX_VALLOCS; ++i) {
        if (!g_vallocs[i].active) {
            slot = i;
            break;
        }
    }
    if (slot == K32_MAX_VALLOCS) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }

    const size_t mark = mem_pool_mark(rt->pool);
    void *ptr = NULL;
    if (mem_pool_alloc(rt->pool, aligned, 4096U, &ptr) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    const int commit = ((alloc_type & WIN32_MEM_COMMIT) != 0U) ? 1 : 0;
    if (commit) {
        scrub_avx512(ptr, aligned, 0U);
    }
    /* Reserve-only pages are made inaccessible, committed pages get
     * exactly flProtect. No backend, no success. */
    const uint32_t err = k32_valloc_apply(
        rt, (uint64_t)(uintptr_t)ptr, aligned,
        commit ? protect : K32_PAGE_NOACCESS,
        commit ? K32_MEM_STATE_COMMIT : K32_MEM_STATE_RESERVE,
        (uint64_t)(uintptr_t)ptr, protect);
    if (err != 0U) {
        (void)mem_pool_rollback(rt->pool, mark);
        win32_set_last_error(rt, err);
        return 0ULL;
    }
    g_vallocs[slot].base = (uint8_t *)ptr;
    g_vallocs[slot].size = aligned;
    g_vallocs[slot].protect = protect;
    g_vallocs[slot].active = 1U;
    g_vallocs[slot].committed = (uint8_t)commit;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(uintptr_t)ptr;
}

static uint64_t k32_VirtualFree(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t addr = args[0];
    const size_t size = (size_t)args[1];
    const uint32_t free_type = (uint32_t)args[2];

    if (rt == NULL || addr == 0ULL || args[2] > UINT32_MAX ||
        (free_type != WIN32_MEM_RELEASE &&
         free_type != WIN32_MEM_DECOMMIT)) {
        if (rt != NULL) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        }
        return WIN32_FALSE;
    }
    for (uint32_t i = 0U; i < K32_MAX_VALLOCS; ++i) {
        const uint64_t base = (uint64_t)(uintptr_t)g_vallocs[i].base;
        if (!g_vallocs[i].active || addr < base ||
            addr - base >= g_vallocs[i].size) {
            continue;
        }
        if (free_type == WIN32_MEM_RELEASE) {
            if (addr != base || size != 0U) {
                win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
                return WIN32_FALSE;
            }
            const uint32_t err = k32_valloc_apply(
                rt, base, g_vallocs[i].size, K32_PAGE_NOACCESS,
                K32_MEM_STATE_FREE, 0ULL, 0U);
            if (err != 0U) {
                win32_set_last_error(rt, err);
                return WIN32_FALSE;
            }
            g_vallocs[i].active = 0U;
            g_vallocs[i].committed = 0U;
            g_vallocs[i].protect = 0U;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return WIN32_TRUE;
        }
        /* MEM_DECOMMIT: size 0 decommits to the end of the region. */
        const uint64_t page_base = addr & ~0xFFFULL;
        const uint64_t region_end = base + g_vallocs[i].size;
        uint64_t bytes;
        if (size == 0U) {
            bytes = region_end - page_base;
        } else if (args[1] > 0x40000000ULL) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
            return WIN32_FALSE;
        } else {
            bytes = (args[1] + 0xFFFULL) & ~0xFFFULL;
            if (bytes > region_end - page_base) {
                win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
                return WIN32_FALSE;
            }
        }
        const uint32_t err = k32_valloc_apply(
            rt, page_base, bytes, K32_PAGE_NOACCESS,
            K32_MEM_STATE_RESERVE, base, g_vallocs[i].protect);
        if (err != 0U) {
            win32_set_last_error(rt, err);
            return WIN32_FALSE;
        }
        if (page_base == base && bytes == g_vallocs[i].size) {
            g_vallocs[i].committed = 0U;
        }
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    win32_set_last_error(rt, WIN32_ERROR_INVALID_ADDRESS);
    return WIN32_FALSE;
}

static uint64_t k32_GetProcessHeap(const uint64_t *args) {
    (void)args;
    win32_runtime_t *rt = win32_runtime_active();
    return (rt != NULL && rt->peb != NULL) ? rt->peb->ProcessHeap : 0ULL;
}

static int align_heap_bytes(size_t bytes, size_t *out_bytes) {
    if (bytes > SIZE_MAX - 15U) {
        return 0;
    }
    *out_bytes = (bytes == 0U) ? 16U : ((bytes + 15U) & ~(size_t)15U);
    return 1;
}

static uint64_t k32_HeapAlloc(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_handle_t heap = args[0];
    const uint32_t flags = (uint32_t)args[1];
    const size_t bytes = (size_t)args[2];

    if (rt == NULL || rt->pool == NULL || rt->peb == NULL || heap != rt->peb->ProcessHeap) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if ((flags & ~(WIN32_HEAP_NO_SERIALIZE | WIN32_HEAP_ZERO_MEMORY)) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }

    size_t alloc_bytes = 0U;
    if (!align_heap_bytes(bytes, &alloc_bytes)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    /* A freed block keeps its memory in its slot: the smallest that is large
     * enough is used again. Else a slot without memory, or the slot of the
     * smallest freed block, takes fresh memory. */
    uint32_t slot = K32_MAX_HEAP_BLOCKS, spare = K32_MAX_HEAP_BLOCKS;
    for (uint32_t i = 0U; i < K32_MAX_HEAP_BLOCKS; ++i) {
        if (g_heap_blocks[i].active) {
            continue;
        }
        if (g_heap_blocks[i].size >= alloc_bytes &&
            (slot == K32_MAX_HEAP_BLOCKS || g_heap_blocks[i].size < g_heap_blocks[slot].size)) {
            slot = i;
        }
        if (spare == K32_MAX_HEAP_BLOCKS || g_heap_blocks[i].size < g_heap_blocks[spare].size) {
            spare = i;
        }
    }
    void *ptr = NULL;
    if (slot != K32_MAX_HEAP_BLOCKS) {
        ptr = g_heap_blocks[slot].ptr;
        alloc_bytes = g_heap_blocks[slot].size;
    } else if (spare == K32_MAX_HEAP_BLOCKS ||
               mem_pool_alloc(rt->pool, alloc_bytes, 16U, &ptr) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    } else {
        slot = spare;
    }
    if ((flags & WIN32_HEAP_ZERO_MEMORY) != 0U) {
        scrub_avx512(ptr, alloc_bytes, 0U);
    }

    g_heap_blocks[slot].ptr = (uint8_t *)ptr;
    g_heap_blocks[slot].size = alloc_bytes;
    g_heap_blocks[slot].req_size = bytes;
    g_heap_blocks[slot].active = 1U;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(uintptr_t)ptr;
}

static uint64_t k32_HeapReAlloc(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_handle_t heap = args[0];
    const uint32_t flags = (uint32_t)args[1];
    uint8_t *old_ptr = (uint8_t *)(uintptr_t)args[2];
    const size_t bytes = (size_t)args[3];

    if (rt == NULL || rt->pool == NULL || rt->peb == NULL || heap != rt->peb->ProcessHeap) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return 0ULL;
    }
    if (old_ptr == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    if ((flags & ~(WIN32_HEAP_NO_SERIALIZE | WIN32_HEAP_ZERO_MEMORY |
                    WIN32_HEAP_REALLOC_IN_PLACE_ONLY)) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }

    for (uint32_t i = 0U; i < K32_MAX_HEAP_BLOCKS; ++i) {
        if (g_heap_blocks[i].active && g_heap_blocks[i].ptr == old_ptr) {
            const size_t cap = g_heap_blocks[i].size;
            const size_t old_req = g_heap_blocks[i].req_size;
            size_t new_cap = 0U;
            if (!align_heap_bytes(bytes, &new_cap)) {
                win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
                return 0ULL;
            }
            if (new_cap > cap &&
                (flags & WIN32_HEAP_REALLOC_IN_PLACE_ONLY) != 0U) {
                win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
                return 0ULL;
            }
            if (new_cap <= cap) {
                if ((flags & WIN32_HEAP_ZERO_MEMORY) != 0U && bytes > old_req) {
                    scrub_avx512(old_ptr + old_req, bytes - old_req, 0U);
                }
                if (new_cap < cap) {
                    if ((flags & WIN32_HEAP_ZERO_MEMORY) != 0U) {
                        scrub_avx512(old_ptr + new_cap, cap - new_cap, 0U);
                    }
                    g_heap_blocks[i].size = new_cap;
                }
                g_heap_blocks[i].req_size = bytes;
                win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
                return (uint64_t)(uintptr_t)old_ptr;
            }
            void *new_ptr = NULL;
            if (mem_pool_alloc(rt->pool, new_cap, 16U, &new_ptr) != ERR_OK) {
                win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
                return 0ULL;
            }
            if (old_req > 0U) {
                memcpy(new_ptr, old_ptr, old_req);
            }
            if ((flags & WIN32_HEAP_ZERO_MEMORY) != 0U) {
                scrub_avx512((uint8_t *)new_ptr + old_req, new_cap - old_req, 0U);
            }
            /* The old block is free again, when a slot is left to hold it. */
            for (uint32_t k = 0U; k < K32_MAX_HEAP_BLOCKS; ++k) {
                if (!g_heap_blocks[k].active && g_heap_blocks[k].size == 0U) {
                    g_heap_blocks[k].ptr = old_ptr;
                    g_heap_blocks[k].size = cap;
                    break;
                }
            }
            g_heap_blocks[i].ptr = (uint8_t *)new_ptr;
            g_heap_blocks[i].size = new_cap;
            g_heap_blocks[i].req_size = bytes;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return (uint64_t)(uintptr_t)new_ptr;
        }
    }

    win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
    return 0ULL;
}

static uint64_t k32_HeapFree(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_handle_t heap = args[0];
    const uint32_t flags = (uint32_t)args[1];
    void *ptr = (void *)(uintptr_t)args[2];

    if (rt == NULL || rt->peb == NULL || heap != rt->peb->ProcessHeap) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if ((flags & ~WIN32_HEAP_NO_SERIALIZE) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (ptr == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    for (uint32_t i = 0U; i < K32_MAX_HEAP_BLOCKS; ++i) {
        if (g_heap_blocks[i].active && g_heap_blocks[i].ptr == (uint8_t *)ptr) {
            g_heap_blocks[i].active = 0U;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return WIN32_TRUE;
        }
    }
    win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
    return WIN32_FALSE;
}

static uint64_t k32_GetStdHandle(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t std_id = (uint32_t)args[0];

    if (std_id == WIN32_STD_INPUT_HANDLE) {
        return encode_handle(0U, g_handles[0].gen);
    }
    if (std_id == WIN32_STD_OUTPUT_HANDLE) {
        return encode_handle(1U, g_handles[1].gen);
    }
    if (std_id == WIN32_STD_ERROR_HANDLE) {
        return encode_handle(2U, g_handles[2].gen);
    }
    win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
    return WIN32_INVALID_HANDLE_VALUE;
}

/* CreateFileA opens, creates or truncates a file of up to
 * K32_MAX_FILE_BYTES. Access, share mode, flags and security attributes are
 * validated and enforced against the handle table; anything this layer
 * cannot actually do (delete access, attribute writes, overlapped I/O,
 * delete-on-close, ACLs) fails instead of being silently ignored. */
#define K32_ACCESS_KNOWN_MASK \
    (WIN32_GENERIC_READ | WIN32_GENERIC_WRITE | WIN32_GENERIC_EXECUTE | \
     WIN32_GENERIC_ALL | WIN32_MAXIMUM_ALLOWED | \
     WIN32_ACCESS_SYSTEM_SECURITY | WIN32_DELETE | WIN32_READ_CONTROL | \
     WIN32_WRITE_DAC | WIN32_WRITE_OWNER | WIN32_SYNCHRONIZE | \
     WIN32_FILE_READ_DATA | WIN32_FILE_WRITE_DATA | \
     WIN32_FILE_APPEND_DATA | WIN32_FILE_READ_EA | WIN32_FILE_WRITE_EA | \
     WIN32_FILE_EXECUTE | WIN32_FILE_READ_ATTRIBUTES | \
     WIN32_FILE_WRITE_ATTRIBUTES)
#define K32_ACCESS_DENIED_MASK \
    (WIN32_GENERIC_ALL | WIN32_ACCESS_SYSTEM_SECURITY | WIN32_DELETE | \
     WIN32_WRITE_DAC | WIN32_WRITE_OWNER | WIN32_FILE_WRITE_EA | \
     WIN32_FILE_WRITE_ATTRIBUTES)
#define K32_ACCESS_WRITE_MASK (WIN32_FILE_WRITE_DATA | WIN32_FILE_APPEND_DATA)
#define K32_ACCESS_READ_MASK \
    (WIN32_FILE_READ_DATA | WIN32_FILE_READ_EA | WIN32_FILE_EXECUTE | \
     WIN32_FILE_READ_ATTRIBUTES | WIN32_READ_CONTROL | WIN32_SYNCHRONIZE)
/* Attribute bits (low 23) plus the FILE_FLAG_* top byte; bit 23 unused. */
#define K32_FLAGS_KNOWN_MASK 0xFF7FFFFFU
#define K32_FLAGS_UNSUPPORTED_MASK \
    (WIN32_FILE_FLAG_WRITE_THROUGH | WIN32_FILE_FLAG_OVERLAPPED | \
     WIN32_FILE_FLAG_NO_BUFFERING | WIN32_FILE_FLAG_DELETE_ON_CLOSE | \
     WIN32_FILE_FLAG_BACKUP_SEMANTICS | WIN32_FILE_FLAG_POSIX_SEMANTICS | \
     WIN32_FILE_FLAG_OPEN_REPARSE_POINT | WIN32_FILE_FLAG_OPEN_NO_RECALL | \
     WIN32_FILE_FLAG_FIRST_PIPE_INSTANCE)

/* File attributes, except ARCHIVE and NORMAL, which every new file fits. */
#define K32_CREATE_UNSUPPORTED_MASK \
    (0x007FFFFFU & ~(WIN32_FILE_ATTRIBUTE_NORMAL | 0x00000020U | \
                     WIN32_FILE_FLAG_OPEN_REPARSE_POINT | \
                     WIN32_FILE_FLAG_OPEN_NO_RECALL | \
                     WIN32_FILE_FLAG_FIRST_PIPE_INSTANCE))

typedef struct {
    uint32_t n_length;
    uint32_t reserved0;
    uint64_t security_descriptor;
    int32_t  inherit_handle;
    uint32_t reserved1;
} k32_security_attributes_t;

static uint32_t k32_normalize_access(uint32_t desired, uint32_t *out_granted)
{
    if ((desired & ~K32_ACCESS_KNOWN_MASK) != 0U) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    if ((desired & K32_ACCESS_DENIED_MASK) != 0U) {
        return WIN32_ERROR_ACCESS_DENIED;
    }
    uint32_t granted = desired & (K32_ACCESS_READ_MASK | K32_ACCESS_WRITE_MASK);
    if ((desired & WIN32_GENERIC_READ) != 0U) {
        granted |= WIN32_FILE_READ_DATA | WIN32_FILE_READ_EA |
                   WIN32_FILE_READ_ATTRIBUTES | WIN32_READ_CONTROL |
                   WIN32_SYNCHRONIZE;
    }
    if ((desired & WIN32_GENERIC_WRITE) != 0U) {
        /* Without FILE_WRITE_EA and FILE_WRITE_ATTRIBUTES, which no call
         * here could use. */
        granted |= K32_ACCESS_WRITE_MASK | WIN32_READ_CONTROL |
                   WIN32_SYNCHRONIZE;
    }
    if ((desired & WIN32_GENERIC_EXECUTE) != 0U) {
        granted |= WIN32_FILE_EXECUTE | WIN32_FILE_READ_ATTRIBUTES |
                   WIN32_READ_CONTROL | WIN32_SYNCHRONIZE;
    }
    if ((desired & WIN32_MAXIMUM_ALLOWED) != 0U) {
        granted |= K32_ACCESS_READ_MASK;
    }
    *out_granted = granted;
    return WIN32_ERROR_SUCCESS;
}

static int k32_is_separator(char c)
{
    return c == '\\' || c == '/';
}

static char k32_path_fold(char c)
{
    if (c == '/') {
        return '\\';
    }
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

/* Same-file test for share enforcement: case, slash direction, duplicate
 * separators and leading "./" are folded. Other spellings of one file
 * (relative vs absolute) are not recognized as the same file. */
static int k32_path_equal(const char *a, const char *b)
{
    while (a[0] == '.' && k32_is_separator(a[1])) {
        a += 2;
    }
    while (b[0] == '.' && k32_is_separator(b[1])) {
        b += 2;
    }
    for (;;) {
        while (k32_is_separator(a[0]) && k32_is_separator(a[1])) {
            ++a;
        }
        while (k32_is_separator(b[0]) && k32_is_separator(b[1])) {
            ++b;
        }
        const char ca = k32_path_fold(a[0]);
        const char cb = k32_path_fold(b[0]);
        if (ca != cb) {
            return 0;
        }
        if (ca == '\0') {
            return 1;
        }
        ++a;
        ++b;
    }
}

/* Delete access is never granted, so only reads and writes can conflict
 * between two open handles. */
static int k32_share_conflict(const char *path, uint32_t granted,
                              uint32_t share_mode)
{
    static const struct { uint32_t access, share; } rules[] = {
        { WIN32_FILE_READ_DATA, WIN32_FILE_SHARE_READ },
        { K32_ACCESS_WRITE_MASK, WIN32_FILE_SHARE_WRITE },
    };
    for (uint32_t i = 3U; i < K32_MAX_HANDLES; ++i) {
        const k32_handle_entry_t *ent = &g_handles[i];
        if (ent->kind != HND_FILE ||
            !k32_path_equal(g_files[ent->file_idx].path, path)) {
            continue;
        }
        for (size_t r = 0U; r < sizeof(rules) / sizeof(rules[0]); ++r) {
            if (((granted & rules[r].access) != 0U && (ent->share_mode & rules[r].share) == 0U) ||
                ((ent->granted_access & rules[r].access) != 0U && (share_mode & rules[r].share) == 0U)) {
                return 1;
            }
        }
    }
    return 0;
}

/* The open file path names, or K32_MAX_HANDLES. */
static uint32_t k32_file_find(const char *path)
{
    uint32_t i = 0U;
    while (i < K32_MAX_HANDLES &&
           (g_files[i].refs == 0U || !k32_path_equal(g_files[i].path, path))) {
        ++i;
    }
    return i;
}

/* Room for need bytes, need <= K32_MAX_FILE_BYTES. The pool cannot free the
 * old buffer, so capacity doubles. */
static int k32_file_reserve(win32_runtime_t *rt, k32_file_t *file, size_t need)
{
    size_t cap = 4096U;
    void *data = NULL;
    if (need <= file->cap) {
        return 1;
    }
    while (cap < need) {
        cap *= 2U;
    }
    if (mem_pool_alloc(rt->pool, cap, 16U, &data) != ERR_OK) {
        return 0;
    }
    if (file->size > 0U) {
        memcpy(data, file->data, file->size);
    }
    file->data = (uint8_t *)data;
    file->cap = cap;
    return 1;
}

/* A CreateFileA disposition: file_write with no data. */
static uint32_t k32_file_dispose(win32_runtime_t *rt, const char *path, uint32_t flags)
{
    size_t done = 0U;
    return rt->hooks->file_write(rt->hooks->ctx, path, 0ULL, NULL, 0U, flags, &done);
}

/* Reads path into file, or opens in direct-streaming mode when file_read_at
 * is supplied (no RAM file cache, no 64 KiB cap). */
static uint32_t k32_file_load(win32_runtime_t *rt, k32_file_t *file, const char *path,
                              uint32_t creation, int writes, int plain, int *existed)
{
    if (rt->hooks->file_read_at != NULL) {
        win32_path_info_t info;
        uint32_t err = WIN32_ERROR_FILE_NOT_FOUND;
        if (rt->hooks->path_info != NULL) {
            err = rt->hooks->path_info(rt->hooks->ctx, path, &info);
            if (err == WIN32_ERROR_SUCCESS && (info.attributes & 0x10U) != 0U) {
                return WIN32_ERROR_ACCESS_DENIED;
            }
        }
        *existed = (err == WIN32_ERROR_SUCCESS);
        size_t size = (*existed) ? (size_t)info.size : 0U;
        if (err == WIN32_ERROR_FILE_NOT_FOUND && creation != WIN32_OPEN_EXISTING) {
            size = 0U;
            if (!writes && rt->hooks->file_create == NULL) {
                err = WIN32_ERROR_ACCESS_DENIED;
            } else if (!plain) {
                err = WIN32_ERROR_NOT_SUPPORTED;
            } else if (writes) {
                err = k32_file_dispose(rt, path, WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_EXCL);
            } else {
                err = rt->hooks->file_create(rt->hooks->ctx, path);
            }
        } else if (err == WIN32_ERROR_SUCCESS && creation == WIN32_CREATE_NEW) {
            err = WIN32_ERROR_FILE_EXISTS;
        }
        if (err != WIN32_ERROR_SUCCESS) {
            return err;
        }
        file->data = NULL;
        file->size = size;
        file->cap = 0U;
        file->streaming = 1U;
        return WIN32_ERROR_SUCCESS;
    }

    const size_t mark = mem_pool_mark(rt->pool);
    const size_t aligned_mark = (mark + 15U) & ~(size_t)15U;
    size_t read_cap = K32_FALLBACK_MAX_FILE_BYTES;
    if (rt->hooks->path_info != NULL) {
        win32_path_info_t info;
        if (rt->hooks->path_info(rt->hooks->ctx, path, &info) == WIN32_ERROR_SUCCESS) {
            if (info.size >= (uint64_t)K32_FALLBACK_MAX_FILE_BYTES) {
                return WIN32_ERROR_NOT_ENOUGH_MEMORY;
            }
            read_cap = (size_t)info.size + 1U;
        } else {
            read_cap = 4096U;
        }
    }
    const size_t pool_avail = (rt->pool->capacity > aligned_mark)
                            ? (rt->pool->capacity - aligned_mark) : 0U;
    if (read_cap > pool_avail) {
        read_cap = pool_avail;
    }
    if (read_cap == 0U) {
        return WIN32_ERROR_NOT_ENOUGH_MEMORY;
    }
    void *buf = NULL;
    if (mem_pool_alloc(rt->pool, read_cap, 16U, &buf) != ERR_OK) {
        return WIN32_ERROR_NOT_ENOUGH_MEMORY;
    }
    size_t size = 0U;
    uint32_t err = rt->hooks->file_read(
        rt->hooks->ctx, path, (uint8_t *)buf, read_cap, &size);
    *existed = (err == WIN32_ERROR_SUCCESS);
    if (err == WIN32_ERROR_FILE_NOT_FOUND && creation != WIN32_OPEN_EXISTING) {
        size = 0U;
        if (!writes && rt->hooks->file_create == NULL) {
            err = WIN32_ERROR_ACCESS_DENIED;
        } else if (!plain) {
            err = WIN32_ERROR_NOT_SUPPORTED;
        } else if (writes) {
            err = k32_file_dispose(rt, path, WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_EXCL);
        } else {
            err = rt->hooks->file_create(rt->hooks->ctx, path);
        }
    } else if (err == WIN32_ERROR_SUCCESS && creation == WIN32_CREATE_NEW) {
        err = WIN32_ERROR_FILE_EXISTS;
    } else if (err == WIN32_ERROR_SUCCESS && size > read_cap) {
        err = WIN32_ERROR_NOT_ENOUGH_MEMORY;
    }
    if (err != WIN32_ERROR_SUCCESS) {
        (void)mem_pool_rollback(rt->pool, mark);
        return err;
    }
    const size_t kept = (((size != 0U) ? size : 1U) + 15U) & ~(size_t)15U;
    (void)mem_pool_rollback(rt->pool, aligned_mark + kept);
    file->data = (uint8_t *)buf;
    file->size = size;
    file->cap = kept;
    file->streaming = 0U;
    return WIN32_ERROR_SUCCESS;
}

static uint64_t k32_CreateFileA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const char *path = (const char *)(uintptr_t)args[0];
    const uint32_t desired_access = (uint32_t)args[1];
    const uint32_t share_mode = (uint32_t)args[2];
    const k32_security_attributes_t *security =
        (const k32_security_attributes_t *)(uintptr_t)args[3];
    const uint32_t creation = (uint32_t)args[4];
    const uint32_t flags = (uint32_t)args[5];
    /* args[6] hTemplateFile only applies when creating a file. */

    if (rt == NULL || rt->pool == NULL || path == NULL || path[0] == '\0') {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    size_t path_len = 0U;
    while (path[path_len] != '\0') {
        ++path_len;
        if (path_len >= K32_MAX_PATH_BYTES) {
            win32_set_last_error(rt, WIN32_ERROR_FILENAME_EXCED_RANGE);
            return WIN32_INVALID_HANDLE_VALUE;
        }
    }

    uint32_t granted = 0U;
    const uint32_t access_err = k32_normalize_access(desired_access, &granted);
    if (access_err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, access_err);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if ((share_mode & ~(WIN32_FILE_SHARE_READ | WIN32_FILE_SHARE_WRITE |
                        WIN32_FILE_SHARE_DELETE)) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if ((flags & ~K32_FLAGS_KNOWN_MASK) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if ((flags & K32_FLAGS_UNSUPPORTED_MASK) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    /* Remaining attribute bits and RANDOM_ACCESS/SEQUENTIAL_SCAN hints:
     * Windows ignores attributes for an existing file and may ignore
     * the hints, so accepting them claims nothing we do not do. */

    uint8_t inherit = 0U;
    if (security != NULL) {
        if (security->n_length < sizeof(*security)) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
            return WIN32_INVALID_HANDLE_VALUE;
        }
        if (security->security_descriptor != 0ULL) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
            return WIN32_INVALID_HANDLE_VALUE;
        }
        inherit = (security->inherit_handle != 0) ? 1U : 0U;
    }

    if (creation < WIN32_CREATE_NEW || creation > WIN32_TRUNCATE_EXISTING) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    const int writes = (granted & K32_ACCESS_WRITE_MASK) != 0U;
    const int truncates = creation == WIN32_CREATE_ALWAYS ||
                          creation == WIN32_TRUNCATE_EXISTING;
    /* A new file would need these applied: refuse, do not drop them. */
    const int plain = args[6] == 0ULL && (flags & K32_CREATE_UNSUPPORTED_MASK) == 0U;
    if (truncates && (granted & WIN32_FILE_WRITE_DATA) == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_ACCESS_DENIED);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if (rt->hooks == NULL || rt->hooks->file_read == NULL ||
        (writes && rt->hooks->file_write == NULL) ||
        (creation == WIN32_CREATE_ALWAYS && !plain)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_INVALID_HANDLE_VALUE;
    }

    uint32_t slot = K32_MAX_HANDLES;
    for (uint32_t i = 3U; i < K32_MAX_HANDLES; ++i) {
        if (g_handles[i].kind == HND_NONE) {
            slot = i;
            break;
        }
    }
    if (slot == K32_MAX_HANDLES) {
        win32_set_last_error(rt, WIN32_ERROR_TOO_MANY_OPEN_FILES);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if (k32_share_conflict(path, granted, share_mode)) {
        win32_set_last_error(rt, WIN32_ERROR_SHARING_VIOLATION);
        return WIN32_INVALID_HANDLE_VALUE;
    }

    /* The handle and the file object are chosen above and here, before a hook
     * may change the disk; nothing after a successful change can fail. */
    uint32_t idx = k32_file_find(path);
    int existed = (idx != K32_MAX_HANDLES);
    if (!existed) {
        idx = 0U;
        while (g_files[idx].refs != 0U) {
            ++idx;
        }
    }
    k32_file_t *file = &g_files[idx];

    uint32_t err = WIN32_ERROR_SUCCESS;
    if (truncates) {
        err = k32_file_dispose(rt, path, WIN32_HOOK_WRITE_TRUNC);
        existed = (err == WIN32_ERROR_SUCCESS);
        if (err == WIN32_ERROR_FILE_NOT_FOUND && creation == WIN32_CREATE_ALWAYS) {
            err = k32_file_dispose(rt, path, WIN32_HOOK_WRITE_CREATE | WIN32_HOOK_WRITE_EXCL);
        }
        if (err == WIN32_ERROR_SUCCESS) {
            file->size = 0U;
            if (rt->hooks->file_read_at != NULL) {
                file->streaming = 1U;
                file->data = NULL;
                file->cap = 0U;
            }
        }
    } else if (!existed) {
        err = k32_file_load(rt, file, path, creation, writes, plain, &existed);
    } else if (creation == WIN32_CREATE_NEW) {
        err = WIN32_ERROR_FILE_EXISTS;
    }
    if (err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, err);
        return WIN32_INVALID_HANDLE_VALUE;
    }

    if (file->refs++ == 0U) {
        memcpy(file->path, path, path_len + 1U);
    }
    g_handles[slot].kind = HND_FILE;
    g_handles[slot].file_idx = idx;
    g_handles[slot].pos = 0U;
    g_handles[slot].granted_access = granted;
    g_handles[slot].share_mode = share_mode;
    g_handles[slot].inherit = inherit;
    g_handles[slot].native_obj_id = (rt->hooks->obj_open != NULL)
        ? rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_FILE, path, (uint64_t)file->size)
        : 0U;
    win32_set_last_error(rt, (existed && (creation == WIN32_OPEN_ALWAYS ||
                                          creation == WIN32_CREATE_ALWAYS))
                                 ? WIN32_ERROR_ALREADY_EXISTS
                                 : WIN32_ERROR_SUCCESS);
    return encode_handle(slot, g_handles[slot].gen);
}

uint32_t win32_console_read_line(win32_runtime_t *rt, char *buf, size_t cap, size_t *out_len) {
    if (out_len != NULL) {
        *out_len = 0U;
    }
    if (buf == NULL || cap == 0U) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    if (g_console_pending_pos >= g_console_pending_len) {
        g_console_pending_len = 0U;
        g_console_pending_pos = 0U;
        if (rt == NULL || rt->hooks == NULL || rt->hooks->console_read == NULL) {
            return WIN32_ERROR_NOT_SUPPORTED;
        }
        size_t n = 0U;
        const uint32_t err = rt->hooks->console_read(
            rt->hooks->ctx, g_console_pending, sizeof(g_console_pending) - 1U, &n);
        if (err != WIN32_ERROR_SUCCESS) {
            return err;
        }
        if (n > sizeof(g_console_pending) - 1U) {
            n = sizeof(g_console_pending) - 1U;
        }
        g_console_pending_len = n;
        if (n > 0U && g_console_pending[n - 1U] == '\n' &&
            (n < 2U || g_console_pending[n - 2U] != '\r')) {
            g_console_pending[n - 1U] = '\r';
            g_console_pending[n] = '\n';
            g_console_pending_len = n + 1U;
        }
        if (g_console_pending_len == 0U) {
            return WIN32_ERROR_SUCCESS; /* EOF */
        }
    }
    const size_t avail = g_console_pending_len - g_console_pending_pos;
    const size_t take = (cap < avail) ? cap : avail;
    memcpy(buf, g_console_pending + g_console_pending_pos, take);
    g_console_pending_pos += take;
    if (g_console_pending_pos >= g_console_pending_len) {
        g_console_pending_len = 0U;
        g_console_pending_pos = 0U;
    }
    if (out_len != NULL) {
        *out_len = take;
    }
    return WIN32_ERROR_SUCCESS;
}

static uint64_t k32_ReadFile(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_handle_t h = args[0];
    uint8_t *buf = (uint8_t *)(uintptr_t)args[1];
    const uint32_t to_read = (uint32_t)args[2];
    uint32_t *out_read = (uint32_t *)(uintptr_t)args[3];
    const void *overlapped = (const void *)(uintptr_t)args[4];

    if (out_read != NULL) {
        *out_read = 0U;
    }
    if (overlapped != NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    k32_handle_entry_t *ent = resolve_handle(h);
    if (ent == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (buf == NULL && to_read > 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    if (ent->kind == HND_CONSOLE_IN) {
        if (to_read == 0U) {
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return WIN32_TRUE;
        }
        size_t got = 0U;
        const uint32_t err = win32_console_read_line(rt, (char *)buf, (size_t)to_read, &got);
        if (err != WIN32_ERROR_SUCCESS) {
            win32_set_last_error(rt, err);
            return WIN32_FALSE;
        }
        if (out_read != NULL) {
            *out_read = (uint32_t)got;
        }
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    if (ent->kind != HND_FILE) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if ((ent->granted_access & WIN32_FILE_READ_DATA) == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_ACCESS_DENIED);
        return WIN32_FALSE;
    }

    const k32_file_t *file = &g_files[ent->file_idx];
    if (file->streaming && rt != NULL && rt->hooks != NULL && rt->hooks->file_read_at != NULL) {
        size_t got = 0U;
        const uint32_t err = rt->hooks->file_read_at(
            rt->hooks->ctx, file->path, (uint64_t)ent->pos, buf, (size_t)to_read, &got);
        if (err != WIN32_ERROR_SUCCESS) {
            win32_set_last_error(rt, err);
            return WIN32_FALSE;
        }
        ent->pos += got;
        if (out_read != NULL) {
            *out_read = (uint32_t)got;
        }
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_TRUE;
    }
    const size_t avail = (ent->pos < file->size) ? (file->size - ent->pos) : 0U;
    const size_t take = ((size_t)to_read < avail) ? (size_t)to_read : avail;
    if (take > 0U) {
        memcpy(buf, file->data + ent->pos, take);
        ent->pos += take;
    }
    if (out_read != NULL) {
        *out_read = (uint32_t)take;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static k32_handle_entry_t *open_file(uint64_t h)
{
    k32_handle_entry_t *ent = resolve_handle(h);
    if (ent != NULL && ent->kind == HND_FILE) return ent;
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_HANDLE);
    return NULL;
}

static uint64_t k32_GetFileSizeEx(const uint64_t *args) {
    const k32_handle_entry_t *ent = open_file(args[0]);
    int64_t *out = (int64_t *)(uintptr_t)args[1];
    if (ent == NULL || out == NULL) return WIN32_FALSE;
    *out = (int64_t)g_files[ent->file_idx].size;
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32_GetFileSize(const uint64_t *args) {
    int64_t size = 0;
    uint32_t *high = (uint32_t *)(uintptr_t)args[1];
    const uint64_t ex[2] = { args[0], (uint64_t)(uintptr_t)&size };
    if (!k32_GetFileSizeEx(ex)) return 0xFFFFFFFFULL;
    if (high != NULL) *high = (uint32_t)((uint64_t)size >> 32);
    return (uint32_t)size;
}

/* Moves a handle's position; past the end is allowed, before the start not. */
static int k32_seek(uint64_t h, int64_t distance, uint32_t method, int64_t *out_pos)
{
    k32_handle_entry_t *ent = open_file(h);
    if (ent == NULL) return 0;
    const int64_t from = method == 0U ? 0 : method == 1U ? (int64_t)ent->pos : (int64_t)g_files[ent->file_idx].size;
    if (method > 2U || distance > INT64_MAX - from) {
        win32_set_last_error(win32_runtime_active(), WIN32_ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (from + distance < 0) {
        win32_set_last_error(win32_runtime_active(), 131U); /* ERROR_NEGATIVE_SEEK */
        return 0;
    }
    ent->pos = (size_t)(from + distance);
    *out_pos = from + distance;
    win32_set_last_error(win32_runtime_active(), WIN32_ERROR_SUCCESS);
    return 1;
}

static uint64_t k32_SetFilePointer(const uint64_t *args) {
    int32_t *high = (int32_t *)(uintptr_t)args[2];
    int64_t pos = 0;
    const int64_t distance = high != NULL ? (int64_t)(((uint64_t)(uint32_t)*high << 32) | (uint32_t)args[1]) : (int64_t)(int32_t)args[1];
    if (!k32_seek(args[0], distance, (uint32_t)args[3], &pos)) return 0xFFFFFFFFULL;
    if (high != NULL) *high = (int32_t)(pos >> 32);
    return (uint32_t)pos;
}

static uint64_t k32_SetFilePointerEx(const uint64_t *args) {
    int64_t pos = 0;
    int64_t *out = (int64_t *)(uintptr_t)args[2];
    if (!k32_seek(args[0], (int64_t)args[1], (uint32_t)args[3], &pos)) return WIN32_FALSE;
    if (out != NULL) *out = pos;
    return WIN32_TRUE;
}

/* Writes to an open file: at the end with FILE_APPEND_DATA alone, else at
 * the handle's position. The memory is there before the disk changes. */
static uint32_t k32_file_write(win32_runtime_t *rt, k32_handle_entry_t *ent,
                               const uint8_t *buf, size_t size, size_t *out_written)
{
    k32_file_t *file = &g_files[ent->file_idx];
    const int append = (ent->granted_access & WIN32_FILE_WRITE_DATA) == 0U;
    const size_t at = append ? file->size : ent->pos;
    if (size == 0U) {
        return WIN32_ERROR_SUCCESS;
    }
    if (rt->hooks == NULL || rt->hooks->file_write == NULL) {
        return WIN32_ERROR_NOT_SUPPORTED;
    }
    if (file->streaming) {
        size_t done = 0U;
        const uint32_t err = rt->hooks->file_write(
            rt->hooks->ctx, file->path, (uint64_t)at, buf, size,
            append ? WIN32_HOOK_WRITE_APPEND : 0U, &done);
        if (done > size) done = size;
        if (done > 0U) {
            if (at + done > file->size) file->size = at + done;
            ent->pos = at + done;
        }
        *out_written = done;
        return err;
    }
    if (at >= K32_FALLBACK_MAX_FILE_BYTES) {
        return WIN32_ERROR_DISK_FULL;
    }
    const int cut = size > K32_FALLBACK_MAX_FILE_BYTES - at;
    if (cut) {
        size = K32_FALLBACK_MAX_FILE_BYTES - at;
    }
    if (!k32_file_reserve(rt, file, at + size)) {
        return WIN32_ERROR_NOT_ENOUGH_MEMORY;
    }

    size_t done = 0U;
    const uint32_t err = rt->hooks->file_write(
        rt->hooks->ctx, file->path, at, buf, size,
        append ? WIN32_HOOK_WRITE_APPEND : 0U, &done);
    if (done > size) {
        done = size;
    }
    if (done > 0U) {
        if (at > file->size) {
            memset(file->data + file->size, 0, at - file->size);
        }
        memcpy(file->data + at, buf, done);
        if (at + done > file->size) {
            file->size = at + done;
        }
        ent->pos = at + done;
    }
    *out_written = done;
    return (err == WIN32_ERROR_SUCCESS && cut) ? WIN32_ERROR_DISK_FULL : err;
}

static uint64_t k32_WriteFile(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_handle_t h = args[0];
    const void *buf = (const void *)(uintptr_t)args[1];
    const uint32_t to_write = (uint32_t)args[2];
    uint32_t *out_written = (uint32_t *)(uintptr_t)args[3];
    const void *overlapped = (const void *)(uintptr_t)args[4];

    if (out_written != NULL) {
        *out_written = 0U;
    }
    if (overlapped != NULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_FALSE;
    }
    k32_handle_entry_t *ent = resolve_handle(h);
    if (ent == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    const int to_file = ent->kind == HND_FILE &&
                        (ent->granted_access & K32_ACCESS_WRITE_MASK) != 0U;
    if (!to_file && ent->kind != HND_CONSOLE_OUT && ent->kind != HND_CONSOLE_ERR) {
        win32_set_last_error(rt, WIN32_ERROR_ACCESS_DENIED);
        return WIN32_FALSE;
    }
    if (buf == NULL && to_write > 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }

    if (to_file) {
        size_t done = 0U;
        const uint32_t err = k32_file_write(rt, ent, (const uint8_t *)buf, to_write, &done);
        if (out_written != NULL) {
            *out_written = (uint32_t)done;
        }
        win32_set_last_error(rt, err);
        return (err == WIN32_ERROR_SUCCESS) ? WIN32_TRUE : WIN32_FALSE;
    }

    if (to_write > 0U) {
        if (rt == NULL || rt->hooks == NULL || rt->hooks->console_write == NULL) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
            return WIN32_FALSE;
        }
        rt->hooks->console_write(
            rt->hooks->ctx, ent->kind == HND_CONSOLE_ERR, (const char *)buf, (size_t)to_write);
    }
    if (out_written != NULL) {
        *out_written = to_write;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32_CloseHandle(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const win32_handle_t h = args[0];
    k32_handle_entry_t *ent = resolve_handle(h);
    if (ent == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (ent->kind == HND_CONSOLE_IN || ent->kind == HND_CONSOLE_OUT || ent->kind == HND_CONSOLE_ERR) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (ent->kind == HND_MUTEX || ent->kind == HND_EVENT) {
        /* The object goes with its last handle, and its name with it. */
        k32_sync_t *obj = &g_sync[ent->sync_idx];
        if (obj->active && obj->refs > 0U) {
            --obj->refs;
        }
        if (obj->refs == 0U) {
            memset(obj, 0, sizeof(*obj));
        }
    }
    if (ent->kind == HND_FILE && --g_files[ent->file_idx].refs == 0U) {
        memset(&g_files[ent->file_idx], 0, sizeof(g_files[ent->file_idx]));
    }
    if (ent->kind == HND_THREAD && ent->thread_idx < K32_MAX_THREADS) {
        g_threads[ent->thread_idx].active = 0U;
    }
    if (ent->native_obj_id != 0U && rt != NULL && rt->hooks != NULL && rt->hooks->obj_close != NULL) {
        rt->hooks->obj_close(rt->hooks->ctx, ent->native_obj_id);
    }
    ent->kind = HND_NONE;
    ent->pos = 0U;
    ent->granted_access = 0U;
    ent->share_mode = 0U;
    ent->inherit = 0U;
    ent->sync_idx = 0U;
    ent->file_idx = 0U;
    ent->thread_idx = 0U;
    ent->native_obj_id = 0U;
    ++ent->gen;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

/* Accepts any open disk file, where Windows wants GENERIC_WRITE. It flushes
 * the file's volume, which also makes a CREATE_NEW or DeleteFileA durable. */
static uint64_t k32_FlushFileBuffers(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const k32_handle_entry_t *ent = resolve_handle(args[0]);
    if (ent == NULL || ent->kind != HND_FILE) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    const uint32_t err =
        (rt == NULL || rt->hooks == NULL || rt->hooks->file_sync == NULL)
            ? WIN32_ERROR_NOT_SUPPORTED
            : rt->hooks->file_sync(rt->hooks->ctx, g_files[ent->file_idx].path);
    win32_set_last_error(rt, err);
    return (err == WIN32_ERROR_SUCCESS) ? WIN32_TRUE : WIN32_FALSE;
}

/* A file with any open handle is not deleted, whatever the share mode: there
 * is no delete-pending state. "Same file" is k32_path_equal's test. */
static uint64_t k32_DeleteFileA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const char *path = (const char *)(uintptr_t)args[0];
    uint32_t err = WIN32_ERROR_SUCCESS;

    if (path == NULL || path[0] == '\0') {
        err = WIN32_ERROR_INVALID_PARAMETER;
    } else if (rt == NULL || rt->hooks == NULL || rt->hooks->file_delete == NULL) {
        err = WIN32_ERROR_NOT_SUPPORTED;
    } else if (w32_strlen(path) >= K32_MAX_PATH_BYTES) {
        err = WIN32_ERROR_FILENAME_EXCED_RANGE;
    } else {
        err = (k32_file_find(path) != K32_MAX_HANDLES)
                  ? WIN32_ERROR_SHARING_VIOLATION
                  : rt->hooks->file_delete(rt->hooks->ctx, path);
    }
    win32_set_last_error(rt, err);
    return (err == WIN32_ERROR_SUCCESS) ? WIN32_TRUE : WIN32_FALSE;
}

static uint64_t k32_DeleteFileW(const uint64_t *args) {
    char path[K32_MAX_PATH_BYTES * 3U + 1U];
    const uint16_t *wide = (const uint16_t *)(uintptr_t)args[0];
    win32_runtime_t *rt = win32_runtime_active();
    if (wide == NULL || wide[0] == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    size_t n = 0U;
    while (n < K32_MAX_PATH_BYTES && wide[n] != 0U) ++n;
    if (n >= K32_MAX_PATH_BYTES) {
        win32_set_last_error(rt, WIN32_ERROR_FILENAME_EXCED_RANGE);
        return WIN32_FALSE;
    }
    (void)u32_text_in(args[0], 1, -1, path, sizeof(path));
    const uint64_t a[1] = { (uint64_t)(uintptr_t)path };
    return k32_DeleteFileA(a);
}

/* ---- Mutex and event objects ------------------------------------------ */

static int k32_has_prefix(const char *s, const char *prefix) {
    while (*prefix != '\0') {
        if (*s != *prefix) {
            return 0;
        }
        ++s;
        ++prefix;
    }
    return 1;
}

/* Turns a guest object name (NULL, 8-bit or UTF-16) into the key objects are
 * matched by. NULL is unnamed and sets *named to 0. The key is ASCII: a
 * character above 0x7F, and '%' itself, is written as %XXXX (its UTF-16 code
 * unit in hex), so different names never share a key and a typed "%00E9"
 * cannot collide with the character it stands for. An 8-bit name is read as
 * Latin-1, so it matches the wide name with the same code units. Case is
 * kept. "Local\" is dropped because this is one session; "Global\" stays so
 * the two spaces stay apart. Empty names, names over 260 characters and any
 * other backslash fail with ERROR_INVALID_NAME. */
static uint32_t k32_sync_key(const void *name, int wide, char key[K32_SYNC_NAME_BYTES], int *named) {
    static const char hex[] = "0123456789ABCDEF";
    char full[K32_SYNC_NAME_BYTES];
    size_t chars = 0U;
    size_t len = 0U;

    *named = 0;
    if (name == NULL) {
        return WIN32_ERROR_SUCCESS;
    }
    for (;;) {
        const uint32_t ch = wide ? (uint32_t)((const uint16_t *)name)[chars]
                                 : (uint32_t)((const uint8_t *)name)[chars];
        if (ch == 0U) {
            break;
        }
        if (chars >= K32_SYNC_NAME_MAX) {
            return WIN32_ERROR_INVALID_NAME;
        }
        ++chars;
        if (ch >= 0x80U || ch == (uint32_t)'%') {
            full[len++] = '%';
            full[len++] = hex[(ch >> 12) & 15U];
            full[len++] = hex[(ch >> 8) & 15U];
            full[len++] = hex[(ch >> 4) & 15U];
            full[len++] = hex[ch & 15U];
        } else {
            full[len++] = (char)ch;
        }
    }
    if (chars == 0U) {
        return WIN32_ERROR_INVALID_NAME;
    }
    full[len] = '\0';

    const char *start = full;
    if (k32_has_prefix(start, "Local\\")) {
        start += 6;
    }
    const char *rest = start;
    if (k32_has_prefix(start, "Global\\")) {
        rest += 7;
    }
    if (*rest == '\0') {
        return WIN32_ERROR_INVALID_NAME;
    }
    for (const char *q = rest; *q != '\0'; ++q) {
        if (*q == '\\') {
            return WIN32_ERROR_INVALID_NAME;
        }
    }
    memcpy(key, start, w32_strlen(start) + 1U);
    *named = 1;
    return WIN32_ERROR_SUCCESS;
}

static uint32_t k32_sync_find(const char *key) {
    for (uint32_t i = 0U; i < K32_MAX_SYNC; ++i) {
        if (g_sync[i].active && g_sync[i].name[0] != '\0' && w32_streq(g_sync[i].name, key)) {
            return i;
        }
    }
    return K32_MAX_SYNC;
}

static uint32_t k32_handle_slot_free(void) {
    for (uint32_t i = 3U; i < K32_MAX_HANDLES; ++i) {
        if (g_handles[i].kind == HND_NONE) {
            return i;
        }
    }
    return K32_MAX_HANDLES;
}

static uint64_t k32_sync_handle_commit(uint32_t slot, uint32_t obj, int is_mutex, uint8_t inherit) {
    k32_handle_entry_t *ent = &g_handles[slot];
    ent->kind = is_mutex ? HND_MUTEX : HND_EVENT;
    ent->pos = 0U;
    ent->granted_access = is_mutex ? WIN32_MUTEX_ALL_ACCESS : WIN32_EVENT_ALL_ACCESS;
    ent->share_mode = 0U;
    ent->inherit = inherit;
    ent->sync_idx = obj;
    return encode_handle(slot, ent->gen);
}

/* The shared body of CreateMutex and CreateEvent. An existing object of the
 * same name and kind is opened again (a new handle, ERROR_ALREADY_EXISTS) and
 * every other parameter is ignored; the same name with the
 * other kind fails with ERROR_INVALID_HANDLE. A failed call changes nothing. */
static uint64_t k32_create_sync(int is_mutex, uint64_t sa_arg, int manual, int initial,
                                const void *name, int wide) {
    win32_runtime_t *rt = win32_runtime_active();
    const k32_security_attributes_t *sa = (const k32_security_attributes_t *)(uintptr_t)sa_arg;
    char key[K32_SYNC_NAME_BYTES];
    int named = 0;
    uint8_t inherit = 0U;

    if (sa != NULL) {
        if (sa->n_length < sizeof(*sa)) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
            return 0ULL;
        }
        inherit = (sa->inherit_handle != 0) ? 1U : 0U;
    }
    const uint32_t key_err = k32_sync_key(name, wide, key, &named);
    if (key_err != WIN32_ERROR_SUCCESS) {
        win32_set_last_error(rt, key_err);
        return 0ULL;
    }

    const uint32_t slot = k32_handle_slot_free();
    const uint32_t existing = named ? k32_sync_find(key) : K32_MAX_SYNC;
    if (existing != K32_MAX_SYNC) {
        if ((g_sync[existing].is_mutex != 0U) != (is_mutex != 0)) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
            return 0ULL;
        }
        if (slot == K32_MAX_HANDLES || g_sync[existing].refs == 0xFFFFFFFFU) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
            return 0ULL;
        }
        ++g_sync[existing].refs;
        const uint64_t handle = k32_sync_handle_commit(slot, existing, is_mutex, inherit);
        win32_set_last_error(rt, WIN32_ERROR_ALREADY_EXISTS);
        return handle;
    }

    if (sa != NULL && sa->security_descriptor != 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return 0ULL;
    }
    uint32_t obj = K32_MAX_SYNC;
    for (uint32_t i = 0U; i < K32_MAX_SYNC; ++i) {
        if (!g_sync[i].active) {
            obj = i;
            break;
        }
    }
    if (slot == K32_MAX_HANDLES || obj == K32_MAX_SYNC) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    memset(&g_sync[obj], 0, sizeof(g_sync[obj]));
    g_sync[obj].active = 1U;
    g_sync[obj].is_mutex = is_mutex ? 1U : 0U;
    g_sync[obj].refs = 1U;
    if (is_mutex) {
        g_sync[obj].recursion = initial ? 1U : 0U;
    } else {
        g_sync[obj].manual_reset = manual ? 1U : 0U;
        g_sync[obj].signaled = initial ? 1U : 0U;
    }
    if (named) {
        memcpy(g_sync[obj].name, key, w32_strlen(key) + 1U);
    }
    const uint64_t handle = k32_sync_handle_commit(slot, obj, is_mutex, inherit);
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return handle;
}

static uint64_t k32_CreateMutexA(const uint64_t *args) {
    return k32_create_sync(1, args[0], 0, (uint32_t)args[1] != 0U, (const void *)(uintptr_t)args[2], 0);
}

static uint64_t k32_CreateMutexW(const uint64_t *args) {
    return k32_create_sync(1, args[0], 0, (uint32_t)args[1] != 0U, (const void *)(uintptr_t)args[2], 1);
}

static uint64_t k32_CreateEventA(const uint64_t *args) {
    return k32_create_sync(0, args[0], (uint32_t)args[1] != 0U, (uint32_t)args[2] != 0U,
                           (const void *)(uintptr_t)args[3], 0);
}

static uint64_t k32_CreateEventW(const uint64_t *args) {
    return k32_create_sync(0, args[0], (uint32_t)args[1] != 0U, (uint32_t)args[2] != 0U,
                           (const void *)(uintptr_t)args[3], 1);
}

/* The handle's sync object when it is of the wanted kind and carries the
 * right, else NULL with *err set. */
static k32_sync_t *k32_sync_checked(win32_handle_t h, k32_handle_kind_t kind, uint32_t right,
                                    uint32_t *err) {
    k32_handle_entry_t *ent = resolve_handle(h);
    if (ent == NULL || ent->kind != kind || !g_sync[ent->sync_idx].active) {
        *err = WIN32_ERROR_INVALID_HANDLE;
        return NULL;
    }
    if ((ent->granted_access & right) != right) {
        *err = WIN32_ERROR_ACCESS_DENIED;
        return NULL;
    }
    return &g_sync[ent->sync_idx];
}

static uint64_t k32_ReleaseMutex(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    uint32_t err = WIN32_ERROR_SUCCESS;
    k32_sync_t *obj = k32_sync_checked(args[0], HND_MUTEX, WIN32_MUTEX_MODIFY_STATE, &err);
    if (obj == NULL) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    if (obj->recursion == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_OWNER);
        return WIN32_FALSE;
    }
    --obj->recursion;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32_event_set(const uint64_t *args, uint8_t signaled) {
    win32_runtime_t *rt = win32_runtime_active();
    uint32_t err = WIN32_ERROR_SUCCESS;
    k32_sync_t *obj = k32_sync_checked(args[0], HND_EVENT, WIN32_EVENT_MODIFY_STATE, &err);
    if (obj == NULL) {
        win32_set_last_error(rt, err);
        return WIN32_FALSE;
    }
    obj->signaled = signaled;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32_SetEvent(const uint64_t *args) {
    return k32_event_set(args, 1U);
}

static uint64_t k32_ResetEvent(const uint64_t *args) {
    return k32_event_set(args, 0U);
}

/* One thread: nothing else can signal an object while this call waits. A
 * mutex is therefore always free to its only caller, a signaled event is
 * taken at once, and an unsignaled one can only time out. A finite timeout
 * passes the time on the guest clock; an infinite one would hang forever, so
 * it fails instead of pretending to time out. */
static uint64_t k32_CreateThread(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const size_t req_stack = (size_t)args[1];
    const uint64_t start_addr = args[2];
    const uint64_t param = args[3];
    uint32_t *out_tid = (uint32_t *)(uintptr_t)args[5];

    if (rt == NULL || rt->pool == NULL || start_addr == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }
    uint32_t hslot = K32_MAX_HANDLES;
    for (uint32_t i = 3U; i < K32_MAX_HANDLES; ++i) {
        if (g_handles[i].kind == HND_NONE) { hslot = i; break; }
    }
    uint32_t tslot = K32_MAX_THREADS;
    for (uint32_t i = 0U; i < K32_MAX_THREADS; ++i) {
        if (!g_threads[i].active) { tslot = i; break; }
    }
    if (hslot == K32_MAX_HANDLES || tslot == K32_MAX_THREADS) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }

    k32_thread_t *t = &g_threads[tslot];
    memset(t, 0, sizeof(*t));
    t->active = 1U;
    t->entry = start_addr;
    t->param = param;

    if (rt->hooks != NULL && rt->hooks->thread_create != NULL) {
        size_t stack_sz = req_stack >= 16384U ? req_stack : K32_THREAD_STACK_SZ;
        if (stack_sz > 262144U) stack_sz = 262144U;
        void *stack_mem = NULL;
        if (mem_pool_alloc_zero(rt->pool, stack_sz, 16U, &stack_mem) != ERR_OK) {
            t->active = 0U;
            win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
            return 0ULL;
        }
        uint32_t tid = 0U;
        const uint32_t err = rt->hooks->thread_create(
            rt->hooks->ctx, start_addr, param, stack_mem, stack_sz, &tid);
        if (err != WIN32_ERROR_SUCCESS) {
            t->active = 0U;
            win32_set_last_error(rt, err);
            return 0ULL;
        }
        t->tid = tid;
        t->kernel_backed = 1U;
    } else {
        /* Host fallback without kernel scheduler: assign TID and run on WaitForSingleObject. */
        t->tid = g_next_host_tid++;
        t->kernel_backed = 0U;
    }

    g_handles[hslot].kind = HND_THREAD;
    g_handles[hslot].thread_idx = tslot;
    g_handles[hslot].granted_access = WIN32_SYNCHRONIZE | 0x0040U;
    g_handles[hslot].native_obj_id = (rt->hooks != NULL && rt->hooks->obj_open != NULL)
        ? rt->hooks->obj_open(rt->hooks->ctx, WIN32_OBJ_THREAD, "thread", (uint64_t)t->tid)
        : 0U;
    if (out_tid != NULL) {
        *out_tid = t->tid;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return encode_handle(hslot, g_handles[hslot].gen);
}

static uint64_t k32_GetExitCodeThread(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const k32_handle_entry_t *ent = resolve_handle(args[0]);
    uint32_t *out = (uint32_t *)(uintptr_t)args[1];
    if (ent == NULL || ent->kind != HND_THREAD || ent->thread_idx >= K32_MAX_THREADS || out == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    const k32_thread_t *t = &g_threads[ent->thread_idx];
    if (t->kernel_backed && !t->done && rt != NULL && rt->hooks != NULL && rt->hooks->thread_exit_code != NULL) {
        uint32_t code = 259U;
        if (rt->hooks->thread_exit_code(rt->hooks->ctx, t->tid, &code) == WIN32_ERROR_SUCCESS) {
            *out = code;
            win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
            return WIN32_TRUE;
        }
    }
    *out = t->done ? t->exit_code : 259U; /* STILL_ACTIVE */
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
}

static uint64_t k32_ExitThread(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t code = (uint32_t)args[0];
    if (rt != NULL && rt->hooks != NULL && rt->hooks->thread_current_id != NULL) {
        const uint32_t tid = rt->hooks->thread_current_id(rt->hooks->ctx);
        if (tid != 1U) {
            for (uint32_t i = 0U; i < K32_MAX_THREADS; ++i) {
                if (g_threads[i].active && g_threads[i].tid == tid) {
                    g_threads[i].exit_code = code;
                    g_threads[i].done = 1U;
                    break;
                }
            }
            if (rt->hooks->thread_exit != NULL) {
                rt->hooks->thread_exit(rt->hooks->ctx, code);
            }
            if (rt->hooks->thread_yield != NULL) {
                rt->hooks->thread_yield(rt->hooks->ctx);
            }
            return (uint64_t)code;
        }
    }
    k32_ExitProcess(args);
    return 0ULL;
}

static uint64_t k32_SwitchToThread(const uint64_t *args) {
    (void)args;
    win32_runtime_t *rt = win32_runtime_active();
    if (rt != NULL && rt->hooks != NULL && rt->hooks->thread_yield != NULL) {
        rt->hooks->thread_yield(rt->hooks->ctx);
        return WIN32_TRUE;
    }
    return WIN32_FALSE;
}

static uint64_t k32_WaitForSingleObject(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    k32_handle_entry_t *ent = resolve_handle(args[0]);
    const uint32_t timeout_ms = (uint32_t)args[1];

    if (ent == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_WAIT_FAILED;
    }
    if (ent->kind == HND_THREAD) {
        if (ent->thread_idx >= K32_MAX_THREADS || !g_threads[ent->thread_idx].active) {
            win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
            return WIN32_WAIT_FAILED;
        }
        k32_thread_t *t = &g_threads[ent->thread_idx];
        if (!t->done) {
            if (t->kernel_backed && rt != NULL && rt->hooks != NULL && rt->hooks->thread_wait != NULL) {
                uint32_t code = 0U;
                const uint32_t err = rt->hooks->thread_wait(rt->hooks->ctx, t->tid, timeout_ms, &code);
                if (err == WIN32_WAIT_TIMEOUT) {
                    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
                    return WIN32_WAIT_TIMEOUT;
                }
                if (err != WIN32_ERROR_SUCCESS) {
                    win32_set_last_error(rt, err);
                    return WIN32_WAIT_FAILED;
                }
                t->exit_code = code;
                t->done = 1U;
            } else {
                const uint64_t r = win32_call_guest((const void *)(uintptr_t)t->entry,
                                                    t->param, 0ULL, 0ULL, 0ULL);
                t->exit_code = (uint32_t)r;
                t->done = 1U;
            }
        }
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_WAIT_OBJECT_0;
    }
    if (ent->kind != HND_MUTEX && ent->kind != HND_EVENT) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_WAIT_FAILED;
    }
    if ((ent->granted_access & WIN32_SYNCHRONIZE) == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_ACCESS_DENIED);
        return WIN32_WAIT_FAILED;
    }
    k32_sync_t *obj = &g_sync[ent->sync_idx];
    if (!obj->active) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_WAIT_FAILED;
    }
    if (obj->is_mutex) {
        if (obj->recursion == 0xFFFFFFFFU) {
            win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
            return WIN32_WAIT_FAILED;
        }
        ++obj->recursion;
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_WAIT_OBJECT_0;
    }
    if (obj->signaled) {
        if (!obj->manual_reset) {
            obj->signaled = 0U;
        }
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return WIN32_WAIT_OBJECT_0;
    }
    if (timeout_ms == WIN32_INFINITE) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_WAIT_FAILED;
    }
    if (timeout_ms != 0U) {
        win32_guest_sleep_ms(timeout_ms);
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_WAIT_TIMEOUT;
}

static uint64_t k32_WaitForMultipleObjects(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint32_t count = (uint32_t)args[0];
    const uint64_t *handles = (const uint64_t *)(uintptr_t)args[1];
    const uint32_t wait_all = (uint32_t)args[2];
    const uint32_t timeout_ms = (uint32_t)args[3];
    if (count == 0U || count > 64U || handles == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_WAIT_FAILED;
    }
    for (uint32_t i = 0U; i < count; ++i) {
        const uint64_t sub[2] = { handles[i], (uint64_t)timeout_ms };
        const uint64_t r = k32_WaitForSingleObject(sub);
        if (r == WIN32_WAIT_FAILED) return WIN32_WAIT_FAILED;
        if (!wait_all && r == WIN32_WAIT_OBJECT_0) return WIN32_WAIT_OBJECT_0 + (uint64_t)i;
        if (wait_all && r != WIN32_WAIT_OBJECT_0) return r;
    }
    return WIN32_WAIT_OBJECT_0;
}

static const win32_export_entry_t g_kernel32_exports[] = {
    { "kernel32.dll", "GetLastError",     0U, 0U, k32_GetLastError },
    { "kernel32.dll", "SetLastError",     0U, 1U, k32_SetLastError },
    { "kernel32.dll", "GetCommandLineA",  0U, 0U, k32_GetCommandLineA },
    { "kernel32.dll", "GetModuleHandleA", 0U, 1U, k32_GetModuleHandleA },
    { "kernel32.dll", "ExitProcess",      0U, 1U, k32_ExitProcess },
    { "kernel32.dll", "VirtualAlloc",     0U, 4U, k32_VirtualAlloc },
    { "kernel32.dll", "VirtualFree",      0U, 3U, k32_VirtualFree },
    { "kernel32.dll", "GetProcessHeap",   0U, 0U, k32_GetProcessHeap },
    { "kernel32.dll", "HeapAlloc",        0U, 3U, k32_HeapAlloc },
    { "kernel32.dll", "HeapReAlloc",      0U, 4U, k32_HeapReAlloc },
    { "kernel32.dll", "HeapFree",         0U, 3U, k32_HeapFree },
    { "kernel32.dll", "GetStdHandle",     0U, 1U, k32_GetStdHandle },
    { "kernel32.dll", "CreateFileA",      0U, 7U, k32_CreateFileA },
    { "kernel32.dll", "ReadFile",         0U, 5U, k32_ReadFile },
    { "kernel32.dll", "WriteFile",        0U, 5U, k32_WriteFile },
    { "kernel32.dll", "CloseHandle",      0U, 1U, k32_CloseHandle },
    { "kernel32.dll", "FlushFileBuffers", 0U, 1U, k32_FlushFileBuffers },
    { "kernel32.dll", "GetFileSize",      0U, 2U, k32_GetFileSize },
    { "kernel32.dll", "GetFileSizeEx",    0U, 2U, k32_GetFileSizeEx },
    { "kernel32.dll", "SetFilePointer",   0U, 4U, k32_SetFilePointer },
    { "kernel32.dll", "SetFilePointerEx", 0U, 4U, k32_SetFilePointerEx },
    { "kernel32.dll", "DeleteFileA",      0U, 1U, k32_DeleteFileA },
    { "kernel32.dll", "DeleteFileW",      0U, 1U, k32_DeleteFileW },
    { "kernel32.dll", "CreateMutexA",     0U, 3U, k32_CreateMutexA },
    { "kernel32.dll", "CreateMutexW",     0U, 3U, k32_CreateMutexW },
    { "kernel32.dll", "CreateEventA",     0U, 4U, k32_CreateEventA },
    { "kernel32.dll", "CreateEventW",     0U, 4U, k32_CreateEventW },
    { "kernel32.dll", "ReleaseMutex",     0U, 1U, k32_ReleaseMutex },
    { "kernel32.dll", "SetEvent",         0U, 1U, k32_SetEvent },
    { "kernel32.dll", "ResetEvent",       0U, 1U, k32_ResetEvent },
    { "kernel32.dll", "WaitForSingleObject",    0U, 2U, k32_WaitForSingleObject },
    { "kernel32.dll", "WaitForMultipleObjects", 0U, 4U, k32_WaitForMultipleObjects },
    { "kernel32.dll", "CreateThread",           0U, 6U, k32_CreateThread },
    { "kernel32.dll", "ExitThread",             0U, 1U, k32_ExitThread },
    { "kernel32.dll", "GetExitCodeThread",      0U, 2U, k32_GetExitCodeThread },
    { "kernel32.dll", "SwitchToThread",         0U, 0U, k32_SwitchToThread }
};

const win32_export_entry_t *win32_kernel32_exports(size_t *out_count) {
    if (out_count != NULL) {
        *out_count = sizeof(g_kernel32_exports) / sizeof(g_kernel32_exports[0]);
    }
    return g_kernel32_exports;
}