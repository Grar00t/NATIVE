/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "win32_internal.h"

#define K32_MAX_HANDLES      64U
#define K32_MAX_VALLOCS      32U
#define K32_MAX_HEAP_BLOCKS  128U
#define K32_MAX_FILE_BYTES   65536U

typedef enum {
    HND_NONE = 0,
    HND_CONSOLE_IN,
    HND_CONSOLE_OUT,
    HND_CONSOLE_ERR,
    HND_FILE_RO
} k32_handle_kind_t;

typedef struct {
    k32_handle_kind_t kind;
    uint32_t          gen;
    uint8_t          *data;
    size_t            size;
    size_t            pos;
} k32_handle_entry_t;

typedef struct {
    uint8_t *base;
    size_t   size;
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
        case HND_FILE_RO:
            return WIN32_FILE_TYPE_DISK;
        default:
            return WIN32_FILE_TYPE_UNKNOWN;
    }
}

void win32_kernel32_reset(win32_runtime_t *rt) {
    (void)rt;
    memset(g_handles, 0, sizeof(g_handles));
    memset(g_vallocs, 0, sizeof(g_vallocs));
    memset(g_heap_blocks, 0, sizeof(g_heap_blocks));
    g_console_pending_len = 0U;
    g_console_pending_pos = 0U;
    for (uint32_t i = 0U; i < K32_MAX_HANDLES; ++i) {
        g_handles[i].gen = 1U;
    }
    g_handles[0].kind = HND_CONSOLE_IN;
    g_handles[1].kind = HND_CONSOLE_OUT;
    g_handles[2].kind = HND_CONSOLE_ERR;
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
    if (name == NULL || w32_strieq(name, rt->module_name)) {
        win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
        return rt->peb->ImageBaseAddress;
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

static uint64_t k32_VirtualAlloc(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t req_addr = args[0];
    const size_t req_size = (size_t)args[1];
    const uint32_t alloc_type = (uint32_t)args[2];
    (void)args[3]; /* flProtect */

    if (rt == NULL || rt->pool == NULL) {
        return 0ULL;
    }
    if (req_size == 0U || req_size > (size_t)0x40000000U ||
        (alloc_type & (WIN32_MEM_COMMIT | WIN32_MEM_RESERVE)) == 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return 0ULL;
    }

    const size_t aligned = (req_size + 4095U) & ~(size_t)4095U;
    if (req_addr != 0ULL) {
        for (uint32_t i = 0U; i < K32_MAX_VALLOCS; ++i) {
            if (g_vallocs[i].active && (uint64_t)(uintptr_t)g_vallocs[i].base == req_addr &&
                aligned <= g_vallocs[i].size) {
                if ((alloc_type & WIN32_MEM_COMMIT) != 0U && !g_vallocs[i].committed) {
                    scrub_avx512(g_vallocs[i].base, g_vallocs[i].size, 0U);
                    g_vallocs[i].committed = 1U;
                }
                win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
                return req_addr;
            }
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

    void *ptr = NULL;
    if (mem_pool_alloc(rt->pool, aligned, 4096U, &ptr) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    if ((alloc_type & WIN32_MEM_COMMIT) != 0U) {
        scrub_avx512(ptr, aligned, 0U);
    }

    g_vallocs[slot].base = (uint8_t *)ptr;
    g_vallocs[slot].size = aligned;
    g_vallocs[slot].active = 1U;
    g_vallocs[slot].committed = ((alloc_type & WIN32_MEM_COMMIT) != 0U) ? 1U : 0U;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return (uint64_t)(uintptr_t)ptr;
}

static uint64_t k32_VirtualFree(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const uint64_t addr = args[0];
    const size_t size = (size_t)args[1];
    const uint32_t free_type = (uint32_t)args[2];

    if (addr == 0ULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
    }
    for (uint32_t i = 0U; i < K32_MAX_VALLOCS; ++i) {
        if (g_vallocs[i].active && (uint64_t)(uintptr_t)g_vallocs[i].base == addr) {
            if (free_type == WIN32_MEM_RELEASE) {
                if (size != 0U) {
                    win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
                    return WIN32_FALSE;
                }
                g_vallocs[i].active = 0U;
                g_vallocs[i].committed = 0U;
                win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
                return WIN32_TRUE;
            }
            if (free_type == WIN32_MEM_DECOMMIT && size > 0U && size <= g_vallocs[i].size) {
                g_vallocs[i].committed = 0U;
                win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
                return WIN32_TRUE;
            }
            win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
            return WIN32_FALSE;
        }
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

    uint32_t slot = K32_MAX_HEAP_BLOCKS;
    for (uint32_t i = 0U; i < K32_MAX_HEAP_BLOCKS; ++i) {
        if (!g_heap_blocks[i].active) {
            slot = i;
            break;
        }
    }
    if (slot == K32_MAX_HEAP_BLOCKS) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }

    size_t alloc_bytes = 0U;
    if (!align_heap_bytes(bytes, &alloc_bytes)) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
    }
    void *ptr = NULL;
    if (mem_pool_alloc(rt->pool, alloc_bytes, 16U, &ptr) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return 0ULL;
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

    for (uint32_t i = 0U; i < K32_MAX_HEAP_BLOCKS; ++i) {
        if (g_heap_blocks[i].active && g_heap_blocks[i].ptr == old_ptr) {
            const size_t cap = g_heap_blocks[i].size;
            const size_t old_req = g_heap_blocks[i].req_size;
            size_t new_cap = 0U;
            if (!align_heap_bytes(bytes, &new_cap)) {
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
    (void)args[1]; /* dwFlags */
    void *ptr = (void *)(uintptr_t)args[2];

    if (rt == NULL || rt->peb == NULL || heap != rt->peb->ProcessHeap) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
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

static uint64_t k32_CreateFileA(const uint64_t *args) {
    win32_runtime_t *rt = win32_runtime_active();
    const char *path = (const char *)(uintptr_t)args[0];
    const uint32_t desired_access = (uint32_t)args[1];
    (void)args[2]; /* dwShareMode */
    (void)args[3]; /* lpSecurityAttributes */
    const uint32_t creation = (uint32_t)args[4];
    (void)args[5]; /* dwFlagsAndAttributes */
    (void)args[6]; /* hTemplateFile */

    if (rt == NULL || rt->pool == NULL || path == NULL || path[0] == '\0') {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if ((desired_access & WIN32_GENERIC_WRITE) != 0U) {
        win32_set_last_error(rt, WIN32_ERROR_ACCESS_DENIED);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if (creation != WIN32_OPEN_EXISTING) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_SUPPORTED);
        return WIN32_INVALID_HANDLE_VALUE;
    }
    if (rt->hooks == NULL || rt->hooks->file_read == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_FILE_NOT_FOUND);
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
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return WIN32_INVALID_HANDLE_VALUE;
    }

    const size_t mark = mem_pool_mark(rt->pool);
    void *buf = NULL;
    if (mem_pool_alloc(rt->pool, K32_MAX_FILE_BYTES, 16U, &buf) != ERR_OK) {
        win32_set_last_error(rt, WIN32_ERROR_NOT_ENOUGH_MEMORY);
        return WIN32_INVALID_HANDLE_VALUE;
    }

    size_t read_size = 0U;
    const uint32_t err = rt->hooks->file_read(
        rt->hooks->ctx, path, (uint8_t *)buf, K32_MAX_FILE_BYTES, &read_size);
    if (err != WIN32_ERROR_SUCCESS) {
        (void)mem_pool_rollback(rt->pool, mark);
        win32_set_last_error(rt, err);
        return WIN32_INVALID_HANDLE_VALUE;
    }

    g_handles[slot].kind = HND_FILE_RO;
    g_handles[slot].data = (uint8_t *)buf;
    g_handles[slot].size = read_size;
    g_handles[slot].pos = 0U;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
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
    if (ent->kind != HND_FILE_RO) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }

    const size_t avail = (ent->pos < ent->size) ? (ent->size - ent->pos) : 0U;
    const size_t take = ((size_t)to_read < avail) ? (size_t)to_read : avail;
    if (take > 0U) {
        memcpy(buf, ent->data + ent->pos, take);
        ent->pos += take;
    }
    if (out_read != NULL) {
        *out_read = (uint32_t)take;
    }
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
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
    const k32_handle_entry_t *ent = resolve_handle(h);
    if (ent == NULL) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_HANDLE);
        return WIN32_FALSE;
    }
    if (ent->kind != HND_CONSOLE_OUT && ent->kind != HND_CONSOLE_ERR) {
        win32_set_last_error(rt, WIN32_ERROR_ACCESS_DENIED);
        return WIN32_FALSE;
    }
    if (buf == NULL && to_write > 0U) {
        win32_set_last_error(rt, WIN32_ERROR_INVALID_PARAMETER);
        return WIN32_FALSE;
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
    ent->kind = HND_NONE;
    ent->data = NULL;
    ent->size = 0U;
    ent->pos = 0U;
    ++ent->gen;
    win32_set_last_error(rt, WIN32_ERROR_SUCCESS);
    return WIN32_TRUE;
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
    { "kernel32.dll", "CloseHandle",      0U, 1U, k32_CloseHandle }
};

const win32_export_entry_t *win32_kernel32_exports(size_t *out_count) {
    if (out_count != NULL) {
        *out_count = sizeof(g_kernel32_exports) / sizeof(g_kernel32_exports[0]);
    }
    return g_kernel32_exports;
}