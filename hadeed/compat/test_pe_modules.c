/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host test of pe_modules and pe_unwind against PE files built by clang and lld-link
 * (compat/fixtures). Usage: test_pe_modules FIXTURE_DIR. Runs the guest code in place:
 * the pool is made executable and GS points at a minimal TEB for TLS. */
#define _GNU_SOURCE
#include <asm/prctl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "pe_modules.h"
#include "pe_unwind.h"

#define POOL_BYTES  (8U * 1024U * 1024U)
#define FILE_MAX    (256U * 1024U)
#define FIXTURES    7U

static uint8_t g_pool_mem[POOL_BYTES] __attribute__((aligned(4096)));
static uint8_t g_teb[0x100] __attribute__((aligned(16)));

typedef struct {
    const char *name;
    uint8_t     bytes[FILE_MAX];
    size_t      size;
} fixture_t;

static fixture_t g_files[FIXTURES] = {
    { "fx_app.exe", {0}, 0 },   { "fx_base.dll", {0}, 0 }, { "fx_mid.dll", {0}, 0 },
    { "fx_cyc_a.dll", {0}, 0 }, { "fx_cyc_b.dll", {0}, 0 }, { "fx_fail.dll", {0}, 0 },
    { "fx_unwind.dll", {0}, 0 },
};

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond, what) check_impl((cond), (what), __LINE__)

static void check_impl(int ok, const char *what, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, what);
    }
}

/* ------------------------------------------------------------- plumbing */

typedef struct {
    const char *deny;   /* a DLL name the provider pretends not to have */
} provider_ctx_t;

static int provider(void *ctx, const char *dll_name, const uint8_t **out_bytes, size_t *out_size) {
    const provider_ctx_t *p = (const provider_ctx_t *)ctx;
    if (p != NULL && p->deny != NULL && strcmp(p->deny, dll_name) == 0) {
        return ERR_MODULE_NOT_FOUND;
    }
    for (unsigned i = 0U; i < FIXTURES; ++i) {
        if (strcmp(g_files[i].name, dll_name) == 0) {
            *out_bytes = g_files[i].bytes;
            *out_size = g_files[i].size;
            return ERR_OK;
        }
    }
    return ERR_MODULE_NOT_FOUND;
}

static uint64_t __attribute__((ms_abi)) host_mul(uint64_t a, uint64_t b) {
    return (uint64_t)((int32_t)a * (int32_t)b);
}

static void *fallback(void *ctx, const char *dll_name, const char *func_name, uint16_t hint,
                      uint64_t ordinal, int *error) {
    (void)ctx;
    (void)hint;
    (void)ordinal;
    if (strcmp(dll_name, "host.dll") == 0 && func_name != NULL && strcmp(func_name, "host_mul") == 0) {
        uint64_t (__attribute__((ms_abi)) *fn)(uint64_t, uint64_t) = host_mul;
        void *p = NULL;
        memcpy(&p, &fn, sizeof p);
        return p;
    }
    *error = 1;
    return NULL;
}

typedef uint64_t (__attribute__((ms_abi)) *ms_fn3_t)(uint64_t, uint64_t, uint64_t);
typedef uint64_t (__attribute__((ms_abi)) *ms_fn0_t)(void);

static uint64_t guest_call(void *ctx, const void *fn, uint64_t a, uint64_t b, uint64_t c) {
    (void)ctx;
    ms_fn3_t f;
    memcpy(&f, &fn, sizeof f);
    return f(a, b, c);
}

static uint64_t call0(void *fn) {
    ms_fn0_t f;
    memcpy(&f, &fn, sizeof f);
    return f();
}

static int set_gs(uint64_t base) {
    return (int)syscall(SYS_arch_prctl, ARCH_SET_GS, base);
}

static void bind_tls(void **vector) {
    memset(g_teb, 0, sizeof g_teb);
    const uint64_t self = (uint64_t)(uintptr_t)g_teb;
    const uint64_t tls = (uint64_t)(uintptr_t)vector;
    memcpy(g_teb + 0x30, &self, 8);
    memcpy(g_teb + 0x58, &tls, 8);
}

static int load_files(const char *dir) {
    for (unsigned i = 0U; i < FIXTURES; ++i) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", dir, g_files[i].name);
        FILE *f = fopen(path, "rb");
        if (f == NULL) {
            fprintf(stderr, "cannot open %s\n", path);
            return 1;
        }
        g_files[i].size = fread(g_files[i].bytes, 1, FILE_MAX, f);
        const int more = fgetc(f) != EOF;
        fclose(f);
        if (g_files[i].size == 0U || more) {
            fprintf(stderr, "%s is empty or over %u bytes\n", path, FILE_MAX);
            return 1;
        }
    }
    return 0;
}

static int32_t order_of(const pe_module_set_t *set, const char *name) {
    const int32_t idx = pe_modules_find(set, name);
    for (uint32_t k = 0U; k < set->init_count; ++k) {
        if ((int32_t)set->init_order[k] == idx) {
            return (int32_t)k;
        }
    }
    return -1;
}

static void *must_resolve(pe_module_set_t *set, const char *dll, const char *func) {
    void *p = NULL;
    const int rc = pe_modules_resolve(set, dll, func, 0U, &p);
    CHECK(rc == ERR_OK && p != NULL, func);
    return p;
}

/* -------------------------------------------------------------- modules */

static pe_module_set_t g_set;

static void test_names(void) {
    char out[PE_MODULE_NAME_MAX];
    CHECK(pe_modules_normalise_name("KERNEL32", out) == ERR_OK && strcmp(out, "kernel32.dll") == 0,
          "a name without extension gets .dll");
    CHECK(pe_modules_normalise_name("Fx_App.EXE", out) == ERR_OK && strcmp(out, "fx_app.exe") == 0,
          "names are lowercased, extensions kept");
    CHECK(pe_modules_normalise_name("", out) == ERR_INVALID_ARG, "an empty name is refused");
    char longname[80];
    memset(longname, 'a', sizeof longname - 1U);
    longname[sizeof longname - 1U] = '\0';
    CHECK(pe_modules_normalise_name(longname, out) == ERR_INVALID_ARG, "an over-long name is refused");
}

static void test_load_and_run(mem_pool_t *pool) {
    /* g_set keeps this pointer for the later tests. */
    static provider_ctx_t pctx = { NULL };
    CHECK(pe_modules_init(&g_set, pool, provider, &pctx, fallback, NULL) == ERR_OK, "init");
    uint32_t app = 0U;
    const int rc = pe_modules_load(&g_set, "fx_app.exe", g_files[0].bytes, g_files[0].size, &app);
    CHECK(rc == ERR_OK, "fx_app.exe and its DLLs load");
    if (rc != ERR_OK) {
        fprintf(stderr, "  rc=%d failed %s!%s\n", rc, g_set.failed_dll, g_set.failed_func);
        return;
    }
    CHECK(g_set.count == 5U, "five modules: app, mid, base and the cycle pair");
    CHECK(g_set.init_count == 5U, "every module is in the init order");
    CHECK(order_of(&g_set, "fx_base") < order_of(&g_set, "fx_mid"), "fx_base initialises before fx_mid");
    CHECK(order_of(&g_set, "fx_cyc_b") < order_of(&g_set, "fx_cyc_a"), "the cycle initialises callee first");
    CHECK(order_of(&g_set, "fx_app.exe") == 4, "the executable initialises last");
    CHECK(pe_modules_find(&g_set, "FX_MID.DLL") >= 0, "lookup ignores case");
    CHECK(g_set.modules[pe_modules_find(&g_set, "fx_base")].tls_index == 0, "fx_base has TLS slot 0");
    CHECK(g_set.tls_count == 1U, "only fx_base has TLS");

    int *attach = (int *)must_resolve(&g_set, "fx_base", "base_attach_count");
    int *tls_cb = (int *)must_resolve(&g_set, "fx_base", "base_tls_cb_count");
    unsigned *reason = (unsigned *)must_resolve(&g_set, "fx_base", "base_cb_reason");
    CHECK(pe_modules_process_attach(&g_set, guest_call, NULL) == ERR_OK, "process attach succeeds");
    CHECK(attach != NULL && *attach == 1, "DllMain ran once with DLL_PROCESS_ATTACH");
    CHECK(tls_cb != NULL && *tls_cb == 1 && reason != NULL && *reason == PE_DLL_PROCESS_ATTACH,
          "the TLS callback ran with DLL_PROCESS_ATTACH");
    CHECK(pe_modules_process_attach(&g_set, guest_call, NULL) == ERR_OK && *attach == 1,
          "a second attach does not run DllMain again");

    void **tls1 = NULL;
    void **tls2 = NULL;
    CHECK(pe_modules_tls_alloc(&g_set, pool, &tls1) == ERR_OK, "TLS vector for thread 1");
    CHECK(pe_modules_tls_alloc(&g_set, pool, &tls2) == ERR_OK, "TLS vector for thread 2");
    bind_tls(tls1);
    CHECK(set_gs((uint64_t)(uintptr_t)g_teb) == 0, "GS points at the TEB");
    pe_module_t *m = &g_set.modules[app];
    const uint64_t result = guest_call(NULL, m->image.image_base + m->image.entry_point_rva,
                                       0U, 0U, 0U);
    CHECK((int32_t)result == 334, "fx_app.exe returns 334 through every import path");
    if ((int32_t)result != 334) {
        fprintf(stderr, "  app_main returned %d\n", (int)(int32_t)result);
    }
    void *tls_get = must_resolve(&g_set, "fx_base", "base_tls_get");
    CHECK((int32_t)call0(tls_get) == 6, "thread 1 keeps its bumped TLS value");
    bind_tls(tls2);
    CHECK((int32_t)call0(tls_get) == 5, "thread 2 starts from the TLS template");
    (void)set_gs(0U);
}

static void test_exports(void) {
    void *add = must_resolve(&g_set, "fx_base", "base_add");
    void *p = NULL;
    CHECK(pe_modules_resolve(&g_set, "fx_base", NULL, 1U, &p) == ERR_OK && p == add,
          "ordinal 1 is base_add");
    CHECK(pe_modules_resolve(&g_set, "fx_mid", "mid_fwd", 0U, &p) == ERR_OK && p == add,
          "a forwarder by name reaches base_add");
    CHECK(pe_modules_resolve(&g_set, "fx_mid", "mid_fwd_ord", 0U, &p) == ERR_OK && p == add,
          "a forwarder by ordinal reaches base_add");
    CHECK(pe_modules_resolve(&g_set, "fx_mid", "mid_loop_a", 0U, &p) == ERR_FORWARDER_LOOP && p == NULL,
          "a forwarder loop stops with ERR_FORWARDER_LOOP");
    CHECK(pe_modules_resolve(&g_set, "fx_base", "no_such_export", 0U, &p) == ERR_EXPORT_NOT_FOUND,
          "a missing name is ERR_EXPORT_NOT_FOUND");
    CHECK(pe_modules_resolve(&g_set, "fx_base", NULL, 99U, &p) == ERR_EXPORT_NOT_FOUND,
          "a missing ordinal is ERR_EXPORT_NOT_FOUND");
    CHECK(pe_modules_resolve(&g_set, "fx_cyc_b", "b_call_a", 0U, &p) == ERR_OK && (int32_t)call0(p) == 7,
          "fx_cyc_b calls back into fx_cyc_a");
    const int32_t base = pe_modules_find(&g_set, "fx_base");
    CHECK(pe_modules_find_by_address(&g_set, (uint64_t)(uintptr_t)add) == base,
          "an export address maps back to its module");
    CHECK(pe_modules_find_by_address(&g_set, 16U) == -1, "an outside address has no module");
}

static void test_failures(mem_pool_t *pool) {
    /* A dependency that cannot be found rolls the whole load back. */
    provider_ctx_t deny = { "fx_base.dll" };
    pe_module_set_t set;
    CHECK(pe_modules_init(&set, pool, provider, &deny, fallback, NULL) == ERR_OK, "init");
    const size_t mark = mem_pool_mark(pool);
    uint32_t idx = 7U;
    int rc = pe_modules_load(&set, "fx_app.exe", g_files[0].bytes, g_files[0].size, &idx);
    CHECK(rc == ERR_IMPORT_UNRESOLVED, "a missing DLL fails the load");
    CHECK(strcmp(set.failed_dll, "fx_base.dll") == 0, "failed_dll names the missing DLL");
    CHECK(set.count == 0U && set.init_count == 0U && set.tls_count == 0U && idx == 0U,
          "the set is empty again");
    CHECK(mem_pool_mark(pool) == mark, "the pool is rolled back");

    /* Without a fallback the missing DLL is ERR_MODULE_NOT_FOUND. */
    CHECK(pe_modules_init(&set, pool, provider, &deny, NULL, NULL) == ERR_OK, "init");
    rc = pe_modules_load(&set, "fx_mid", NULL, 0U, &idx);
    CHECK(rc == ERR_MODULE_NOT_FOUND && mem_pool_mark(pool) == mark, "no fallback: ERR_MODULE_NOT_FOUND");

    /* A DllMain that returns FALSE. */
    CHECK(pe_modules_init(&set, pool, provider, NULL, NULL, NULL) == ERR_OK, "init");
    CHECK(pe_modules_load(&set, "fx_fail", NULL, 0U, &idx) == ERR_OK, "fx_fail.dll loads");
    CHECK(pe_modules_process_attach(&set, guest_call, NULL) == ERR_DLL_INIT_FAILED,
          "a FALSE DllMain is ERR_DLL_INIT_FAILED");
    CHECK(strcmp(set.failed_dll, "fx_fail.dll") == 0, "failed_dll names it");
    CHECK(set.modules[idx].attached == 0U, "it is not marked attached");
    mem_pool_rollback(pool, mark);

    /* A TLS directory whose end lies before its start. */
    static uint8_t bad[FILE_MAX];
    memcpy(bad, g_files[1].bytes, g_files[1].size);
    pe_loaded_image_t img;
    CHECK(pe_map_image(bad, g_files[1].size, pool, &img) == ERR_OK, "fx_base maps");
    const image_data_directory_t tls = pe_data_directory(&img, IMAGE_DIRECTORY_ENTRY_TLS);
    size_t off = 0U;
    CHECK(pe_rva_to_offset(tls.virtual_address, 40U, img.opt.size_of_headers, img.sections,
                           img.section_count, g_files[1].size, &off) == ERR_OK, "TLS directory in the file");
    mem_pool_rollback(pool, mark);
    uint64_t start = 0U;
    memcpy(&start, bad + off, 8);
    const uint64_t end = start - 1U;
    memcpy(bad + off + 8U, &end, 8);
    CHECK(pe_modules_init(&set, pool, NULL, NULL, NULL, NULL) == ERR_OK, "init");
    CHECK(pe_modules_load(&set, "fx_base", bad, g_files[1].size, &idx) == ERR_BAD_TLS,
          "an inverted TLS range is ERR_BAD_TLS");
    CHECK(set.count == 0U && mem_pool_mark(pool) == mark, "and leaves nothing behind");
}

/* --------------------------------------------------------------- unwind */

extern uint64_t probe_call(const void *entry, uint64_t arg1, uint64_t arg2);
extern void probe_capture(void);
extern char probe_ret_site[];
extern uint64_t probe_rsp_at_call;
extern uint64_t probe_captured[14];
extern void (*probe_hook)(void);

static const uint64_t k_sentinel[16] = {
    0, 0, 0, 0x1111111111111103ULL, 0, 0x5555555555555505ULL, 0x6666666666666606ULL,
    0x7777777777777707ULL, 0, 0, 0, 0, 0xCCCCCCCCCCCCCC0CULL, 0xDDDDDDDDDDDDDD0DULL,
    0xEEEEEEEEEEEEEE0EULL, 0xFFFFFFFFFFFFFF0FULL,
};
static const unsigned k_nonvol[8] = { 3U, 5U, 6U, 7U, 12U, 13U, 14U, 15U };

static const pe_loaded_image_t *image_at(uint64_t addr) {
    const int32_t i = pe_modules_find_by_address(&g_set, addr);
    return i >= 0 ? &g_set.modules[i].image : NULL;
}

/* What the hook saw: the unwinding runs inside probe_capture, while the PE frames are live. */
typedef struct {
    pe_context_t       captured;
    pe_context_t       after_big;
    pe_context_t       after_fp;
    pe_unwind_result_t res_big;
    pe_unwind_result_t res_fp;
    int                rc_big;
    int                rc_fp;
    int                rc_short;
    const pe_loaded_image_t *img_capture;
    const pe_loaded_image_t *img_mid;
} live_unwind_t;

static live_unwind_t g_live;

static void on_capture(void) {
    pe_context_t ctx;
    memset(&ctx, 0, sizeof ctx);
    for (unsigned k = 0U; k < 8U; ++k) {
        ctx.gpr[k_nonvol[k]] = probe_captured[k];
    }
    ctx.rip = probe_captured[8];
    ctx.gpr[PE_REG_RSP] = probe_captured[9];
    memcpy(ctx.xmm[6], &probe_captured[10], 16);
    memcpy(ctx.xmm[7], &probe_captured[12], 16);
    g_live.captured = ctx;

    const pe_stack_bounds_t stack = { ctx.gpr[PE_REG_RSP], probe_rsp_at_call };
    g_live.img_capture = image_at(ctx.rip);
    g_live.rc_big = pe_virtual_unwind(g_live.img_capture, PE_UNW_FLAG_EHANDLER, &ctx, &stack, &g_live.res_big);
    g_live.after_big = ctx;
    g_live.img_mid = image_at(ctx.rip);
    g_live.rc_fp = pe_virtual_unwind(g_live.img_mid, 0U, &ctx, &stack, &g_live.res_fp);
    g_live.after_fp = ctx;

    /* The same frame with the stack cut short of the return address. */
    pe_context_t mid = g_live.after_big;
    pe_unwind_result_t res;
    const pe_stack_bounds_t short_stack = { stack.low, probe_rsp_at_call - 8U };
    g_live.rc_short = pe_virtual_unwind(g_live.img_mid, 0U, &mid, &short_stack, &res);
}

static void test_unwind_live(void) {
    void *unw_fp = must_resolve(&g_set, "fx_unwind", "unw_fp");
    if (unw_fp == NULL) {
        return;
    }
    void (*cap)(void) = probe_capture;
    uint64_t cap_addr = 0U;
    memcpy(&cap_addr, &cap, sizeof cap_addr);
    memset(&g_live, 0, sizeof g_live);
    probe_hook = on_capture;
    const uint64_t r = probe_call(unw_fp, cap_addr, 3U);
    probe_hook = NULL;
    CHECK((int32_t)r == 4, "unw_fp returns 3 + 1, so the hook kept the PE registers");

    const pe_context_t *c = &g_live.captured;
    for (unsigned k = 0U; k < 8U; ++k) {
        CHECK(c->gpr[k_nonvol[k]] == 0U, "unw_big zeroed the nonvolatile register before the call");
    }
    CHECK(c->xmm[6][0] == 0U && c->xmm[7][1] == 0U, "unw_big zeroed XMM6 and XMM7");
    CHECK(g_live.img_capture != NULL, "the capture return address is in fx_unwind.dll");

    CHECK(g_live.rc_big == ERR_OK && g_live.res_big.has_function && !g_live.res_big.in_prolog &&
          !g_live.res_big.in_epilog, "unwinds unw_big");
    CHECK(g_live.img_mid == g_live.img_capture && g_live.res_big.handler == NULL, "into unw_fp, with no handler");
    CHECK(g_live.after_big.gpr[PE_REG_RBX] == k_sentinel[PE_REG_RBX], "RBX is the caller's again");

    const pe_context_t *a = &g_live.after_fp;
    CHECK(g_live.rc_fp == ERR_OK && g_live.res_fp.has_function, "unwinds unw_fp through its RBP frame");
    CHECK(a->rip == (uint64_t)(uintptr_t)probe_ret_site, "back at probe_ret_site");
    CHECK(a->gpr[PE_REG_RSP] == probe_rsp_at_call, "RSP is the caller's");
    for (unsigned k = 0U; k < 8U; ++k) {
        CHECK(a->gpr[k_nonvol[k]] == k_sentinel[k_nonvol[k]], "every nonvolatile register is restored");
    }
    CHECK(a->xmm[6][0] == 0x6060606060606006ULL && a->xmm[6][1] == 0x6060606060606006ULL &&
          a->xmm[7][0] == 0x7070707070707007ULL && a->xmm[7][1] == 0x7070707070707007ULL,
          "XMM6 and XMM7 are restored from SAVE_XMM128");
    CHECK(g_live.rc_short == ERR_BAD_UNWIND, "a read past the stack bounds is ERR_BAD_UNWIND");
}

/* Finds pattern in [begin, end) of an image, or returns 0. */
static uint64_t find_code(const pe_loaded_image_t *img, const pe_runtime_function_t *fn,
                          const uint8_t *pat, size_t len) {
    for (uint32_t at = fn->begin_rva; at + len <= fn->end_rva; ++at) {
        if (memcmp(img->image_base + at, pat, len) == 0) {
            return (uint64_t)(uintptr_t)(img->image_base + at);
        }
    }
    return 0U;
}

/* Decodes the pops at code and returns their count; regs gets the register numbers. */
static unsigned decode_pops(const uint8_t *code, unsigned regs[16], const uint8_t **after) {
    unsigned n = 0U;
    for (;;) {
        if (code[0] >= 0x58 && code[0] <= 0x5F && n < 16U) {
            regs[n++] = code[0] & 7U;
            code += 1;
        } else if (code[0] == 0x41 && code[1] >= 0x58 && code[1] <= 0x5F && n < 16U) {
            regs[n++] = 8U + (code[1] & 7U);
            code += 2;
        } else {
            break;
        }
    }
    *after = code;
    return n;
}

static uint64_t g_fake[0x2100 / 8U + 32U] __attribute__((aligned(16)));

static void test_unwind_static(void) {
    const pe_loaded_image_t *img = image_at((uint64_t)(uintptr_t)must_resolve(&g_set, "fx_unwind", "unw_big"));
    void *big = must_resolve(&g_set, "fx_unwind", "unw_big");
    void *fp = must_resolve(&g_set, "fx_unwind", "unw_fp");
    pe_runtime_function_t big_fn;
    pe_runtime_function_t fp_fn;
    if (img == NULL ||
        pe_lookup_function_entry(img, (uint64_t)(uintptr_t)big, &big_fn) != ERR_OK ||
        pe_lookup_function_entry(img, (uint64_t)(uintptr_t)fp, &fp_fn) != ERR_OK) {
        CHECK(0, "unw_big and unw_fp have .pdata entries");
        return;
    }
    const uint64_t base = (uint64_t)(uintptr_t)img->image_base;
    CHECK(base + big_fn.begin_rva == (uint64_t)(uintptr_t)big, "the entry begins at unw_big");
    pe_runtime_function_t none;
    CHECK(pe_lookup_function_entry(img, base + 8U, &none) == ERR_NO_FUNCTION_ENTRY,
          "the headers have no function entry");

    const pe_stack_bounds_t stack = { (uint64_t)(uintptr_t)g_fake, (uint64_t)(uintptr_t)g_fake + sizeof g_fake };
    for (size_t i = 0U; i < sizeof g_fake / 8U; ++i) {
        g_fake[i] = 0xA000000000000000ULL + i;
    }
    pe_context_t ctx;
    pe_unwind_result_t res;

    /* "add rsp, imm32", eight pops, ret. */
    static const uint8_t add_rsp[] = { 0x48, 0x81, 0xC4 };
    const uint64_t epi = find_code(img, &big_fn, add_rsp, sizeof add_rsp);
    CHECK(epi != 0U, "unw_big has an add rsp, imm32 epilog");
    if (epi != 0U) {
        uint32_t imm = 0U;
        memcpy(&imm, (const void *)(uintptr_t)(epi + 3U), 4);
        unsigned regs[16];
        const uint8_t *after = NULL;
        const unsigned n = decode_pops((const uint8_t *)(uintptr_t)(epi + 7U), regs, &after);
        CHECK(n == 8U && after[0] == 0xC3, "the epilog pops eight registers then returns");
        memset(&ctx, 0, sizeof ctx);
        ctx.rip = epi;
        ctx.gpr[PE_REG_RSP] = (uint64_t)(uintptr_t)g_fake;
        CHECK(pe_virtual_unwind(img, 0U, &ctx, &stack, &res) == ERR_OK && res.in_epilog,
              "an address in the epilog is emulated");
        const size_t first = imm / 8U;
        int pops_ok = 1;
        for (unsigned k = 0U; k < n; ++k) {
            pops_ok &= ctx.gpr[regs[k]] == g_fake[first + k];
        }
        CHECK(pops_ok, "each pop takes the next stack slot");
        CHECK(ctx.rip == g_fake[first + n] && ctx.gpr[PE_REG_RSP] == stack.low + imm + 8U * n + 8U,
              "ret takes the slot after the pops");
    }

    /* "lea rsp, [rbp + 8]", two pops, ret: only valid with RBP as frame register. */
    static const uint8_t lea_rsp[] = { 0x48, 0x8D, 0x65 };
    const uint64_t lea = find_code(img, &fp_fn, lea_rsp, sizeof lea_rsp);
    CHECK(lea != 0U, "unw_fp has a lea rsp, [rbp + disp8] epilog");
    if (lea != 0U) {
        const int8_t disp = *(const int8_t *)(uintptr_t)(lea + 3U);
        memset(&ctx, 0, sizeof ctx);
        ctx.rip = lea;
        ctx.gpr[PE_REG_RBP] = (uint64_t)(uintptr_t)&g_fake[16];
        ctx.gpr[PE_REG_RSP] = (uint64_t)(uintptr_t)&g_fake[0];
        CHECK(pe_virtual_unwind(img, 0U, &ctx, &stack, &res) == ERR_OK && res.in_epilog, "lea epilog emulated");
        const size_t slot = 16U + (size_t)(disp / 8);
        CHECK(ctx.gpr[PE_REG_RSI] == g_fake[slot] && ctx.gpr[PE_REG_RBP] == g_fake[slot + 1U] &&
              ctx.rip == g_fake[slot + 2U] && ctx.gpr[PE_REG_RSP] == (uint64_t)(uintptr_t)&g_fake[slot + 3U],
              "RSP comes from RBP, then pop rsi, pop rbp, ret");
    }

    /* At the final ret only the return address is left. */
    const uint64_t ret = base + big_fn.end_rva - 1U;
    CHECK(*(const uint8_t *)(uintptr_t)ret == 0xC3, "unw_big ends with ret");
    memset(&ctx, 0, sizeof ctx);
    ctx.rip = ret;
    ctx.gpr[PE_REG_RSP] = (uint64_t)(uintptr_t)&g_fake[4];
    CHECK(pe_virtual_unwind(img, 0U, &ctx, &stack, &res) == ERR_OK && res.in_epilog &&
          ctx.rip == g_fake[4] && ctx.gpr[PE_REG_RSP] == (uint64_t)(uintptr_t)&g_fake[5],
          "ret alone pops the return address");

    /* Two bytes into the prolog only "push r15" has run. */
    memset(&ctx, 0, sizeof ctx);
    ctx.rip = base + big_fn.begin_rva + 2U;
    ctx.gpr[PE_REG_RSP] = (uint64_t)(uintptr_t)&g_fake[8];
    CHECK(pe_virtual_unwind(img, PE_UNW_FLAG_EHANDLER, &ctx, &stack, &res) == ERR_OK && res.in_prolog &&
          ctx.gpr[15] == g_fake[8] && ctx.rip == g_fake[9] &&
          ctx.gpr[PE_REG_RSP] == (uint64_t)(uintptr_t)&g_fake[10] && ctx.gpr[PE_REG_RBX] == 0U,
          "a partial prolog undoes only the codes that ran");

    /* No image: a leaf. */
    memset(&ctx, 0, sizeof ctx);
    ctx.rip = 0x1234U;
    ctx.gpr[PE_REG_RSP] = (uint64_t)(uintptr_t)&g_fake[2];
    CHECK(pe_virtual_unwind(NULL, 0U, &ctx, &stack, &res) == ERR_OK && !res.has_function &&
          ctx.rip == g_fake[2] && ctx.gpr[PE_REG_RSP] == (uint64_t)(uintptr_t)&g_fake[3],
          "an address in no module unwinds as a leaf");
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s FIXTURE_DIR\n", argv[0]);
        return 2;
    }
    if (load_files(argv[1]) != 0) {
        return 2;
    }
    if (mprotect(g_pool_mem, sizeof g_pool_mem, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("mprotect");
        return 2;
    }
    mem_pool_t pool;
    if (mem_pool_init(&pool, g_pool_mem, sizeof g_pool_mem) != ERR_OK) {
        return 2;
    }
    test_names();
    test_load_and_run(&pool);
    if (g_set.count == 5U) {
        test_exports();
        test_unwind_live();
        test_unwind_static();
    }
    test_failures(&pool);
    if (g_failed != 0) {
        printf("COMPAT_MODULES_TEST=FAIL failed=%d checks=%d\n", g_failed, g_checks);
        return 1;
    }
    printf("COMPAT_MODULES_TEST=PASS checks=%d\n", g_checks);
    return 0;
}
