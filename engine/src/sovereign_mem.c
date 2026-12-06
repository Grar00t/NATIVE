#include "sovereign_mem.h"

#include <stdint.h>
#include <string.h>

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#define SOVEREIGN_WINDOWS_X64 1
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__) && defined(__x86_64__)
#define SOVEREIGN_LINUX_X64 1
#include <errno.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <unistd.h>
#endif

_Static_assert(_Alignof(control_arena_t) >= 4096, "control alignment");
_Static_assert(_Alignof(data_arena_t) >= 4096, "data alignment");
_Static_assert(offsetof(control_arena_t, buffer) >= 4096,
               "control metadata must precede buffer pages");
_Static_assert(offsetof(data_arena_t, buffer) >= 4096,
               "data metadata must precede buffer pages");
_Static_assert(offsetof(control_arena_t, buffer) % 4096 == 0,
               "control buffer page alignment");
_Static_assert(offsetof(data_arena_t, buffer) % 4096 == 0,
               "data buffer page alignment");
_Static_assert(SOVEREIGN_CONTROL_CAPACITY % 4096 == 0,
               "control buffer owns complete pages");
_Static_assert(SOVEREIGN_DATA_CAPACITY % 4096 == 0,
               "data buffer owns complete pages");

#ifdef SOVEREIGN_MEM_TESTING
static struct {
    size_t page_size;
    size_t protect_calls;
    size_t fail_call;
    unsigned long error;
    int override_page_size;
} test_hooks;

void sovereign_test_reset_hooks(void)
{
    memset(&test_hooks, 0, sizeof test_hooks);
}

void sovereign_test_override_page_size(size_t page_size)
{
    test_hooks.override_page_size = 1;
    test_hooks.page_size = page_size;
}

void sovereign_test_fail_protect_call(size_t one_based_call,
                                      unsigned long platform_error)
{
    test_hooks.fail_call = one_based_call;
    test_hooks.error = platform_error;
}

size_t sovereign_test_protect_call_count(void)
{
    return test_hooks.protect_calls;
}
#endif

static int aligned_object(const void *object, size_t alignment)
{
    return object != NULL && (uintptr_t)object % alignment == 0;
}

static int disjoint_objects(const control_arena_t *control,
                            const data_arena_t *data)
{
    const uintptr_t c = (uintptr_t)control;
    const uintptr_t d = (uintptr_t)data;
    if (c > UINTPTR_MAX - sizeof *control ||
        d > UINTPTR_MAX - sizeof *data) {
        return 0;
    }
    return c + sizeof *control <= d || d + sizeof *data <= c;
}

static sovereign_status page_size(size_t *size, unsigned long *error)
{
    *error = 0;
#ifdef SOVEREIGN_MEM_TESTING
    if (test_hooks.override_page_size) {
        *size = test_hooks.page_size;
        return SOVEREIGN_OK;
    }
#endif
#if defined(SOVEREIGN_WINDOWS_X64)
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    *size = (size_t)info.dwPageSize;
    return SOVEREIGN_OK;
#elif defined(SOVEREIGN_LINUX_X64)
    const int execution_personality = personality(0xFFFFFFFFUL);
    long result;
    if (execution_personality < 0) {
        *error = (unsigned long)errno;
        return SOVEREIGN_PLATFORM_ERROR;
    }
    if ((execution_personality & READ_IMPLIES_EXEC) != 0) {
        return SOVEREIGN_UNSUPPORTED_PLATFORM;
    }
    result = sysconf(_SC_PAGESIZE);
    if (result <= 0) {
        *error = (unsigned long)errno;
        return SOVEREIGN_PLATFORM_ERROR;
    }
    *size = (size_t)result;
    return SOVEREIGN_OK;
#else
    (void)size;
    return SOVEREIGN_UNSUPPORTED_PLATFORM;
#endif
}

static sovereign_status protect_buffer(void *buffer, size_t capacity,
                                        int read_only, unsigned long *error)
{
    *error = 0;
#ifdef SOVEREIGN_MEM_TESTING
    ++test_hooks.protect_calls;
    if (test_hooks.fail_call != 0 &&
        test_hooks.protect_calls == test_hooks.fail_call) {
        *error = test_hooks.error;
        return SOVEREIGN_PROTECTION_FAILED;
    }
#endif
#if defined(SOVEREIGN_WINDOWS_X64)
    DWORD previous_protection;
    const DWORD protection = read_only ? PAGE_READONLY : PAGE_READWRITE;
    if (!VirtualProtect(buffer, capacity, protection, &previous_protection)) {
        *error = (unsigned long)GetLastError();
        return SOVEREIGN_PROTECTION_FAILED;
    }
    return SOVEREIGN_OK;
#elif defined(SOVEREIGN_LINUX_X64)
    const int protection = read_only ? PROT_READ : PROT_READ | PROT_WRITE;
    if (mprotect(buffer, capacity, protection) != 0) {
        *error = (unsigned long)errno;
        return SOVEREIGN_PROTECTION_FAILED;
    }
    return SOVEREIGN_OK;
#else
    (void)buffer;
    (void)capacity;
    (void)read_only;
    return SOVEREIGN_UNSUPPORTED_PLATFORM;
#endif
}

static int valid_offset(size_t offset, size_t capacity)
{
    return offset <= capacity && offset % SOVEREIGN_ALLOCATION_ALIGNMENT == 0;
}

static sovereign_status checked_size(size_t len, size_t offset,
                                      size_t capacity, size_t *rounded)
{
    const size_t mask = SOVEREIGN_ALLOCATION_ALIGNMENT - 1;
    if (!valid_offset(offset, capacity)) {
        return SOVEREIGN_INVALID_STATE;
    }
    if (len > SIZE_MAX - mask) {
        return SOVEREIGN_SIZE_OVERFLOW;
    }
    *rounded = (len + mask) & ~mask;
    if (*rounded > capacity - offset) {
        return SOVEREIGN_CAPACITY_EXCEEDED;
    }
    return SOVEREIGN_OK;
}

sovereign_status sovereign_init(control_arena_t *control, data_arena_t *data)
{
    size_t system_page_size = 0;
    unsigned long error = 0;
    sovereign_status status;
    if (!aligned_object(control, _Alignof(control_arena_t)) ||
        !aligned_object(data, _Alignof(data_arena_t)) ||
        !disjoint_objects(control, data)) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    if (control->state != SOVEREIGN_UNINITIALIZED ||
        data->state != SOVEREIGN_UNINITIALIZED ||
        control->offset != 0 || data->offset != 0 ||
        control->last_platform_error != 0 || data->last_platform_error != 0) {
        return SOVEREIGN_INVALID_STATE;
    }

    /* Once setup begins, failure is terminal for both supplied objects. */
    status = sizeof(void *) == 8 && sizeof(size_t) == 8
                 ? page_size(&system_page_size, &error)
                 : SOVEREIGN_UNSUPPORTED_PLATFORM;
    if (status == SOVEREIGN_OK && system_page_size != SOVEREIGN_PAGE_BYTES) {
        status = SOVEREIGN_UNSUPPORTED_PLATFORM;
    }
    if (status == SOVEREIGN_OK) {
        status = protect_buffer(control->buffer, SOVEREIGN_CONTROL_CAPACITY,
                                0, &error);
    }
    if (status == SOVEREIGN_OK) {
        status = protect_buffer(data->buffer, SOVEREIGN_DATA_CAPACITY, 0, &error);
    }
    control->last_platform_error = error;
    data->last_platform_error = error;
    if (status == SOVEREIGN_OK) {
        control->state = SOVEREIGN_WRITABLE;
        data->state = SOVEREIGN_WRITABLE;
    } else {
        control->state = SOVEREIGN_FAILED;
        data->state = SOVEREIGN_FAILED;
    }
    return status;
}

sovereign_status control_arena_write(control_arena_t *arena,
                                     const void *source, size_t len,
                                     const void **out)
{
    size_t rounded = 0;
    sovereign_status status;
    if (out == NULL) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    *out = NULL;
    if (!aligned_object(arena, _Alignof(control_arena_t)) ||
        (source == NULL && len != 0)) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    if (arena->state != SOVEREIGN_WRITABLE) {
        return SOVEREIGN_INVALID_STATE;
    }
    status = checked_size(len, arena->offset, SOVEREIGN_CONTROL_CAPACITY,
                          &rounded);
    if (status != SOVEREIGN_OK || len == 0) {
        return status;
    }
    memmove(arena->buffer + arena->offset, source, len);
    *out = arena->buffer + arena->offset;
    arena->offset += rounded;
    return SOVEREIGN_OK;
}

sovereign_status control_arena_seal(control_arena_t *arena)
{
    unsigned long error = 0;
    sovereign_status status;
    if (!aligned_object(arena, _Alignof(control_arena_t))) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    if (!valid_offset(arena->offset, SOVEREIGN_CONTROL_CAPACITY)) {
        return SOVEREIGN_INVALID_STATE;
    }
    if (arena->state == SOVEREIGN_SEALED) {
        return SOVEREIGN_OK;
    }
    if (arena->state != SOVEREIGN_WRITABLE) {
        return SOVEREIGN_INVALID_STATE;
    }
    status = protect_buffer(arena->buffer, SOVEREIGN_CONTROL_CAPACITY, 1,
                            &error);
    arena->last_platform_error = error;
    arena->state = status == SOVEREIGN_OK ? SOVEREIGN_SEALED : SOVEREIGN_FAILED;
    return status;
}

sovereign_status data_arena_alloc(data_arena_t *arena, size_t len, void **out)
{
    size_t rounded = 0;
    sovereign_status status;
    if (out == NULL) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    *out = NULL;
    if (!aligned_object(arena, _Alignof(data_arena_t))) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    if (arena->state != SOVEREIGN_WRITABLE) {
        return SOVEREIGN_INVALID_STATE;
    }
    status = checked_size(len, arena->offset, SOVEREIGN_DATA_CAPACITY, &rounded);
    if (status != SOVEREIGN_OK || len == 0) {
        return status;
    }
    *out = arena->buffer + arena->offset;
    arena->offset += rounded;
    return SOVEREIGN_OK;
}

sovereign_status data_arena_reset(data_arena_t *arena)
{
    if (!aligned_object(arena, _Alignof(data_arena_t))) {
        return SOVEREIGN_INVALID_ARGUMENT;
    }
    if (arena->state != SOVEREIGN_WRITABLE ||
        !valid_offset(arena->offset, SOVEREIGN_DATA_CAPACITY)) {
        return SOVEREIGN_INVALID_STATE;
    }
    arena->offset = 0;
    return SOVEREIGN_OK;
}
