/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef NATIVE_PE_MODULES_H
#define NATIVE_PE_MODULES_H

/*
 * A process's set of loaded PE32+ modules: the executable and the DLLs it needs, mapped
 * into one mem_pool_t. Loading a module maps and relocates it, registers it, then binds
 * its imports; a DLL named by an import is loaded the same way first, so import cycles
 * bind against modules that are mapped but not yet bound. Imports no provider can supply
 * go to a fallback resolver, the built-in Win32 tables. Modules are initialised in
 * dependency order: a DLL before the modules that import it.
 */

#include "pe_loader.h"

#define PE_MODULES_MAX        32U
#define PE_MODULE_NAME_MAX    64U
#define PE_FORWARD_DEPTH_MAX  16U
#define PE_TLS_CALLBACKS_MAX  64U

#define PE_DLL_PROCESS_DETACH 0U
#define PE_DLL_PROCESS_ATTACH 1U

/* Supplies the bytes of a DLL by its normalised name ("name.dll", lowercase). Returns
 * ERR_OK, or ERR_MODULE_NOT_FOUND to leave the name to the fallback resolver. The bytes
 * must stay valid for the call; the module is copied into the pool. */
typedef int (*pe_module_provider_fn)(
    void           *ctx,
    const char     *dll_name,
    const uint8_t **out_bytes,
    size_t         *out_size
);

/* Calls guest code: fn(a, b, c) with the Microsoft x64 convention, returning RAX. The
 * caller of pe_modules_process_attach supplies it, since how guest code runs (host
 * mprotect, GS base, ring) belongs to the runtime. */
typedef uint64_t (*pe_guest_call_fn)(void *ctx, const void *fn, uint64_t a, uint64_t b, uint64_t c);

typedef struct {
    char              name[PE_MODULE_NAME_MAX];
    pe_loaded_image_t image;
    uint8_t           is_dll;
    uint8_t           attached;
    int32_t           tls_index;          /* -1 without a TLS directory */
    const uint8_t    *tls_template;       /* inside the mapped image */
    size_t            tls_template_size;
    size_t            tls_zero_fill;
    size_t            tls_align;
    const uint8_t    *tls_callbacks;      /* the callback VA array, or NULL */
    uint32_t          tls_callback_count;
} pe_module_t;

typedef struct {
    mem_pool_t           *pool;
    pe_module_provider_fn provider;
    void                 *provider_ctx;
    pe_import_resolver_fn fallback;
    void                 *fallback_ctx;
    pe_module_t           modules[PE_MODULES_MAX];
    uint32_t              count;
    uint32_t              init_order[PE_MODULES_MAX];
    uint32_t              init_count;
    uint32_t              tls_count;
    int                   pending_rc;
    /* The import, DLL or forwarder that made the last call fail. */
    char                  failed_dll[PE_MODULE_NAME_MAX];
    char                  failed_func[PE_MODULE_NAME_MAX];
} pe_module_set_t;

/* provider and fallback may each be NULL. */
int pe_modules_init(
    pe_module_set_t      *set,
    mem_pool_t           *pool,
    pe_module_provider_fn provider,
    void                 *provider_ctx,
    pe_import_resolver_fn fallback,
    void                 *fallback_ctx
);

/* Writes the normalised form of name: lowercase, with ".dll" added when the name has no
 * extension. ERR_INVALID_ARG when it is empty or does not fit PE_MODULE_NAME_MAX. */
int pe_modules_normalise_name(const char *name, char out[PE_MODULE_NAME_MAX]);

/*
 * Loads name and everything it imports. With bytes NULL the provider supplies the file.
 * A module already in the set is not loaded again. On failure the set and the pool are as
 * they were before the call and failed_dll/failed_func name the cause.
 */
int pe_modules_load(
    pe_module_set_t *set,
    const char      *name,
    const uint8_t   *bytes,
    size_t           size,
    uint32_t        *out_index
);

/* The index of the module named name, or -1. */
int32_t pe_modules_find(const pe_module_set_t *set, const char *name);

/* The index of the module whose mapped image holds address, or -1. */
int32_t pe_modules_find_by_address(const pe_module_set_t *set, uint64_t address);

/*
 * GetProcAddress: the address of dll_name!func_name, or of the ordinal when func_name is
 * NULL, following forwarders and loading the DLLs they name. dll_name that no provider
 * has goes to the fallback resolver.
 */
int pe_modules_resolve(
    pe_module_set_t *set,
    const char      *dll_name,
    const char      *func_name,
    uint32_t         ordinal,
    void           **out_address
);

/*
 * Builds a thread's static TLS vector, the array TEB.ThreadLocalStoragePointer points at:
 * one block per module with TLS, a copy of its template followed by zero fill, at the
 * index written to its _tls_index. The vector has at least one entry.
 */
int pe_modules_tls_alloc(const pe_module_set_t *set, mem_pool_t *pool, void ***out_vector);

/*
 * Runs process attach for modules not yet attached, in init order: each module's TLS
 * callbacks, then DllMain of a DLL. The executable's entry point is not called. A DllMain
 * that returns FALSE stops the walk with ERR_DLL_INIT_FAILED and names the DLL in
 * failed_dll; modules attached before it stay attached.
 */
int pe_modules_process_attach(pe_module_set_t *set, pe_guest_call_fn call, void *call_ctx);

#endif /* NATIVE_PE_MODULES_H */
