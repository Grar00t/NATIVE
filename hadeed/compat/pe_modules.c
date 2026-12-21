/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "pe_modules.h"

#ifndef PE_FREESTANDING
#include <string.h>
#endif

#define TLS_DIR_SIZE       40U
#define TLS_ALIGN_DEFAULT  16U
#define TLS_ALIGN_SHIFT    20U

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4U) << 32U);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8U);
    p[2] = (uint8_t)(v >> 16U);
    p[3] = (uint8_t)(v >> 24U);
}

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static void copy_name(char dst[PE_MODULE_NAME_MAX], const char *src) {
    size_t i = 0U;
    if (src != NULL) {
        for (; src[i] != '\0' && i + 1U < PE_MODULE_NAME_MAX; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

static int names_equal(const char *a, const char *b) {
    size_t i = 0U;
    for (; a[i] != '\0' && a[i] == b[i]; ++i) {
    }
    return a[i] == b[i];
}

static int in_image(const pe_loaded_image_t *img, uint64_t va, uint64_t len) {
    const uint64_t base = (uint64_t)(uintptr_t)img->image_base;
    return va >= base && len <= (uint64_t)img->image_size && va - base <= (uint64_t)img->image_size - len;
}

int pe_modules_normalise_name(const char *name, char out[PE_MODULE_NAME_MAX]) {
    if (name == NULL || out == NULL || name[0] == '\0') {
        return ERR_INVALID_ARG;
    }
    size_t n = 0U;
    int has_dot = 0;
    for (; name[n] != '\0'; ++n) {
        if (n + 1U >= PE_MODULE_NAME_MAX) {
            return ERR_INVALID_ARG;
        }
        out[n] = ascii_lower(name[n]);
        if (name[n] == '.') {
            has_dot = 1;
        }
    }
    if (!has_dot) {
        static const char ext[] = ".dll";
        if (n + sizeof ext > PE_MODULE_NAME_MAX) {
            return ERR_INVALID_ARG;
        }
        for (size_t i = 0U; i < sizeof ext; ++i) {
            out[n + i] = ext[i];
        }
        return ERR_OK;
    }
    out[n] = '\0';
    return ERR_OK;
}

int pe_modules_init(
    pe_module_set_t      *set,
    mem_pool_t           *pool,
    pe_module_provider_fn provider,
    void                 *provider_ctx,
    pe_import_resolver_fn fallback,
    void                 *fallback_ctx
) {
    if (set == NULL || pool == NULL) {
        return ERR_INVALID_ARG;
    }
    memset(set, 0, sizeof(*set));
    set->pool = pool;
    set->provider = provider;
    set->provider_ctx = provider_ctx;
    set->fallback = fallback;
    set->fallback_ctx = fallback_ctx;
    return ERR_OK;
}

int32_t pe_modules_find(const pe_module_set_t *set, const char *name) {
    char norm[PE_MODULE_NAME_MAX];
    if (set == NULL || pe_modules_normalise_name(name, norm) != ERR_OK) {
        return -1;
    }
    for (uint32_t i = 0U; i < set->count; ++i) {
        if (names_equal(set->modules[i].name, norm)) {
            return (int32_t)i;
        }
    }
    return -1;
}

int32_t pe_modules_find_by_address(const pe_module_set_t *set, uint64_t address) {
    if (set == NULL) {
        return -1;
    }
    for (uint32_t i = 0U; i < set->count; ++i) {
        if (in_image(&set->modules[i].image, address, 1U)) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void note_failure(pe_module_set_t *set, const char *dll, const char *func) {
    copy_name(set->failed_dll, dll);
    copy_name(set->failed_func, func);
}

/* ------------------------------------------------------------------ TLS */

static int parse_tls(pe_module_set_t *set, pe_module_t *m) {
    const pe_loaded_image_t *img = &m->image;
    const image_data_directory_t dir = pe_data_directory(img, IMAGE_DIRECTORY_ENTRY_TLS);
    m->tls_index = -1;
    if (dir.virtual_address == 0U || dir.size == 0U) {
        return ERR_OK;
    }
    if (dir.size < TLS_DIR_SIZE || dir.virtual_address < img->opt.size_of_headers ||
        (uint64_t)dir.virtual_address + TLS_DIR_SIZE > (uint64_t)img->image_size) {
        return ERR_BAD_TLS;
    }
    /* The directory holds virtual addresses, already moved by the base relocations. */
    const uint8_t *d = img->image_base + dir.virtual_address;
    const uint64_t start     = rd64(d + 0U);
    const uint64_t end       = rd64(d + 8U);
    const uint64_t index_va  = rd64(d + 16U);
    const uint64_t callbacks = rd64(d + 24U);
    const uint32_t zero_fill = rd32(d + 32U);
    const uint32_t chars     = rd32(d + 36U);

    if (end < start || (start != end && !in_image(img, start, end - start)) ||
        !in_image(img, index_va, sizeof(uint32_t)) || zero_fill > img->image_size) {
        return ERR_BAD_TLS;
    }
    const uint32_t align_code = (chars >> TLS_ALIGN_SHIFT) & 0xFU;
    size_t align = TLS_ALIGN_DEFAULT;
    if (align_code != 0U) {
        if (align_code > 13U) {   /* IMAGE_SCN_ALIGN_8192BYTES is the largest */
            return ERR_BAD_TLS;
        }
        align = (size_t)1U << (align_code - 1U);
        if (align > MEM_POOL_MAX_ALIGN) {
            return ERR_BAD_TLS;
        }
    }
    uint32_t cb_count = 0U;
    if (callbacks != 0U) {
        if ((callbacks & 7U) != 0U) {
            return ERR_BAD_TLS;
        }
        for (;;) {
            if (!in_image(img, callbacks + (uint64_t)cb_count * 8U, 8U)) {
                return ERR_BAD_TLS;
            }
            const uint64_t fn = rd64((const uint8_t *)(uintptr_t)(callbacks + (uint64_t)cb_count * 8U));
            if (fn == 0U) {
                break;
            }
            if (!in_image(img, fn, 1U) || cb_count == PE_TLS_CALLBACKS_MAX) {
                return ERR_BAD_TLS;
            }
            ++cb_count;
        }
    }
    m->tls_index = (int32_t)set->tls_count++;
    m->tls_template = (const uint8_t *)(uintptr_t)start;
    m->tls_template_size = (size_t)(end - start);
    m->tls_zero_fill = (size_t)zero_fill;
    m->tls_align = align;
    m->tls_callbacks = callbacks != 0U ? (const uint8_t *)(uintptr_t)callbacks : NULL;
    m->tls_callback_count = cb_count;
    wr32((uint8_t *)(uintptr_t)index_va, (uint32_t)m->tls_index);
    return ERR_OK;
}

int pe_modules_tls_alloc(const pe_module_set_t *set, mem_pool_t *pool, void ***out_vector) {
    if (out_vector != NULL) {
        *out_vector = NULL;
    }
    if (set == NULL || pool == NULL || out_vector == NULL) {
        return ERR_INVALID_ARG;
    }
    const size_t mark = mem_pool_mark(pool);
    const size_t slots = set->tls_count > 0U ? (size_t)set->tls_count : 1U;
    void *ptr = NULL;
    int rc = mem_pool_alloc_zero(pool, slots * sizeof(void *), sizeof(void *), &ptr);
    if (rc != ERR_OK) {
        return rc;
    }
    void **vector = (void **)ptr;
    for (uint32_t i = 0U; i < set->count; ++i) {
        const pe_module_t *m = &set->modules[i];
        if (m->tls_index < 0) {
            continue;
        }
        const size_t total = m->tls_template_size + m->tls_zero_fill;
        rc = mem_pool_alloc_zero(pool, total > 0U ? total : 1U, m->tls_align, &ptr);
        if (rc != ERR_OK) {
            mem_pool_rollback(pool, mark);
            return rc;
        }
        if (m->tls_template_size > 0U) {
            memcpy(ptr, m->tls_template, m->tls_template_size);
        }
        vector[m->tls_index] = ptr;
    }
    *out_vector = vector;
    return ERR_OK;
}

/* ------------------------------------------------------------- resolving */

static int load_module(pe_module_set_t *set, const char *norm, const uint8_t *bytes, size_t size,
                       uint32_t *out_index);

/* Splits a forwarder "DLL.Name" or "DLL.#Ordinal" at its last dot. */
static int split_forwarder(const char *fwd, char dll[PE_MODULE_NAME_MAX], char func[PE_MODULE_NAME_MAX],
                           uint32_t *out_ordinal, int *out_by_ordinal) {
    size_t dot = 0U;
    size_t n = 0U;
    int seen = 0;
    for (; fwd[n] != '\0'; ++n) {
        if (fwd[n] == '.') {
            dot = n;
            seen = 1;
        }
    }
    if (!seen || dot == 0U || dot + 1U >= n || dot >= PE_MODULE_NAME_MAX || n - dot > PE_MODULE_NAME_MAX) {
        return ERR_BAD_RVA;
    }
    for (size_t i = 0U; i < dot; ++i) {
        dll[i] = fwd[i];
    }
    dll[dot] = '\0';
    const char *rest = fwd + dot + 1U;
    *out_by_ordinal = 0;
    *out_ordinal = 0U;
    if (rest[0] == '#') {
        uint32_t ord = 0U;
        size_t i = 1U;
        for (; rest[i] >= '0' && rest[i] <= '9'; ++i) {
            ord = ord * 10U + (uint32_t)(rest[i] - '0');
            if (ord > 0xFFFFU) {
                return ERR_BAD_RVA;
            }
        }
        if (i == 1U || rest[i] != '\0') {
            return ERR_BAD_RVA;
        }
        *out_by_ordinal = 1;
        *out_ordinal = ord;
        func[0] = '\0';
        return ERR_OK;
    }
    copy_name(func, rest);
    return ERR_OK;
}

static int resolve_import(pe_module_set_t *set, const char *dll_name, const char *func_name,
                          uint16_t hint, uint32_t ordinal, uint32_t depth, void **out) {
    *out = NULL;
    if (depth > PE_FORWARD_DEPTH_MAX) {
        note_failure(set, dll_name, func_name);
        return ERR_FORWARDER_LOOP;
    }
    char norm[PE_MODULE_NAME_MAX];
    if (pe_modules_normalise_name(dll_name, norm) != ERR_OK) {
        note_failure(set, dll_name, func_name);
        return ERR_INVALID_ARG;
    }
    int32_t found = pe_modules_find(set, norm);
    if (found < 0) {
        uint32_t idx = 0U;
        int rc = load_module(set, norm, NULL, 0U, &idx);
        if (rc == ERR_MODULE_NOT_FOUND) {
            if (set->fallback == NULL) {
                note_failure(set, norm, func_name);
                return ERR_MODULE_NOT_FOUND;
            }
            int err = 0;
            void *addr = set->fallback(set->fallback_ctx, norm, func_name, hint, ordinal, &err);
            if (err != 0 || addr == NULL) {
                note_failure(set, norm, func_name);
                return ERR_IMPORT_UNRESOLVED;
            }
            *out = addr;
            return ERR_OK;
        }
        if (rc != ERR_OK) {
            return rc;
        }
        found = (int32_t)idx;
    }
    void *addr = NULL;
    const char *fwd = NULL;
    int rc = pe_find_export(&set->modules[found].image, func_name, hint, ordinal, &addr, &fwd);
    if (rc != ERR_OK) {
        note_failure(set, norm, func_name);
        return rc;
    }
    if (fwd == NULL) {
        *out = addr;
        return ERR_OK;
    }
    char fwd_dll[PE_MODULE_NAME_MAX];
    char fwd_func[PE_MODULE_NAME_MAX];
    uint32_t fwd_ord = 0U;
    int by_ordinal = 0;
    if (split_forwarder(fwd, fwd_dll, fwd_func, &fwd_ord, &by_ordinal) != ERR_OK) {
        note_failure(set, norm, fwd);
        return ERR_BAD_RVA;
    }
    return resolve_import(set, fwd_dll, by_ordinal ? NULL : fwd_func, 0xFFFFU, fwd_ord, depth + 1U, out);
}

static void *module_resolver(void *ctx, const char *dll_name, const char *func_name,
                             uint16_t hint, uint64_t ordinal, int *error) {
    pe_module_set_t *set = (pe_module_set_t *)ctx;
    void *addr = NULL;
    const int rc = resolve_import(set, dll_name, func_name, func_name != NULL ? hint : 0xFFFFU,
                                  (uint32_t)ordinal, 0U, &addr);
    if (rc != ERR_OK) {
        if (set->pending_rc == ERR_OK) {
            set->pending_rc = rc;
        }
        *error = 1;
        return NULL;
    }
    return addr;
}

static int load_module(pe_module_set_t *set, const char *norm, const uint8_t *bytes, size_t size,
                       uint32_t *out_index) {
    const int32_t existing = pe_modules_find(set, norm);
    if (existing >= 0) {
        *out_index = (uint32_t)existing;
        return ERR_OK;
    }
    if (bytes == NULL) {
        if (set->provider == NULL) {
            return ERR_MODULE_NOT_FOUND;
        }
        const int rc = set->provider(set->provider_ctx, norm, &bytes, &size);
        if (rc != ERR_OK) {
            return rc == ERR_MODULE_NOT_FOUND ? rc : ERR_INVALID_ARG;
        }
        if (bytes == NULL) {
            return ERR_MODULE_NOT_FOUND;
        }
    }
    if (set->count == PE_MODULES_MAX) {
        note_failure(set, norm, NULL);
        return ERR_TOO_MANY_MODULES;
    }
    const uint32_t index = set->count;
    pe_module_t *m = &set->modules[index];
    memset(m, 0, sizeof(*m));
    copy_name(m->name, norm);
    int rc = pe_map_image(bytes, size, set->pool, &m->image);
    if (rc != ERR_OK) {
        note_failure(set, norm, NULL);
        return rc;
    }
    m->is_dll = (m->image.coff.characteristics & IMAGE_FILE_DLL) != 0U;
    /* Registered before binding, so a cycle back to it finds its exports. */
    set->count = index + 1U;
    rc = parse_tls(set, m);
    if (rc != ERR_OK) {
        note_failure(set, norm, NULL);
        return rc;
    }
    rc = pe_bind_imports(&m->image, module_resolver, set);
    if (rc != ERR_OK) {
        if (set->pending_rc != ERR_OK) {
            rc = set->pending_rc;
        } else {
            note_failure(set, norm, NULL);
        }
        return rc;
    }
    set->init_order[set->init_count++] = index;
    *out_index = index;
    return ERR_OK;
}

typedef struct {
    size_t   pool_mark;
    uint32_t count;
    uint32_t init_count;
    uint32_t tls_count;
} set_mark_t;

static set_mark_t set_mark(const pe_module_set_t *set) {
    set_mark_t m = { mem_pool_mark(set->pool), set->count, set->init_count, set->tls_count };
    return m;
}

static void set_rollback(pe_module_set_t *set, set_mark_t m) {
    for (uint32_t i = m.count; i < set->count; ++i) {
        memset(&set->modules[i], 0, sizeof(set->modules[i]));
    }
    set->count = m.count;
    set->init_count = m.init_count;
    set->tls_count = m.tls_count;
    (void)mem_pool_rollback(set->pool, m.pool_mark);
}

int pe_modules_load(pe_module_set_t *set, const char *name, const uint8_t *bytes, size_t size,
                    uint32_t *out_index) {
    if (set == NULL || name == NULL || out_index == NULL || (bytes != NULL && size == 0U)) {
        return ERR_INVALID_ARG;
    }
    char norm[PE_MODULE_NAME_MAX];
    if (pe_modules_normalise_name(name, norm) != ERR_OK) {
        return ERR_INVALID_ARG;
    }
    set->pending_rc = ERR_OK;
    set->failed_dll[0] = '\0';
    set->failed_func[0] = '\0';
    const set_mark_t mark = set_mark(set);
    const int rc = load_module(set, norm, bytes, size, out_index);
    if (rc != ERR_OK) {
        if (set->failed_dll[0] == '\0') {
            note_failure(set, norm, NULL);
        }
        set_rollback(set, mark);
        *out_index = 0U;
    }
    return rc;
}

int pe_modules_resolve(pe_module_set_t *set, const char *dll_name, const char *func_name,
                       uint32_t ordinal, void **out_address) {
    if (out_address != NULL) {
        *out_address = NULL;
    }
    if (set == NULL || dll_name == NULL || out_address == NULL) {
        return ERR_INVALID_ARG;
    }
    set->pending_rc = ERR_OK;
    set->failed_dll[0] = '\0';
    set->failed_func[0] = '\0';
    const set_mark_t mark = set_mark(set);
    const int rc = resolve_import(set, dll_name, func_name, 0xFFFFU, ordinal, 0U, out_address);
    if (rc != ERR_OK) {
        set_rollback(set, mark);
    }
    return rc;
}

/* -------------------------------------------------------- process attach */

int pe_modules_process_attach(pe_module_set_t *set, pe_guest_call_fn call, void *call_ctx) {
    if (set == NULL || call == NULL) {
        return ERR_INVALID_ARG;
    }
    for (uint32_t k = 0U; k < set->init_count; ++k) {
        pe_module_t *m = &set->modules[set->init_order[k]];
        if (m->attached) {
            continue;
        }
        const uint64_t base = (uint64_t)(uintptr_t)m->image.image_base;
        for (uint32_t c = 0U; c < m->tls_callback_count; ++c) {
            const uint64_t fn = rd64(m->tls_callbacks + (size_t)c * 8U);
            (void)call(call_ctx, (const void *)(uintptr_t)fn, base, PE_DLL_PROCESS_ATTACH, 0U);
        }
        if (m->is_dll && m->image.entry_point_rva != 0U) {
            const uint64_t ok = call(call_ctx, m->image.image_base + m->image.entry_point_rva,
                                     base, PE_DLL_PROCESS_ATTACH, 0U);
            if ((uint32_t)ok == 0U) {
                note_failure(set, m->name, NULL);
                return ERR_DLL_INIT_FAILED;
            }
        }
        m->attached = 1U;
    }
    return ERR_OK;
}
