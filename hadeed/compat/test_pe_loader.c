#ifndef PE_FREESTANDING
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "pe_loader.h"

typedef void (*compat_log_fn)(const char *s);

#define FIX_ALIGN_FILE       0x0200U
#define FIX_ALIGN_SEC        0x1000U
#define FIX_LFANEW           0x0080U
#define FIX_SIZE_HEADERS     0x0200U
#define FIX_SIZE_IMAGE       0x4000U
#define FIX_ENTRY_RVA        0x1000U
#define FIX_FILE_SIZE        0x0800U
#define FIX_PREF_BASE        0x140000000ULL

#define FIX_TEXT_RVA         0x1000U
#define FIX_TEXT_RAW         0x0200U
#define FIX_DATA_RVA         0x2000U
#define FIX_DATA_RAW         0x0400U
#define FIX_RELOC_RVA        0x3000U
#define FIX_RELOC_RAW        0x0600U

#define FIX_IMP_DESC_OFF     0x0000U
#define FIX_ILT_OFF          0x0040U
#define FIX_IAT_OFF          0x0060U
#define FIX_RELOC_TARGET_OFF 0x0080U
#define FIX_DLL_NAME_OFF     0x0090U
#define FIX_IBN_OFF          0x00A0U

#define FIX_RELOC_TARGET_VAL 0x140001040ULL
#define FIX_ORDINAL_THUNK    0x800000000000002AULL
#define FIX_BAD_ORDINAL      0xFFFF00000000002AULL

#define SENTINEL_EXITPROC    ((void *)(uintptr_t)0xDEADBEEF11110001ULL)
#define SENTINEL_ORD42       ((void *)(uintptr_t)0xDEADBEEF1111002AULL)

static void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
}

static void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static void wr_u64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
    p[4] = (uint8_t)((v >> 32U) & 0xFFU);
    p[5] = (uint8_t)((v >> 40U) & 0xFFU);
    p[6] = (uint8_t)((v >> 48U) & 0xFFU);
    p[7] = (uint8_t)((v >> 56U) & 0xFFU);
}

static uint64_t rd_u64(const uint8_t *p) {
    return ((uint64_t)p[0]) | ((uint64_t)p[1] << 8U) |
           ((uint64_t)p[2] << 16U) | ((uint64_t)p[3] << 24U) |
           ((uint64_t)p[4] << 32U) | ((uint64_t)p[5] << 40U) |
           ((uint64_t)p[6] << 48U) | ((uint64_t)p[7] << 56U);
}

static int cstr_eq(const char *a, const char *b) {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void write_cstr(uint8_t *dst, const char *s) {
    while (*s) {
        *dst++ = (uint8_t)*s++;
    }
    *dst = 0U;
}

/* ctx, when given, counts the calls. */
static void *test_resolver(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint16_t    hint,
    uint64_t    ordinal,
    int        *error
) {
    (void)hint;
    if (ctx != NULL) {
        ++*(int *)ctx;
    }
    if (dll_name != NULL && cstr_eq(dll_name, "kernel32.dll")) {
        if (func_name != NULL && cstr_eq(func_name, "ExitProcess")) {
            *error = 0;
            return SENTINEL_EXITPROC;
        }
        if (func_name == NULL && ordinal == 42ULL) {
            *error = 0;
            return SENTINEL_ORD42;
        }
    }
    *error = 1;
    return NULL;
}

static void *null_resolver(
    void       *ctx,
    const char *dll_name,
    const char *func_name,
    uint16_t    hint,
    uint64_t    ordinal,
    int        *error
) {
    (void)ctx;
    (void)dll_name;
    (void)func_name;
    (void)hint;
    (void)ordinal;
    *error = 0;
    return NULL;
}

static void build_test_pe(uint8_t *buf, size_t len) {
    memset(buf, 0, len);

    /* DOS header */
    wr_u16(buf + 0x00U, IMAGE_DOS_SIGNATURE);
    wr_u32(buf + 0x3CU, FIX_LFANEW);

    /* NT headers */
    const size_t nt = FIX_LFANEW;
    wr_u32(buf + nt + 0x00U, IMAGE_NT_SIGNATURE);
    /* COFF */
    wr_u16(buf + nt + 0x04U, IMAGE_FILE_MACHINE_AMD64);
    wr_u16(buf + nt + 0x06U, 3U);
    wr_u16(buf + nt + 0x14U, 240U);

    /* Optional header64 at nt + 24 */
    const size_t opt = nt + 24U;
    wr_u16(buf + opt + 0U, IMAGE_NT_OPTIONAL_HDR64_MAGIC);
    wr_u32(buf + opt + 16U, FIX_ENTRY_RVA);
    wr_u64(buf + opt + 24U, FIX_PREF_BASE);
    wr_u32(buf + opt + 32U, FIX_ALIGN_SEC);
    wr_u32(buf + opt + 36U, FIX_ALIGN_FILE);
    wr_u32(buf + opt + 56U, FIX_SIZE_IMAGE);
    wr_u32(buf + opt + 60U, FIX_SIZE_HEADERS);
    wr_u32(buf + opt + 108U, PE_DATA_DIR_COUNT);

    /* Data Directory 1 (Import) and 5 (BaseReloc) */
    const size_t dd = opt + 112U;
    wr_u32(buf + dd + (1U * 8U) + 0U, FIX_DATA_RVA + FIX_IMP_DESC_OFF);
    wr_u32(buf + dd + (1U * 8U) + 4U, 40U);
    wr_u32(buf + dd + (5U * 8U) + 0U, FIX_RELOC_RVA);
    wr_u32(buf + dd + (5U * 8U) + 4U, 12U);

    /* Section headers at opt + 240 */
    const size_t sec = opt + 240U;
    /* .text */
    write_cstr(buf + sec + 0U, ".text");
    wr_u32(buf + sec + 8U, 0x100U);
    wr_u32(buf + sec + 12U, FIX_TEXT_RVA);
    wr_u32(buf + sec + 16U, 0x200U);
    wr_u32(buf + sec + 20U, FIX_TEXT_RAW);
    wr_u32(buf + sec + 36U, IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE);

    /* .data (VirtualSize 0x300 > SizeOfRawData 0x200 => BSS tail at 0x2200..0x22FF) */
    const size_t s1 = sec + 40U;
    write_cstr(buf + s1 + 0U, ".data");
    wr_u32(buf + s1 + 8U, 0x300U);
    wr_u32(buf + s1 + 12U, FIX_DATA_RVA);
    wr_u32(buf + s1 + 16U, 0x200U);
    wr_u32(buf + s1 + 20U, FIX_DATA_RAW);
    wr_u32(buf + s1 + 36U, IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE);

    /* .reloc */
    const size_t s2 = sec + 80U;
    write_cstr(buf + s2 + 0U, ".reloc");
    wr_u32(buf + s2 + 8U, 0x100U);
    wr_u32(buf + s2 + 12U, FIX_RELOC_RVA);
    wr_u32(buf + s2 + 16U, 0x200U);
    wr_u32(buf + s2 + 20U, FIX_RELOC_RAW);
    wr_u32(buf + s2 + 36U, IMAGE_SCN_MEM_READ);

    /* .text payload */
    buf[FIX_TEXT_RAW] = 0xC3U;

    /* .data payload: import descriptor + terminator */
    wr_u32(buf + FIX_DATA_RAW + FIX_IMP_DESC_OFF + 0U, FIX_DATA_RVA + FIX_ILT_OFF);
    wr_u32(buf + FIX_DATA_RAW + FIX_IMP_DESC_OFF + 12U, FIX_DATA_RVA + FIX_DLL_NAME_OFF);
    wr_u32(buf + FIX_DATA_RAW + FIX_IMP_DESC_OFF + 16U, FIX_DATA_RVA + FIX_IAT_OFF);

    write_cstr(buf + FIX_DATA_RAW + FIX_DLL_NAME_OFF, "kernel32.dll");
    wr_u16(buf + FIX_DATA_RAW + FIX_IBN_OFF, 7U);
    write_cstr(buf + FIX_DATA_RAW + FIX_IBN_OFF + 2U, "ExitProcess");

    wr_u64(buf + FIX_DATA_RAW + FIX_ILT_OFF + 0U, FIX_DATA_RVA + FIX_IBN_OFF);
    wr_u64(buf + FIX_DATA_RAW + FIX_ILT_OFF + 8U, FIX_ORDINAL_THUNK);
    wr_u64(buf + FIX_DATA_RAW + FIX_ILT_OFF + 16U, 0ULL);

    wr_u64(buf + FIX_DATA_RAW + FIX_RELOC_TARGET_OFF, FIX_RELOC_TARGET_VAL);

    /* .reloc block: VA=0x2000, size=12, DIR64 at 0x080, ABSOLUTE at 0 */
    wr_u32(buf + FIX_RELOC_RAW + 0U, FIX_DATA_RVA);
    wr_u32(buf + FIX_RELOC_RAW + 4U, 12U);
    wr_u16(buf + FIX_RELOC_RAW + 8U, (uint16_t)((IMAGE_REL_BASED_DIR64 << 12U) | FIX_RELOC_TARGET_OFF));
    wr_u16(buf + FIX_RELOC_RAW + 10U, (uint16_t)(IMAGE_REL_BASED_ABSOLUTE << 12U));
}

#define CHECK_OK(cond, code) do { if (!(cond)) { return (code); } } while (0)

static _Alignas(4096) uint8_t test_pool_storage[65536];
static _Alignas(64) uint8_t test_scrub_buf[512];
static uint8_t test_pe_buf[FIX_FILE_SIZE];

static int test_mem_pool_and_scrub(compat_log_fn log_fn) {
    mem_pool_t pool;
    CHECK_OK(mem_pool_init(NULL, test_pool_storage, sizeof(test_pool_storage)) == ERR_INVALID_ARG, 10);
    CHECK_OK(mem_pool_init(&pool, NULL, 4096U) == ERR_INVALID_ARG, 11);
    CHECK_OK(pool.base == NULL && pool.capacity == 0U && pool.offset == 0U, 12);
    CHECK_OK(mem_pool_init(&pool, test_pool_storage, 0U) == ERR_INVALID_ARG, 13);
    CHECK_OK(pool.base == NULL && pool.capacity == 0U && pool.offset == 0U, 14);
    CHECK_OK(mem_pool_init(&pool, test_pool_storage + 8U, 4096U) == ERR_MISALIGNED, 15);
    CHECK_OK(pool.base == NULL && pool.capacity == 0U && pool.offset == 0U, 16);

    CHECK_OK(mem_pool_init(&pool, test_pool_storage, sizeof(test_pool_storage)) == ERR_OK, 17);
    void *ptr = &pool;
    CHECK_OK(mem_pool_alloc(&pool, 0U, 16U, &ptr) == ERR_OK && ptr == test_pool_storage, 18);
    CHECK_OK(mem_pool_alloc(&pool, 16U, 0U, &ptr) == ERR_MISALIGNED && ptr == NULL, 19);
    CHECK_OK(mem_pool_alloc(&pool, 16U, 3U, &ptr) == ERR_MISALIGNED, 20);
    CHECK_OK(mem_pool_alloc(&pool, 16U, 8192U, &ptr) == ERR_MISALIGNED, 21);
    CHECK_OK(mem_pool_alloc(&pool, SIZE_MAX, 16U, &ptr) == ERR_POOL_EXHAUSTED, 22);
    CHECK_OK(mem_pool_alloc(&pool, sizeof(test_pool_storage) + 1U, 1U, &ptr) == ERR_POOL_EXHAUSTED, 23);
    CHECK_OK(mem_pool_alloc(&pool, 1U, 1U, NULL) == ERR_INVALID_ARG && pool.offset == 0U, 27);
    for (size_t align = 1U; align <= MEM_POOL_MAX_ALIGN; align *= 2U) {
        CHECK_OK(mem_pool_alloc(&pool, 1U, align, &ptr) == ERR_OK, 28);
        CHECK_OK(((uintptr_t)ptr & (align - 1U)) == 0U, 29);
    }

    const size_t mark = mem_pool_mark(&pool);
    CHECK_OK(mem_pool_alloc(&pool, 256U, 64U, &ptr) == ERR_OK, 24);
    CHECK_OK(mem_pool_rollback(&pool, pool.offset + 1U) == ERR_INVALID_ARG, 25);
    CHECK_OK(mem_pool_rollback(&pool, mark) == ERR_OK && pool.offset == mark, 26);

    /* Scrub contract tests */
    scrub_avx512(NULL, 0U, 0xAAU);
    static const size_t offsets[] = {0U, 1U, 7U};
    static const size_t lengths[] = {1U, 15U, 63U, 64U, 65U, 255U, 256U, 300U};
    for (size_t oi = 0U; oi < 3U; ++oi) {
        for (size_t li = 0U; li < 8U; ++li) {
            const size_t off = offsets[oi];
            const size_t len = lengths[li];
            for (size_t k = 0U; k < sizeof(test_scrub_buf); ++k) {
                test_scrub_buf[k] = 0xCCU;
            }
            scrub_avx512(test_scrub_buf + 16U + off, len, 0x5AU);
            for (size_t k = 0U; k < 16U + off; ++k) {
                CHECK_OK(test_scrub_buf[k] == 0xCCU, 30);
            }
            for (size_t k = 0U; k < len; ++k) {
                CHECK_OK(test_scrub_buf[16U + off + k] == 0x5AU, 31);
            }
            for (size_t k = 16U + off + len; k < sizeof(test_scrub_buf); ++k) {
                CHECK_OK(test_scrub_buf[k] == 0xCCU, 32);
            }
            /* The Microsoft x64 entry point writes exactly the same range. */
            scrub_avx512_msabi(test_scrub_buf + 16U + off, len, 0xA5U);
            for (size_t k = 0U; k < sizeof(test_scrub_buf); ++k) {
                const int inside = k >= 16U + off && k < 16U + off + len;
                CHECK_OK(test_scrub_buf[k] == (inside ? 0xA5U : 0xCCU), 34);
            }
        }
    }

    const uint32_t spath = scrub_get_last_path();
    CHECK_OK(spath == 1U || spath == 2U, 33);
    if (log_fn != NULL) {
        log_fn(spath == 1U ? "scrub_path=avx512\n" : "scrub_path=fallback\n");
    }
    return 0;
}

static int test_rva_and_loader(void) {
    mem_pool_t pool;
    CHECK_OK(mem_pool_init(&pool, test_pool_storage, sizeof(test_pool_storage)) == ERR_OK, 40);

    build_test_pe(test_pe_buf, sizeof(test_pe_buf));

    /* RVA translation tests */
    image_section_header_t secs[2];
    memset(secs, 0, sizeof(secs));
    secs[0].virtual_address = FIX_TEXT_RVA;
    secs[0].virtual_size = 0x100U;
    secs[0].pointer_to_raw_data = FIX_TEXT_RAW;
    secs[0].size_of_raw_data = 0x200U;
    secs[1].virtual_address = FIX_DATA_RVA;
    secs[1].virtual_size = 0x300U;
    secs[1].pointer_to_raw_data = FIX_DATA_RAW;
    secs[1].size_of_raw_data = 0x200U;

    size_t off = 0U;
    #define RVA(rva, length, size) \
        pe_rva_to_offset((rva), (length), FIX_SIZE_HEADERS, secs, 2U, (size), &off)
    CHECK_OK(pe_rva_to_offset(0x40U, 1U, FIX_SIZE_HEADERS, secs, 2U, FIX_FILE_SIZE, NULL) == ERR_INVALID_ARG, 41);
    CHECK_OK(pe_rva_to_offset(0x40U, 1U, FIX_SIZE_HEADERS, NULL, 2U, FIX_FILE_SIZE, &off) == ERR_INVALID_ARG, 46);
    CHECK_OK(RVA(0x40U, 4U, FIX_FILE_SIZE) == ERR_OK && off == 0x40U, 42);
    CHECK_OK(RVA(0x100U, 1U, 0x80U) == ERR_BAD_RVA, 43);
    CHECK_OK(RVA(FIX_SIZE_HEADERS - 4U, 4U, FIX_FILE_SIZE) == ERR_OK, 47);
    CHECK_OK(RVA(FIX_SIZE_HEADERS - 4U, 5U, FIX_FILE_SIZE) == ERR_BAD_RVA, 48);
    CHECK_OK(RVA(FIX_TEXT_RVA + 4U, 8U, FIX_FILE_SIZE) == ERR_OK && off == FIX_TEXT_RAW + 4U, 44);
    /* The zero fill after the raw data has no file offset, nor does a range reaching it. */
    CHECK_OK(RVA(FIX_DATA_RVA + 0x200U, 1U, FIX_FILE_SIZE) == ERR_BAD_RVA, 45);
    CHECK_OK(RVA(FIX_DATA_RVA + 0x200U, 0U, FIX_FILE_SIZE) == ERR_BAD_RVA, 49);
    CHECK_OK(RVA(FIX_DATA_RVA + 0x1F8U, 8U, FIX_FILE_SIZE) == ERR_OK && off == FIX_DATA_RAW + 0x1F8U, 104);
    CHECK_OK(RVA(FIX_DATA_RVA + 0x1F8U, 9U, FIX_FILE_SIZE) == ERR_BAD_RVA, 105);
    CHECK_OK(RVA(FIX_DATA_RVA + 8U, SIZE_MAX, FIX_FILE_SIZE) == ERR_BAD_RVA, 106);
    CHECK_OK(RVA(FIX_DATA_RVA, 0x200U, FIX_DATA_RAW + 0x1FFU) == ERR_BAD_RVA, 107);
    CHECK_OK(RVA(UINT32_MAX, 1U, FIX_FILE_SIZE) == ERR_BAD_RVA, 108);
    secs[1].pointer_to_raw_data = UINT32_MAX;
    CHECK_OK(RVA(FIX_DATA_RVA + 1U, 1U, FIX_FILE_SIZE) == ERR_BAD_RVA, 109);
    #undef RVA

    /* Relocations add the distance from the preferred base to the pool address. */
    void *ptr = NULL;
    int calls = 0;
    pe_loaded_image_t loaded;
    CHECK_OK(pe_load_image(test_pe_buf, FIX_FILE_SIZE, &pool, test_resolver, &calls, &loaded) == ERR_OK, 50);
    CHECK_OK(calls == 2, 51);
    const uint64_t mapped = (uint64_t)(uintptr_t)loaded.image_base;
    CHECK_OK(loaded.actual_base == mapped && (mapped & 4095ULL) == 0ULL, 58);
    CHECK_OK(loaded.preferred_base == FIX_PREF_BASE && loaded.section_count == 3U, 57);
    CHECK_OK(loaded.permissions.count == 4U, 113);
    CHECK_OK(loaded.permissions.flags[0] == PE_PERM_READ &&
             loaded.permissions.flags[1] == (PE_PERM_READ | PE_PERM_EXEC) &&
             loaded.permissions.flags[2] == (PE_PERM_READ | PE_PERM_WRITE) &&
             loaded.permissions.flags[3] == PE_PERM_READ, 114);
    CHECK_OK(rd_u64(loaded.image_base + FIX_DATA_RVA + FIX_RELOC_TARGET_OFF) ==
             FIX_RELOC_TARGET_VAL + (mapped - FIX_PREF_BASE), 52);
    CHECK_OK(rd_u64(loaded.image_base + FIX_DATA_RVA + FIX_IAT_OFF) == (uint64_t)(uintptr_t)SENTINEL_EXITPROC, 53);
    CHECK_OK(rd_u64(loaded.image_base + FIX_DATA_RVA + FIX_IAT_OFF + 8U) == (uint64_t)(uintptr_t)SENTINEL_ORD42, 54);

    /* Negative cases: verify error code, *out_image == NULL, and pool rollback */
    mem_pool_reset(&pool);
    CHECK_OK(mem_pool_alloc(&pool, 128U, 16U, &ptr) == ERR_OK, 59);
    const size_t entry_mark = mem_pool_mark(&pool);

    #define EXPECT_FAIL(fn_call, expected_err, fail_id) do { \
        loaded.image_base = test_pe_buf; \
        loaded.image_size = 1U; \
        const int rc_ = (fn_call); \
        CHECK_OK(rc_ == (expected_err), (fail_id)); \
        CHECK_OK(loaded.image_base == NULL && loaded.image_size == 0U, (fail_id) + 1000); \
        CHECK_OK(mem_pool_mark(&pool) == entry_mark, (fail_id) + 2000); \
    } while (0)

    CHECK_OK(pe_load_image(NULL, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_INVALID_ARG, 60);
    CHECK_OK(pe_load_image(test_pe_buf, FIX_FILE_SIZE, &pool, test_resolver, NULL, NULL) == ERR_INVALID_ARG, 61);
    EXPECT_FAIL(pe_load_image(test_pe_buf, 32U, &pool, test_resolver, NULL, &loaded), ERR_TOO_SMALL, 62);

    uint8_t bad[FIX_FILE_SIZE];

    /* Bad DOS magic */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u16(bad, 0x0000U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_DOS_MAGIC, 63);

    /* Bad PE signature */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_LFANEW, 0x1234U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_PE_SIG, 64);

    /* Unsupported machine */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u16(bad + FIX_LFANEW + 4U, 0x014CU);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_UNSUPPORTED_MACHINE, 65);

    /* Not PE32+ */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u16(bad + FIX_LFANEW + 24U, 0x010BU);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_NOT_PE32PLUS, 66);

    /* Invalid FileAlignment (256) */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_LFANEW + 24U + 36U, 256U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_SECTION, 67);

    /* SectionAlignment > MEM_POOL_MAX_ALIGN (8192) */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_LFANEW + 24U + 32U, 8192U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_MISALIGNED, 68);

    /* Entry point == size_of_image */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_LFANEW + 24U + 16U, FIX_SIZE_IMAGE);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 69);

    /* Section VA inside size_of_headers */
    const size_t sec0 = FIX_LFANEW + 24U + 240U;
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + sec0 + 12U, 0x100U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_SECTION, 70);

    /* raw_ptr == 0 with raw_size > 0 */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + sec0 + 20U, 0U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_SECTION, 71);

    /* Overlapping virtual sections */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + sec0 + 40U + 12U, FIX_TEXT_RVA);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_SECTION, 72);

    /* Overlapping raw sections */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + sec0 + 40U + 20U, FIX_TEXT_RAW);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_SECTION, 73);

    /* Reloc block size 0 */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_RELOC_RAW + 4U, 0U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 74);

    /* Reloc block odd size */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_RELOC_RAW + 4U, 9U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 75);

    /* Reloc block size 16 in 12-byte dir */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_RELOC_RAW + 4U, 16U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 76);

    /* Misaligned DIR64 (+4) */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u16(bad + FIX_RELOC_RAW + 8U, (uint16_t)((IMAGE_REL_BASED_DIR64 << 12U) | (FIX_RELOC_TARGET_OFF + 4U)));
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_MISALIGNED, 77);

    /* Unsupported reloc type (1 = HIGH) */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u16(bad + FIX_RELOC_RAW + 8U, (uint16_t)((1U << 12U) | FIX_RELOC_TARGET_OFF));
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_UNSUPPORTED_RELOC_TYPE, 78);

    /* Import desc.name == 0 */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_DATA_RAW + FIX_IMP_DESC_OFF + 12U, 0U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 79);

    /* Malformed ordinal thunk */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u64(bad + FIX_DATA_RAW + FIX_ILT_OFF + 8U, FIX_BAD_ORDINAL);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 80);

    /* Missing import terminator (directory size 20 leaves no room for zero terminator) */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + FIX_LFANEW + 24U + 112U + 8U + 4U, 20U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_MISSING_TERMINATOR, 81);

    /* Unresolved import */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    write_cstr(bad + FIX_DATA_RAW + FIX_IBN_OFF + 2U, "MissingFunc");
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_IMPORT_UNRESOLVED, 82);

    /* e_lfanew out of bounds: at end of file, one byte short of signature + COFF,
     * and the largest encodable value. */
    static const uint32_t bad_lfanew[] = {FIX_FILE_SIZE, FIX_FILE_SIZE - 23U, UINT32_MAX};
    for (size_t i = 0U; i < 3U; ++i) {
        memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
        wr_u32(bad + 0x3CU, bad_lfanew[i]);
        EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_TOO_SMALL, 87);
    }
    /* The last offset that fits is read, and rejected for its contents instead. */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + 0x3CU, FIX_FILE_SIZE - 24U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_PE_SIG, 88);

    /* HIGHLOW: the delta must fit INT32 and the sum 32 bits. The preferred base is
     * chosen so that the pool address is exactly delta away from it. */
    CHECK_OK(pe_load_image(test_pe_buf, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_OK, 110);
    const uint64_t target_base = loaded.actual_base;
    CHECK_OK(mem_pool_rollback(&pool, entry_mark) == ERR_OK, 111);
    static const struct {
        int64_t  delta;
        uint32_t before, after;
        int      expected;
    } highlow[] = {
        {0x10000000LL,              0x10001040U, 0x20001040U, ERR_OK},
        {-0x08000000LL,             0x10001040U, 0x08001040U, ERR_OK},
        {1LL,                       0xFFFFFFFEU, 0xFFFFFFFFU, ERR_OK},
        {1LL,                       0xFFFFFFFFU, 0U,          ERR_DELTA_OVERFLOW},
        {-1LL,                      0x00000001U, 0x00000000U, ERR_OK},
        {-1LL,                      0x00000000U, 0U,          ERR_DELTA_OVERFLOW},
        {(int64_t)INT32_MAX,        0x00000000U, 0x7FFFFFFFU, ERR_OK},
        {(int64_t)INT32_MAX + 1LL,  0x00000000U, 0U,          ERR_DELTA_OVERFLOW},
        {(int64_t)INT32_MIN,        0x80000000U, 0x00000000U, ERR_OK},
        {(int64_t)INT32_MIN - 1LL,  0xFFFFFFFFU, 0U,          ERR_DELTA_OVERFLOW},
    };
    const size_t hl_opt = FIX_LFANEW + 24U;
    for (size_t i = 0U; i < sizeof(highlow) / sizeof(highlow[0]); ++i) {
        memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
        wr_u64(bad + hl_opt + 24U, target_base - (uint64_t)highlow[i].delta);
        wr_u32(bad + hl_opt + 112U + 8U + 0U, 0U); /* no imports */
        wr_u32(bad + FIX_DATA_RAW + FIX_RELOC_TARGET_OFF, highlow[i].before);
        wr_u32(bad + FIX_DATA_RAW + FIX_RELOC_TARGET_OFF + 4U, 0xAABBCCDDU);
        wr_u16(bad + FIX_RELOC_RAW + 8U, (uint16_t)((3U << 12U) | FIX_RELOC_TARGET_OFF));
        if (highlow[i].expected == ERR_OK) {
            CHECK_OK(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_OK, 89);
            CHECK_OK(rd_u64(loaded.image_base + FIX_DATA_RVA + FIX_RELOC_TARGET_OFF) ==
                     (0xAABBCCDD00000000ULL | highlow[i].after), 90);
            CHECK_OK(mem_pool_rollback(&pool, entry_mark) == ERR_OK, 91);
        } else {
            EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_DELTA_OVERFLOW, 92);
        }
    }

    /* A HIGHLOW field must lie wholly inside the image: 0x3FFC fits, 0x3FFD does not. */
    for (uint16_t last = 0xFFCU; last <= 0xFFDU; ++last) {
        memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
        wr_u64(bad + hl_opt + 24U, target_base - 0x1000ULL);
        wr_u32(bad + hl_opt + 112U + 8U + 0U, 0U);
        wr_u32(bad + FIX_RELOC_RAW + 0U, FIX_RELOC_RVA);
        wr_u16(bad + FIX_RELOC_RAW + 8U, (uint16_t)((3U << 12U) | last));
        if (last == 0xFFCU) {
            CHECK_OK(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_OK, 93);
            CHECK_OK(mem_pool_rollback(&pool, entry_mark) == ERR_OK, 94);
        } else {
            EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 95);
        }
    }

    /* A resolver that returns NULL without an error code must not leave a null IAT slot. */
    EXPECT_FAIL(pe_load_image(test_pe_buf, FIX_FILE_SIZE, &pool, null_resolver, NULL, &loaded), ERR_IMPORT_UNRESOLVED, 96);

    /* Section table running past SizeOfHeaders: a fourth entry ends at 0x228. */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u16(bad + FIX_LFANEW + 6U, 4U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_SECTION, 97);

    /* Entry point inside the headers fails; zero means no entry point and loads. */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + hl_opt + 16U, FIX_SIZE_HEADERS - 1U);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_BAD_RVA, 98);
    wr_u32(bad + hl_opt + 16U, 0U);
    CHECK_OK(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_OK, 100);
    CHECK_OK(mem_pool_rollback(&pool, entry_mark) == ERR_OK, 101);

    /* Relocations stripped: fine at the preferred base, where nothing moves, an error
     * anywhere else. */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + hl_opt + 112U + (5U * 8U), 0U);
    bad[FIX_LFANEW + 22U] = (uint8_t)(bad[FIX_LFANEW + 22U] | IMAGE_FILE_RELOCS_STRIPPED);
    EXPECT_FAIL(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded), ERR_MISSING_DIRECTORY, 99);
    wr_u64(bad + hl_opt + 24U, target_base);
    CHECK_OK(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_OK, 102);
    CHECK_OK(mem_pool_rollback(&pool, entry_mark) == ERR_OK, 103);

    /* No relocation table but not stripped: the image has nothing to fix up and moves. The
     * relocation target keeps its preferred-base value. */
    memcpy(bad, test_pe_buf, FIX_FILE_SIZE);
    wr_u32(bad + hl_opt + 112U + (5U * 8U), 0U);
    CHECK_OK(pe_load_image(bad, FIX_FILE_SIZE, &pool, test_resolver, NULL, &loaded) == ERR_OK, 112);
    CHECK_OK(rd_u64(loaded.image_base + FIX_DATA_RVA + FIX_RELOC_TARGET_OFF) == FIX_RELOC_TARGET_VAL, 113);
    CHECK_OK(mem_pool_rollback(&pool, entry_mark) == ERR_OK, 114);

    /* Pool exhaustion rollback */
    mem_pool_t tiny_pool;
    CHECK_OK(mem_pool_init(&tiny_pool, test_pool_storage, 4096U) == ERR_OK, 83);
    CHECK_OK(mem_pool_alloc(&tiny_pool, 64U, 16U, &ptr) == ERR_OK, 84);
    const size_t tiny_mark = mem_pool_mark(&tiny_pool);
    CHECK_OK(pe_load_image(test_pe_buf, FIX_FILE_SIZE, &tiny_pool, test_resolver, NULL, &loaded) == ERR_POOL_EXHAUSTED, 85);
    CHECK_OK(loaded.image_base == NULL && mem_pool_mark(&tiny_pool) == tiny_mark, 86);

    return 0;
}

int compat_self_test(compat_log_fn log_fn) {
    int rc = test_mem_pool_and_scrub(log_fn);
    if (rc != 0) {
        return rc;
    }
    rc = test_rva_and_loader();
    if (rc != 0) {
        return rc;
    }
    if (log_fn != NULL) {
        log_fn("COMPAT_PE_TEST=PASS\n");
    }
    return 0;
}

#ifndef PE_FREESTANDING
static void stdout_log(const char *s) {
    fputs(s, stdout);
}

/* scrub_avx512(NULL, 1, 0) must stop at ud2 and write nothing. */
static int null_scrub_traps(void) {
    const pid_t child = fork();
    if (child == 0) {
        (void)signal(SIGILL, SIG_DFL);
        scrub_avx512(NULL, 1U, 0U);
        _exit(0);
    }
    int status = 0;
    return child > 0 && waitpid(child, &status, 0) == child &&
           WIFSIGNALED(status) && WTERMSIG(status) == SIGILL;
}

int main(void) {
    int rc = compat_self_test(stdout_log);
    if (rc == 0 && !null_scrub_traps()) {
        rc = 35;
    }
    if (rc != 0) {
        fprintf(stderr, "COMPAT_PE_TEST=FAIL code=%d\n", rc);
        return 1;
    }
    return 0;
}
#endif
