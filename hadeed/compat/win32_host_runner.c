/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "win32_dispatch.h"
#include "kernel32_extra.h"

#define RUNNER_POOL_BYTES (64U * 1024U * 1024U)
#define RUNNER_FB_W 1024
#define RUNNER_FB_H 768
#define IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT 13U

static uint8_t g_pool_mem[RUNNER_POOL_BYTES] __attribute__((aligned(4096)));

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    int oom;
} buffer_t;

typedef struct {
    buffer_t out;
    buffer_t err;
    buffer_t log;
    char *pe_dir;
    char abort_reason[512];
    uint64_t fb_fill_count;
    uint64_t fb_blit_count;
    uint64_t fb_text_count;
} runner_state_t;

typedef struct {
    uint32_t total;
    uint32_t resolved_func;
    uint32_t resolved_data;
    uint32_t missing;
    uint32_t delay_total;
    uint32_t delay_missing;
    char first_missing[256];
} import_summary_t;

static sigjmp_buf g_jump;
static volatile sig_atomic_t g_jump_armed = 0;
static volatile sig_atomic_t g_fault_sig = 0;
static volatile sig_atomic_t g_fault_code = 0;
static volatile sig_atomic_t g_timeout = 0;
static volatile uintptr_t g_fault_rip = 0;
static volatile uintptr_t g_fault_addr = 0;
static volatile int g_run_rc = 0;
static volatile uint64_t g_guest_exit = 0;
static uint64_t g_host_gs = 0;
static int g_host_gs_saved = 0;

static int buffer_append(buffer_t *b, const char *data, size_t len) {
    if (b->oom) {
        return -1;
    }
    if (b->len + len + 1U > b->cap) {
        size_t cap = b->cap ? b->cap : 4096U;
        while (cap < b->len + len + 1U) {
            if (cap > (SIZE_MAX / 2U)) {
                b->oom = 1;
                return -1;
            }
            cap *= 2U;
        }
        char *next = (char *)realloc(b->data, cap);
        if (next == NULL) {
            b->oom = 1;
            return -1;
        }
        b->data = next;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
    return 0;
}

static int buffer_append_str(buffer_t *b, const char *s) {
    return buffer_append(b, s, strlen(s));
}

static void buffer_free(buffer_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *back = strrchr(path, '\\');
    const char *p = path;
    if (slash != NULL && slash + 1 > p) {
        p = slash + 1;
    }
    if (back != NULL && back + 1 > p) {
        p = back + 1;
    }
    return p;
}

static char *dir_name_dup(const char *path) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        return strdup(".");
    }
    if (slash == path) {
        return strdup("/");
    }
    size_t len = (size_t)(slash - path);
    char *out = (char *)malloc(len + 1U);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, path, len);
    out[len] = '\0';
    return out;
}

static int strieq_local(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return 0;
        }
        ++a;
        ++b;
    }
    return *a == *b;
}

static uint16_t rd16(const uint8_t *p) {
    uint16_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint32_t rd32(const uint8_t *p) {
    uint32_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

static int read_entire_file(const char *path, uint8_t **out, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long end = ftell(f);
    if (end < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    size_t size = (size_t)end;
    uint8_t *buf = (uint8_t *)malloc(size ? size : 1U);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }
    if (size != 0U && fread(buf, 1U, size, f) != size) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = buf;
    *out_size = size;
    return 0;
}

typedef const win32_export_entry_t *(*exports_fn_t)(size_t *out_count);

static const win32_export_entry_t *lookup_export_local(
    const char *dll_name,
    const char *func_name,
    uint64_t ordinal
) {
    static const exports_fn_t fns[] = {
        win32_kernel32_exports,
        win32_kernel32_extra_exports,
        win32_user32_exports,
        win32_user32_text_exports,
        win32_more_exports,
        win32_extra_dlls1_exports,
        win32_shlwapi_exports,
        win32_shell32_exports,
        win32_msvcp60_exports,
        win32_media_net_exports,
        win32_gdi32_exports,
        win32_msvcrt_exports
    };
    for (size_t t = 0; t < sizeof(fns) / sizeof(fns[0]); ++t) {
        size_t count = 0;
        const win32_export_entry_t *tbl = fns[t](&count);
        for (size_t i = 0; i < count; ++i) {
            if (!strieq_local(tbl[i].dll_name, dll_name)) {
                continue;
            }
            if (func_name != NULL) {
                if (strcmp(tbl[i].proc_name, func_name) == 0) {
                    return &tbl[i];
                }
            } else if (tbl[i].ordinal != 0U && (uint64_t)tbl[i].ordinal == ordinal) {
                return &tbl[i];
            }
        }
    }
    return NULL;
}

static int known_data_name(const char *name) {
    static const char *names[] = {
        "__initenv", "_commode", "_fmode", "_iob", "_environ", "__environ",
        "_wenviron", "__wenviron", "__argv", "__argc", "__wargv", "_pgmptr",
        "_wpgmptr", "_daylight", "_timezone", "_tzname", "_osver", "_winver",
        "_winmajor", "_winminor", "__lc_codepage", "__mb_cur_max", "_HUGE",
        "__pioinfo", "_sys_errlist", "_sys_nerr", "_pctype", "_pwctype",
        "__lc_handle", "__lconv_init", "_ctype", "_wctype"
    };
    if (name == NULL) {
        return 0;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(names[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int rva_offset(
    uint32_t rva,
    size_t len,
    uint32_t size_of_headers,
    const image_section_header_t *sections,
    uint16_t section_count,
    size_t file_size,
    size_t *out_offset
) {
    return pe_rva_to_offset(rva, len, size_of_headers, sections, section_count,
                            file_size, out_offset) == ERR_OK ? 0 : -1;
}

static const char *cstr_at_rva(
    const uint8_t *pe,
    size_t pe_size,
    uint32_t rva,
    uint32_t size_of_headers,
    const image_section_header_t *sections,
    uint16_t section_count
) {
    size_t off = 0;
    if (rva_offset(rva, 1U, size_of_headers, sections, section_count, pe_size, &off) != 0) {
        return NULL;
    }
    size_t max = pe_size - off;
    if (max > 1024U) {
        max = 1024U;
    }
    for (size_t i = 0; i < max; ++i) {
        if (pe[off + i] == 0U) {
            return (const char *)(pe + off);
        }
    }
    return NULL;
}

static void record_first_missing(import_summary_t *summary, const char *dll, const char *sym, uint64_t ordinal, int is_ordinal) {
    if (summary->first_missing[0] != '\0') {
        return;
    }
    if (is_ordinal) {
        snprintf(summary->first_missing, sizeof(summary->first_missing),
                 "%s!#%llu", dll, (unsigned long long)ordinal);
    } else {
        snprintf(summary->first_missing, sizeof(summary->first_missing),
                 "%s!%s", dll, sym);
    }
}

static int print_thunk_list(
    const uint8_t *pe,
    size_t pe_size,
    const char *dll_name,
    uint32_t thunk_rva,
    uint32_t iat_rva,
    int is_delay,
    uint32_t size_of_headers,
    const image_section_header_t *sections,
    uint16_t section_count,
    import_summary_t *summary
) {
    for (uint32_t index = 0; index < 65536U; ++index) {
        size_t off = 0;
        uint32_t entry_rva = thunk_rva + index * 8U;
        if (rva_offset(entry_rva, 8U, size_of_headers, sections, section_count,
                       pe_size, &off) != 0) {
            printf("IMPORT_PARSE_ERROR dll=%s thunk_rva=0x%x index=%u\n",
                   dll_name, thunk_rva, index);
            return -1;
        }
        uint64_t val = rd64(pe + off);
        if (val == 0ULL) {
            return 0;
        }
        int is_ordinal = (val & IMAGE_ORDINAL_FLAG64) != 0ULL;
        uint64_t ordinal = is_ordinal ? (val & 0xFFFFULL) : 0ULL;
        const char *sym = NULL;
        uint16_t hint = 0;
        if (!is_ordinal) {
            uint32_t name_rva = (uint32_t)(val & 0x7FFFFFFFULL);
            size_t hint_off = 0;
            if (rva_offset(name_rva, 2U, size_of_headers, sections, section_count,
                           pe_size, &hint_off) != 0) {
                printf("IMPORT_PARSE_ERROR dll=%s name_rva=0x%x\n", dll_name, name_rva);
                return -1;
            }
            hint = rd16(pe + hint_off);
            sym = cstr_at_rva(pe, pe_size, name_rva + 2U, size_of_headers,
                              sections, section_count);
            if (sym == NULL) {
                printf("IMPORT_PARSE_ERROR dll=%s name_rva=0x%x\n", dll_name, name_rva);
                return -1;
            }
        }

        void *data_ptr = (!is_ordinal) ? win32_msvcrt_lookup_data(dll_name, sym) : NULL;
        if (data_ptr == NULL && !is_ordinal) {
            data_ptr = (void *)(uintptr_t)win32_msvcp60_lookup_data(dll_name, sym);
        }
        const win32_export_entry_t *exp = lookup_export_local(dll_name, sym, ordinal);
        const char *status = NULL;
        if (data_ptr != NULL) {
            status = "resolved_data";
            if (!is_delay) {
                summary->resolved_data++;
            }
        } else if (exp != NULL || (!is_ordinal && win32_native_export(dll_name, sym) != NULL)) {
            status = "resolved_func";
            if (!is_delay) {
                summary->resolved_func++;
            }
        } else if (!is_ordinal && known_data_name(sym)) {
            status = "missing_data";
            if (!is_delay) {
                summary->missing++;
                record_first_missing(summary, dll_name, sym, ordinal, is_ordinal);
            } else {
                summary->delay_missing++;
            }
        } else {
            status = "missing";
            if (!is_delay) {
                summary->missing++;
                record_first_missing(summary, dll_name, sym, ordinal, is_ordinal);
            } else {
                summary->delay_missing++;
            }
        }
        if (is_delay) {
            summary->delay_total++;
        } else {
            summary->total++;
        }

        printf("%s status=%s dll=%s sym=",
               is_delay ? "DELAY_IMPORT" : "IMPORT", status, dll_name);
        if (is_ordinal) {
            printf("#%llu", (unsigned long long)ordinal);
        } else {
            printf("%s", sym);
        }
        printf(" hint=%u iat_rva=0x%x", (unsigned)hint,
               iat_rva + index * 8U);
        if (exp != NULL) {
            if (exp != NULL) printf(" provider=%s arg_count=%u", exp->dll_name, (unsigned)exp->arg_count);
            else printf(" provider=native");
        }
        if (data_ptr != NULL) {
            printf(" data_ptr=%p", data_ptr);
        }
        printf("\n");
    }
    printf("IMPORT_PARSE_ERROR dll=%s thunk list too long\n", dll_name);
    return -1;
}

static int print_imports(const uint8_t *pe, size_t pe_size, import_summary_t *summary) {
    memset(summary, 0, sizeof(*summary));
    if (pe_size < 64U || rd16(pe) != IMAGE_DOS_SIGNATURE) {
        printf("PE_PARSE_ERROR reason=bad_dos_magic\n");
        return -1;
    }
    uint32_t lfanew = rd32(pe + 0x3CU);
    if ((size_t)lfanew + 264U > pe_size) {
        printf("PE_PARSE_ERROR reason=nt_headers_out_of_range lfanew=0x%x\n", lfanew);
        return -1;
    }
    const uint8_t *nt = pe + lfanew;
    if (rd32(nt) != IMAGE_NT_SIGNATURE) {
        printf("PE_PARSE_ERROR reason=bad_nt_signature\n");
        return -1;
    }
    uint16_t machine = rd16(nt + 4U);
    uint16_t section_count = rd16(nt + 6U);
    uint16_t opt_size = rd16(nt + 20U);
    const uint8_t *opt = nt + 24U;
    if (machine != IMAGE_FILE_MACHINE_AMD64) {
        printf("PE_PARSE_ERROR reason=unsupported_machine machine=0x%x\n", machine);
        return -1;
    }
    if (opt_size < 240U || rd16(opt) != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        printf("PE_PARSE_ERROR reason=not_pe32plus opt_size=%u magic=0x%x\n",
               (unsigned)opt_size, (unsigned)rd16(opt));
        return -1;
    }
    if (section_count > 96U) {
        printf("PE_PARSE_ERROR reason=too_many_sections count=%u\n", (unsigned)section_count);
        return -1;
    }
    uint32_t entry_rva = rd32(opt + 16U);
    uint64_t preferred_base = rd64(opt + 24U);
    uint32_t size_of_image = rd32(opt + 56U);
    uint32_t size_of_headers = rd32(opt + 60U);
    uint16_t subsystem = rd16(opt + 68U);
    uint32_t num_dirs = rd32(opt + 108U);
    const uint8_t *dirs = opt + 112U;
    printf("PE machine=0x%x subsystem=%u entry_rva=0x%x preferred_base=0x%llx size_of_image=0x%x sections=%u dirs=%u\n",
           (unsigned)machine, (unsigned)subsystem, entry_rva,
           (unsigned long long)preferred_base, size_of_image,
           (unsigned)section_count, num_dirs);

    image_section_header_t *sections = NULL;
    if (section_count != 0U) {
        sections = (image_section_header_t *)calloc(section_count, sizeof(*sections));
        if (sections == NULL) {
            printf("PE_PARSE_ERROR reason=out_of_memory\n");
            return -1;
        }
    }
    size_t section_off = (size_t)lfanew + 24U + opt_size;
    if (section_off + (size_t)section_count * 40U > pe_size) {
        printf("PE_PARSE_ERROR reason=section_headers_out_of_range\n");
        free(sections);
        return -1;
    }
    for (uint16_t i = 0; i < section_count; ++i) {
        pe_decode_section_header(pe + section_off + (size_t)i * 40U, &sections[i]);
    }

    int rc = 0;
    if (num_dirs > IMAGE_DIRECTORY_ENTRY_IMPORT) {
        uint32_t dir_rva = rd32(dirs + IMAGE_DIRECTORY_ENTRY_IMPORT * 8U);
        uint32_t dir_size = rd32(dirs + IMAGE_DIRECTORY_ENTRY_IMPORT * 8U + 4U);
        if (dir_rva != 0U && dir_size != 0U) {
            for (uint32_t index = 0; index < 1024U; ++index) {
                size_t off = 0;
                uint32_t desc_rva = dir_rva + index * 20U;
                if (rva_offset(desc_rva, 20U, size_of_headers, sections,
                               section_count, pe_size, &off) != 0) {
                    printf("IMPORT_PARSE_ERROR descriptor_rva=0x%x\n", desc_rva);
                    rc = -1;
                    break;
                }
                uint32_t oft = rd32(pe + off);
                uint32_t ts = rd32(pe + off + 4U);
                uint32_t fwd = rd32(pe + off + 8U);
                uint32_t name_rva = rd32(pe + off + 12U);
                uint32_t ft = rd32(pe + off + 16U);
                if (oft == 0U && ts == 0U && fwd == 0U && name_rva == 0U && ft == 0U) {
                    break;
                }
                const char *dll = cstr_at_rva(pe, pe_size, name_rva, size_of_headers,
                                              sections, section_count);
                if (dll == NULL) {
                    printf("IMPORT_PARSE_ERROR dll_name_rva=0x%x\n", name_rva);
                    rc = -1;
                    break;
                }
                if (print_thunk_list(pe, pe_size, dll, oft ? oft : ft, ft, 0,
                                     size_of_headers, sections, section_count,
                                     summary) != 0) {
                    rc = -1;
                    break;
                }
            }
        }
    }

    if (rc == 0 && num_dirs > IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT) {
        uint32_t dir_rva = rd32(dirs + IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT * 8U);
        uint32_t dir_size = rd32(dirs + IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT * 8U + 4U);
        if (dir_rva != 0U && dir_size != 0U) {
            for (uint32_t index = 0; index < 1024U; ++index) {
                size_t off = 0;
                uint32_t desc_rva = dir_rva + index * 32U;
                if (rva_offset(desc_rva, 32U, size_of_headers, sections,
                               section_count, pe_size, &off) != 0) {
                    printf("DELAY_IMPORT_PARSE_ERROR descriptor_rva=0x%x\n", desc_rva);
                    rc = -1;
                    break;
                }
                uint32_t attrs = rd32(pe + off);
                uint32_t name_rva = rd32(pe + off + 4U);
                uint32_t module_rva = rd32(pe + off + 8U);
                uint32_t iat_rva = rd32(pe + off + 12U);
                uint32_t int_rva = rd32(pe + off + 16U);
                uint32_t bound_rva = rd32(pe + off + 20U);
                uint32_t unload_rva = rd32(pe + off + 24U);
                uint32_t ts = rd32(pe + off + 28U);
                if (attrs == 0U && name_rva == 0U && module_rva == 0U && iat_rva == 0U &&
                    int_rva == 0U && bound_rva == 0U && unload_rva == 0U && ts == 0U) {
                    break;
                }
                const char *dll = cstr_at_rva(pe, pe_size, name_rva, size_of_headers,
                                              sections, section_count);
                if (dll == NULL) {
                    printf("DELAY_IMPORT_PARSE_ERROR dll_name_rva=0x%x\n", name_rva);
                    rc = -1;
                    break;
                }
                if (print_thunk_list(pe, pe_size, dll, int_rva ? int_rva : iat_rva,
                                     iat_rva, 1, size_of_headers, sections,
                                     section_count, summary) != 0) {
                    rc = -1;
                    break;
                }
            }
        }
    }

    printf("IMPORT_SUMMARY total=%u resolved_func=%u resolved_data=%u missing=%u delay_total=%u delay_missing=%u slot_cap=%u unresolved_cap=%u diag_cap=%u\n",
           summary->total, summary->resolved_func, summary->resolved_data,
           summary->missing, summary->delay_total, summary->delay_missing,
           (unsigned)WIN32_MAX_IMPORT_SLOTS,
           (unsigned)WIN32_MAX_UNRESOLVED_SLOTS,
           (unsigned)WIN32_MAX_IMPORT_DIAG);
    if (summary->resolved_func > WIN32_MAX_IMPORT_SLOTS) {
        printf("IMPORT_PRESSURE resolved_func=%u exceeds slot_cap=%u load_will_fail=1\n",
               summary->resolved_func, (unsigned)WIN32_MAX_IMPORT_SLOTS);
    }
    if (summary->missing > WIN32_MAX_UNRESOLVED_SLOTS) {
        printf("IMPORT_PRESSURE missing=%u exceeds unresolved_cap=%u load_will_fail=1\n",
               summary->missing, (unsigned)WIN32_MAX_UNRESOLVED_SLOTS);
    }
    if (summary->resolved_func + summary->missing > WIN32_MAX_IMPORT_DIAG) {
        printf("IMPORT_PRESSURE diag_needed=%u exceeds diag_cap=%u load_will_fail=1\n",
               summary->resolved_func + summary->missing,
               (unsigned)WIN32_MAX_IMPORT_DIAG);
    }
    free(sections);
    return rc;
}

static void hook_log_text(void *ctx, const char *s) {
    runner_state_t *state = (runner_state_t *)ctx;
    if (s != NULL) {
        buffer_append_str(&state->log, s);
    }
}

static uint64_t hook_tick_ms(void *ctx) {
    struct timespec ts;
    (void)ctx;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static uint64_t hook_unix_ms(void *ctx) {
    struct timespec ts;
    (void)ctx;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void hook_sleep_ms(void *ctx, uint32_t ms) {
    struct timespec req;
    (void)ctx;
    req.tv_sec = (time_t)(ms / 1000U);
    req.tv_nsec = (long)(ms % 1000U) * 1000000L;
    while (nanosleep(&req, &req) != 0 && errno == EINTR) { }
}

static uint32_t hook_console_read(void *ctx, char *buf, size_t cap, size_t *out_len) {
    (void)ctx;
    if (buf == NULL || cap == 0U || out_len == NULL) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    if (fgets(buf, (int)cap, stdin) == NULL) {
        *out_len = 0U;
        return WIN32_ERROR_SUCCESS; /* EOF */
    }
    *out_len = strlen(buf);
    return WIN32_ERROR_SUCCESS;
}

static void hook_console_write(void *ctx, int is_stderr, const char *data, size_t len) {
    runner_state_t *state = (runner_state_t *)ctx;
    buffer_append(is_stderr ? &state->err : &state->out, data, len);
}

static char *convert_win_path(const char *path) {
    const char *p = path;
    if (p[0] != '\0' && p[1] == ':') {
        p += 2;
    }
    while (*p == '\\' || *p == '/') {
        ++p;
    }
    char *out = strdup(p);
    if (out == NULL) {
        return NULL;
    }
    for (size_t i = 0; out[i] != '\0'; ++i) {
        if (out[i] == '\\') {
            out[i] = '/';
        }
    }
    return out;
}

static char *join_path(const char *dir, const char *name) {
    size_t len = strlen(dir) + strlen(name) + 2U;
    char *out = (char *)malloc(len);
    if (out == NULL) {
        return NULL;
    }
    snprintf(out, len, "%s/%s", dir, name);
    return out;
}

static uint32_t try_read_host_file(const char *path, uint8_t *buf, size_t cap, size_t *out_size) {
    struct stat st;
    if (stat(path, &st) != 0) {
        if (errno == EACCES) return 5U;
        if (errno == ENOTDIR) return 3U;
        return 2U;
    }
    if (!S_ISREG(st.st_mode)) {
        return 5U; /* exists but is a directory/device, not a file */
    }
    if ((uint64_t)st.st_size > (uint64_t)cap) {
        return 8U;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return errno == EACCES ? 5U : 2U;
    }
    size_t size = (size_t)st.st_size;
    if (size != 0U && fread(buf, 1U, size, f) != size) {
        fclose(f);
        return 5U;
    }
    fclose(f);
    *out_size = size;
    return 0U;
}

static uint32_t try_stat_host_path(const char *host_path, win32_path_info_t *out) {
    struct stat st;
    if (stat(host_path, &st) != 0) {
        if (errno == EACCES) return WIN32_ERROR_ACCESS_DENIED;
        if (errno == ENOTDIR) return WIN32_ERROR_PATH_NOT_FOUND;
        return WIN32_ERROR_FILE_NOT_FOUND;
    }
    memset(out, 0, sizeof(*out));
    out->attributes = S_ISDIR(st.st_mode) ? WIN32_FILE_ATTRIBUTE_DIRECTORY : WIN32_FILE_ATTRIBUTE_NORMAL;
    out->size = S_ISDIR(st.st_mode) ? 0ULL : (uint64_t)st.st_size;
    const char *bn = base_name(host_path);
    size_t i = 0U;
    for (; bn[i] != '\0' && i + 1U < sizeof(out->name); ++i) {
        out->name[i] = bn[i];
    }
    out->name[i] = '\0';
    return WIN32_ERROR_SUCCESS;
}

static uint32_t hook_path_info(void *ctx, const char *path, win32_path_info_t *out) {
    runner_state_t *state = (runner_state_t *)ctx;
    if (path == NULL || path[0] == '\0' || out == NULL) {
        return WIN32_ERROR_INVALID_PARAMETER;
    }
    char *converted = convert_win_path(path);
    if (converted == NULL) {
        return WIN32_ERROR_NOT_ENOUGH_MEMORY;
    }
    uint32_t rc = WIN32_ERROR_FILE_NOT_FOUND;
    if (converted[0] == '\0') {
        rc = try_stat_host_path(state->pe_dir != NULL ? state->pe_dir : ".", out);
    } else {
        if (state->pe_dir != NULL) {
            char *candidate = join_path(state->pe_dir, converted);
            if (candidate != NULL) {
                rc = try_stat_host_path(candidate, out);
                free(candidate);
            }
        }
        if (rc == WIN32_ERROR_FILE_NOT_FOUND) {
            rc = try_stat_host_path(converted, out);
        }
    }
    free(converted);
    return rc;
}

static uint32_t hook_file_read(void *ctx, const char *path, uint8_t *buf, size_t cap, size_t *out_size) {
    runner_state_t *state = (runner_state_t *)ctx;
    if (path == NULL || buf == NULL || out_size == NULL) {
        return 87U;
    }
    char *converted = convert_win_path(path);
    if (converted == NULL) {
        return 8U;
    }
    uint32_t rc = try_read_host_file(converted, buf, cap, out_size);
    if (rc == 2U && state->pe_dir != NULL) {
        char *candidate = join_path(state->pe_dir, base_name(converted));
        if (candidate != NULL) {
            rc = try_read_host_file(candidate, buf, cap, out_size);
            free(candidate);
        }
    }
    if (rc == 2U && state->pe_dir != NULL) {
        char *candidate = join_path(state->pe_dir, converted);
        if (candidate != NULL) {
            rc = try_read_host_file(candidate, buf, cap, out_size);
            free(candidate);
        }
    }
    free(converted);
    return rc;
}

static void hook_fb_fill_rect(void *ctx, int x, int y, int w, int h, uint32_t abgr) {
    runner_state_t *state = (runner_state_t *)ctx;
    (void)x; (void)y; (void)w; (void)h; (void)abgr;
    state->fb_fill_count++;
}

static void hook_fb_blit_pixels(void *ctx, int dst_x, int dst_y, int w, int h,
                                const uint32_t *src, int src_x, int src_y,
                                int src_stride_px, int src_is_bgra) {
    runner_state_t *state = (runner_state_t *)ctx;
    (void)dst_x; (void)dst_y; (void)w; (void)h; (void)src;
    (void)src_x; (void)src_y; (void)src_stride_px; (void)src_is_bgra;
    state->fb_blit_count++;
}

static int hook_fb_text_out(void *ctx, int x, int y, int clip_x, int clip_y, int clip_w, int clip_h,
                            const char *utf8, uint32_t fg_abgr, uint32_t bg_abgr, int opaque) {
    runner_state_t *state = (runner_state_t *)ctx;
    (void)x; (void)y; (void)clip_x; (void)clip_y; (void)clip_w; (void)clip_h;
    (void)utf8; (void)fg_abgr; (void)bg_abgr; (void)opaque;
    state->fb_text_count++;
    return 0;
}

static int hook_fb_width(void *ctx) {
    (void)ctx;
    return RUNNER_FB_W;
}

static int hook_fb_height(void *ctx) {
    (void)ctx;
    return RUNNER_FB_H;
}

static int hook_poll_input(void *ctx, uint32_t *out_msg, uint64_t *out_wp, int64_t *out_lp) {
    (void)ctx; (void)out_msg; (void)out_wp; (void)out_lp;
    return 0;
}

static void hook_abort_trap(void *ctx, const char *reason) {
    runner_state_t *state = (runner_state_t *)ctx;
    if (reason != NULL) {
        snprintf(state->abort_reason, sizeof(state->abort_reason), "%s", reason);
    }
}

static void fault_handler(int sig, siginfo_t *info, void *uc) {
    if (!g_jump_armed) {
        _exit(128 + sig);
    }
    g_fault_sig = sig;
    g_fault_code = info ? info->si_code : 0;
    g_fault_addr = info ? (uintptr_t)info->si_addr : 0;
    g_timeout = sig == SIGALRM ? 1 : 0;
    if (uc != NULL) {
        ucontext_t *ctx = (ucontext_t *)uc;
        g_fault_rip = (uintptr_t)ctx->uc_mcontext.gregs[REG_RIP];
    } else {
        g_fault_rip = 0;
    }
    siglongjmp(g_jump, 1);
}

static int install_fault_handlers(void) {
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGALRM };
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = fault_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO;
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); ++i) {
        if (sigaction(sigs[i], &sa, NULL) != 0) {
            return -1;
        }
    }
    return 0;
}

static const char *signal_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGBUS: return "SIGBUS";
        case SIGILL: return "SIGILL";
        case SIGFPE: return "SIGFPE";
        case SIGABRT: return "SIGABRT";
        case SIGALRM: return "SIGALRM";
        default: return "UNKNOWN";
    }
}

static void print_capture(const char *name, const buffer_t *b) {
    printf("%s_BEGIN bytes=%zu oom=%d\n", name, b->len, b->oom);
    if (b->len != 0U) {
        fwrite(b->data, 1U, b->len, stdout);
        if (b->data[b->len - 1U] != '\n') {
            printf("\n");
        }
    }
    printf("%s_END\n", name);
}

static void print_last_shim(void) {
    const win32_last_shim_t *last = win32_dispatch_last_shim();
    if (last == NULL || !last->valid) {
        printf("LAST_SHIM none\n");
        return;
    }
    printf("LAST_SHIM dll=%s sym=%s slot=%u calls=%llu\n",
           last->dll_name ? last->dll_name : "(null)",
           last->proc_name ? last->proc_name : "(ordinal)",
           last->slot,
           (unsigned long long)last->call_count);
}

static void print_module_offset(const win32_runtime_t *rt, const char *pe_path, uintptr_t rip) {
    uintptr_t base = (uintptr_t)rt->image.image_base;
    if (base != 0U && rip >= base && rip < base + rt->image.image_size) {
        printf("module=%s offset=0x%llx", base_name(pe_path),
               (unsigned long long)(rip - base));
        return;
    }
    FILE *f = fopen("/proc/self/maps", "r");
    if (f != NULL) {
        char *line = NULL;
        size_t cap = 0;
        ssize_t n = 0;
        while ((n = getline(&line, &cap, f)) >= 0) {
            unsigned long start = 0;
            unsigned long end = 0;
            unsigned long off = 0;
            int consumed = 0;
            if (sscanf(line, "%lx-%lx %*15s %lx %*31s %*31s %n",
                       &start, &end, &off, &consumed) == 3 &&
                rip >= (uintptr_t)start && rip < (uintptr_t)end) {
                char *path = line + consumed;
                while (*path == ' ' || *path == '\t') {
                    ++path;
                }
                path[strcspn(path, "\n")] = '\0';
                printf("module=%s offset=0x%llx",
                       path[0] ? path : "[anon]",
                       (unsigned long long)((rip - (uintptr_t)start) + off));
                free(line);
                fclose(f);
                return;
            }
        }
        free(line);
        fclose(f);
    }
    printf("module=unknown offset=0x%llx", (unsigned long long)rip);
}

static char *build_cmdline(const char *module_name, int argc, char **argv, int first_arg) {
    buffer_t b;
    memset(&b, 0, sizeof(b));
    buffer_append_str(&b, module_name);
    for (int i = first_arg; i < argc; ++i) {
        buffer_append_str(&b, " ");
        int quote = strchr(argv[i], ' ') != NULL || strchr(argv[i], '\t') != NULL ||
                    strchr(argv[i], '"') != NULL || argv[i][0] == '\0';
        if (quote) {
            buffer_append_str(&b, "\"");
        }
        for (size_t j = 0; argv[i][j] != '\0'; ++j) {
            if (argv[i][j] == '"' || argv[i][j] == '\\') {
                buffer_append_str(&b, "\\");
            }
            buffer_append(&b, argv[i] + j, 1U);
        }
        if (quote) {
            buffer_append_str(&b, "\"");
        }
    }
    if (b.oom) {
        buffer_free(&b);
        return NULL;
    }
    if (b.data == NULL) {
        return strdup(module_name);
    }
    return b.data;
}

static void usage(const char *argv0) {
    fprintf(stderr, "usage: %s [--timeout-ms N] PE_PATH [guest args...]\n", argv0);
}

int main(int argc, char **argv) {
    long timeout_ms = 5000L;
    int argi = 1;
    while (argi < argc) {
        if (strcmp(argv[argi], "--timeout-ms") == 0 && argi + 1 < argc) {
            char *end = NULL;
            errno = 0;
            timeout_ms = strtol(argv[argi + 1], &end, 10);
            if (errno != 0 || end == argv[argi + 1] || *end != '\0' || timeout_ms <= 0L) {
                usage(argv[0]);
                return 2;
            }
            argi += 2;
        } else if (strcmp(argv[argi], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            break;
        }
    }
    if (argi >= argc) {
        usage(argv[0]);
        return 2;
    }

    const char *pe_path = argv[argi];
    const char *module_name = base_name(pe_path);
    uint8_t *pe = NULL;
    size_t pe_size = 0;
    if (read_entire_file(pe_path, &pe, &pe_size) != 0) {
        fprintf(stderr, "RUNNER_ERROR cannot_read pe=%s errno=%d\n", pe_path, errno);
        return 2;
    }

    printf("RUNNER pe=%s module=%s bytes=%zu timeout_ms=%ld pool_bytes=%u\n",
           pe_path, module_name, pe_size, timeout_ms, (unsigned)RUNNER_POOL_BYTES);
    fflush(stdout);

    import_summary_t summary;
    if (print_imports(pe, pe_size, &summary) != 0) {
        printf("BLOCKER bad_pe pe=%s\n", pe_path);
        free(pe);
        return 126;
    }
    fflush(stdout);

    runner_state_t state;
    memset(&state, 0, sizeof(state));
    state.pe_dir = dir_name_dup(pe_path);

    win32_platform_hooks_t hooks;
    memset(&hooks, 0, sizeof(hooks));
    hooks.ctx = &state;
    hooks.log_text = hook_log_text;
    hooks.console_write = hook_console_write;
    hooks.console_read = hook_console_read;
    hooks.protect_memory = win32_host_protect_memory;
    hooks.file_read = hook_file_read;
    hooks.path_info = hook_path_info;
    hooks.fb_fill_rect = hook_fb_fill_rect;
    hooks.fb_blit_pixels = hook_fb_blit_pixels;
    hooks.fb_text_out = hook_fb_text_out;
    hooks.fb_width = hook_fb_width;
    hooks.fb_height = hook_fb_height;
    hooks.poll_input = hook_poll_input;
    hooks.abort_trap = hook_abort_trap;
    hooks.tick_ms = hook_tick_ms;
    hooks.unix_ms = hook_unix_ms;
    hooks.sleep_ms = hook_sleep_ms;

    char *cmdline = build_cmdline(module_name, argc, argv, argi + 1);
    if (cmdline == NULL) {
        printf("BLOCKER out_of_memory stage=cmdline\n");
        free(pe);
        free(state.pe_dir);
        return 126;
    }

    mem_pool_t pool;
    win32_runtime_t rt;
    memset(&rt, 0, sizeof(rt));
    int rc = mem_pool_init(&pool, g_pool_mem, sizeof(g_pool_mem));
    if (rc != ERR_OK) {
        printf("BLOCKER pool_init rc=%d\n", rc);
        free(cmdline);
        free(pe);
        free(state.pe_dir);
        return 126;
    }
    rc = win32_runtime_init(&rt, &pool, &hooks, module_name, cmdline, 1);
    if (rc != ERR_OK) {
        printf("BLOCKER runtime_init rc=%d\n", rc);
        free(cmdline);
        free(pe);
        free(state.pe_dir);
        return 126;
    }
    rc = win32_load_pe_image(&rt, pe, pe_size);
    if (rc != ERR_OK) {
        printf("LOAD_FAIL rc=%d resolved_slots=%u unresolved_slots=%u first_missing=%s\n",
               rc, win32_dispatch_resolved_count(),
               win32_dispatch_unresolved_count(),
               summary.first_missing[0] ? summary.first_missing : "none");
        uint32_t diag_total = win32_dispatch_resolved_count() +
                              win32_dispatch_unresolved_count();
        for (uint32_t i = 0; i < diag_total; ++i) {
            const win32_import_diag_t *d = win32_dispatch_get_diag(i);
            if (d != NULL) {
                printf("DIAG resolved=%u dll=%s sym=%s ordinal=%llu iat_rva=0x%x slot=%u\n",
                       (unsigned)d->resolved, d->dll_name,
                       d->is_ordinal ? "(ordinal)" : d->func_name,
                       (unsigned long long)d->ordinal, d->iat_rva, d->slot);
            }
        }
        print_capture("STDOUT", &state.out);
        print_capture("STDERR", &state.err);
        print_capture("LOG", &state.log);
        print_last_shim();
        printf("BLOCKER load_failed rc=%d first_missing=%s resolved_func=%u missing=%u\n",
               rc, summary.first_missing[0] ? summary.first_missing : "none",
               summary.resolved_func, summary.missing);
        free(cmdline);
        free(pe);
        free(state.pe_dir);
        buffer_free(&state.out);
        buffer_free(&state.err);
        buffer_free(&state.log);
        return 126;
    }

    printf("LOAD_OK image_base=%p image_size=%zu entry_rva=0x%x resolved_slots=%u unresolved_slots=%u\n",
           (void *)rt.image.image_base, rt.image.image_size,
           rt.image.entry_point_rva, win32_dispatch_resolved_count(),
           win32_dispatch_unresolved_count());
    fflush(stdout);

    if (install_fault_handlers() != 0) {
        printf("BLOCKER signal_handler_install errno=%d\n", errno);
        free(cmdline);
        free(pe);
        free(state.pe_dir);
        return 126;
    }
    unsigned long prev_gs = 0;
    if (syscall(SYS_arch_prctl, 0x1004, &prev_gs) == 0L) {
        g_host_gs = (uint64_t)prev_gs;
        g_host_gs_saved = 1;
    }

    g_run_rc = 0;
    g_guest_exit = 0;
    g_fault_sig = 0;
    g_timeout = 0;
    g_jump_armed = 1;
    if (sigsetjmp(g_jump, 1) == 0) {
        struct itimerval timer;
        memset(&timer, 0, sizeof(timer));
        timer.it_value.tv_sec = timeout_ms / 1000L;
        timer.it_value.tv_usec = (timeout_ms % 1000L) * 1000L;
        setitimer(ITIMER_REAL, &timer, NULL);
        uint64_t exit_code = 0;
        int run_rc = win32_run_pe_image(&rt, &exit_code);
        struct itimerval off;
        memset(&off, 0, sizeof(off));
        setitimer(ITIMER_REAL, &off, NULL);
        g_run_rc = run_rc;
        g_guest_exit = exit_code;
    } else {
        struct itimerval off;
        memset(&off, 0, sizeof(off));
        setitimer(ITIMER_REAL, &off, NULL);
        if (g_host_gs_saved) {
            win32_restore_gs(g_host_gs);
        }
    }
    g_jump_armed = 0;

    print_capture("STDOUT", &state.out);
    print_capture("STDERR", &state.err);
    print_capture("LOG", &state.log);
    print_last_shim();

    int runner_exit = 0;
    if (g_timeout) {
        printf("RESULT status=timeout timeout_ms=%ld rip=0x%llx ",
               timeout_ms, (unsigned long long)g_fault_rip);
        print_module_offset(&rt, pe_path, (uintptr_t)g_fault_rip);
        printf(" fb_fill=%llu fb_blit=%llu fb_text=%llu\n",
               (unsigned long long)state.fb_fill_count,
               (unsigned long long)state.fb_blit_count,
               (unsigned long long)state.fb_text_count);
        printf("BLOCKER timeout ms=%ld\n", timeout_ms);
        runner_exit = 124;
    } else if (g_fault_sig != 0) {
        printf("RESULT status=fault signal=%s code=%d rip=0x%llx fault_addr=0x%llx ",
               signal_name((int)g_fault_sig), (int)g_fault_code,
               (unsigned long long)g_fault_rip,
               (unsigned long long)g_fault_addr);
        print_module_offset(&rt, pe_path, (uintptr_t)g_fault_rip);
        printf(" fb_fill=%llu fb_blit=%llu fb_text=%llu\n",
               (unsigned long long)state.fb_fill_count,
               (unsigned long long)state.fb_blit_count,
               (unsigned long long)state.fb_text_count);
        printf("BLOCKER fault signal=%s code=%d rip=0x%llx fault_addr=0x%llx\n",
               signal_name((int)g_fault_sig), (int)g_fault_code,
               (unsigned long long)g_fault_rip,
               (unsigned long long)g_fault_addr);
        runner_exit = 128 + (int)g_fault_sig;
    } else if (rt.trapped || g_run_rc == ERR_IMPORT_UNRESOLVED) {
        printf("RESULT status=trap run_rc=%d exit_code=%llu fb_fill=%llu fb_blit=%llu fb_text=%llu\n",
               (int)g_run_rc, (unsigned long long)g_guest_exit,
               (unsigned long long)state.fb_fill_count,
               (unsigned long long)state.fb_blit_count,
               (unsigned long long)state.fb_text_count);
        printf("BLOCKER unresolved_import reason=%s",
               state.abort_reason[0] ? state.abort_reason : "unknown\n");
        if (state.abort_reason[0] == '\0' ||
            state.abort_reason[strlen(state.abort_reason) - 1U] != '\n') {
            printf("\n");
        }
        runner_exit = 127;
    } else if (g_run_rc != ERR_OK) {
        printf("RESULT status=run_error run_rc=%d exit_code=%llu fb_fill=%llu fb_blit=%llu fb_text=%llu\n",
               (int)g_run_rc, (unsigned long long)g_guest_exit,
               (unsigned long long)state.fb_fill_count,
               (unsigned long long)state.fb_blit_count,
               (unsigned long long)state.fb_text_count);
        printf("BLOCKER run_error rc=%d\n", (int)g_run_rc);
        runner_exit = 126;
    } else {
        printf("RESULT status=exited exit_code=%llu fb_fill=%llu fb_blit=%llu fb_text=%llu\n",
               (unsigned long long)g_guest_exit,
               (unsigned long long)state.fb_fill_count,
               (unsigned long long)state.fb_blit_count,
               (unsigned long long)state.fb_text_count);
        printf("BLOCKER none\n");
        runner_exit = (int)(g_guest_exit & 0xFFULL);
    }

    free(cmdline);
    free(pe);
    free(state.pe_dir);
    buffer_free(&state.out);
    buffer_free(&state.err);
    buffer_free(&state.log);
    return runner_exit;
}
