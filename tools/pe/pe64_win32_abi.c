#define _POSIX_C_SOURCE 200809L
#include "pe64_win32_abi.h"
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>

#if !defined(__x86_64__)
#error "pe64_win32_abi requires x86_64 host architecture"
#endif

/* ثوابت مقابض الإدخال والإخراج القياسية في Windows */
#define STD_INPUT_HANDLE  ((uint32_t)-10)
#define STD_OUTPUT_HANDLE ((uint32_t)-11)
#define STD_ERROR_HANDLE  ((uint32_t)-12)

#define HOST_HANDLE_STDIN  ((uint64_t)0x1000ULL)
#define HOST_HANDLE_STDOUT ((uint64_t)0x1001ULL)
#define HOST_HANDLE_STDERR ((uint64_t)0x1002ULL)

/* دوال محاكاة kernel32 بنظام استدعاء MS x64 ABI */
__attribute__((ms_abi))
static uint64_t abi_GetStdHandle(uint32_t nStdHandle) {
    if (nStdHandle == STD_INPUT_HANDLE)  return HOST_HANDLE_STDIN;
    if (nStdHandle == STD_OUTPUT_HANDLE) return HOST_HANDLE_STDOUT;
    if (nStdHandle == STD_ERROR_HANDLE)  return HOST_HANDLE_STDERR;
    return (uint64_t)-1LL;
}

__attribute__((ms_abi))
static int32_t abi_WriteFile(
    uint64_t hFile,
    const void *lpBuffer,
    uint32_t nNumberOfBytesToWrite,
    uint32_t *lpNumberOfBytesWritten,
    void *lpOverlapped
) {
    (void)lpOverlapped;
    int fd = -1;
    if (hFile == HOST_HANDLE_STDOUT) fd = STDOUT_FILENO;
    else if (hFile == HOST_HANDLE_STDERR) fd = STDERR_FILENO;
    else return 0;

    if (!lpBuffer && nNumberOfBytesToWrite > 0) return 0;

    ssize_t written = write(fd, lpBuffer, (size_t)nNumberOfBytesToWrite);
    if (written < 0) {
        if (lpNumberOfBytesWritten) *lpNumberOfBytesWritten = 0;
        return 0;
    }
    if (lpNumberOfBytesWritten) {
        *lpNumberOfBytesWritten = (uint32_t)written;
    }
    return 1;
}

__attribute__((ms_abi, noreturn))
static void abi_ExitProcess(uint32_t uExitCode) {
    _exit((int)(uExitCode & 0xFFu));
}

pe64_status_t pe64_prepare_console_runtime(
    pe64_image_t *img,
    pe64_arena_t *arena,
    pe64_runtime_env_t *out_env
) {
    if (!img || !arena || !out_env) return PE64_ERR_NULL_ARG;

    /* تخصيص كتلة 256 بايت لتمثيل TEB + PEB بمحاذاة 64 بايت */
    uint8_t *teb_block = (uint8_t *)pe64_arena_alloc_aligned(arena, 256u, PE64_ALIGN);
    if (!teb_block) return PE64_ERR_ARENA_OOM;
    memset(teb_block, 0, 256u);

    uint8_t *peb_block = teb_block + 128u;
    uint64_t teb_addr = (uint64_t)(uintptr_t)teb_block;
    uint64_t peb_addr = (uint64_t)(uintptr_t)peb_block;

    /* كتابة الحقول القياسية في TEB: [0x30]=Self, [0x60]=PEB */
    memcpy(teb_block + 0x30u, &teb_addr, sizeof(uint64_t));
    memcpy(teb_block + 0x60u, &peb_addr, sizeof(uint64_t));
    /* كتابة ImageBaseAddress في PEB عند الإزاحة 0x10 */
    memcpy(peb_block + 0x10u, &img->image_base, sizeof(uint64_t));

    out_env->self_linear_addr = teb_addr;
    out_env->peb_linear_addr  = peb_addr;
    out_env->last_error       = 0;

    /* تطبيق إعادة التموضع إلى العنوان الفعلي للصورة في الـ Arena */
    pe64_status_t st = pe64_apply_relocations(img, (uint64_t)(uintptr_t)img->mapped_image);
    if (st != PE64_OK) return st;

    /* ربط قائمة دوال Console ABI المسموح بها فقط */
    const pe64_import_binding_t console_binds[] = {
        { "kernel32.dll", "GetStdHandle", (uint64_t)(uintptr_t)&abi_GetStdHandle },
        { "kernel32.dll", "WriteFile",    (uint64_t)(uintptr_t)&abi_WriteFile },
        { "kernel32.dll", "ExitProcess",  (uint64_t)(uintptr_t)&abi_ExitProcess }
    };

    return pe64_bind_imports(img, console_binds, sizeof(console_binds) / sizeof(console_binds[0]));
}

int pe64_execute_entrypoint(const pe64_image_t *img, const pe64_runtime_env_t *env) {
    if (!img || !env || !img->mapped_image) return -1;
    if ((size_t)img->entry_point_rva >= img->mapped_size) return -1;

    /* محاذاة حدود الصفحة (4096 بايت) لتفعيل صلاحية التنفيذ */
    uintptr_t start = (uintptr_t)img->mapped_image & ~(uintptr_t)0xFFFULL;
    uintptr_t end   = ((uintptr_t)img->mapped_image + img->mapped_size + 0xFFFULL) & ~(uintptr_t)0xFFFULL;
    if (mprotect((void *)start, (size_t)(end - start), PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return -2;
    }

    typedef int (__attribute__((ms_abi)) *pe_entry_fn)(void);
    pe_entry_fn entry = (pe_entry_fn)(uintptr_t)(img->mapped_image + img->entry_point_rva);
    return entry();
}
