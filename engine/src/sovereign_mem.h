#ifndef SOVEREIGN_MEM_H
#define SOVEREIGN_MEM_H

#include <stddef.h>

#ifdef __cplusplus
#define SOVEREIGN_ALIGNAS(bytes) alignas(bytes)
extern "C" {
#else
#define SOVEREIGN_ALIGNAS(bytes) _Alignas(bytes)
#endif

#define SOVEREIGN_PAGE_BYTES ((size_t)4096)
#define SOVEREIGN_ALLOCATION_ALIGNMENT ((size_t)64)
#define SOVEREIGN_CONTROL_CAPACITY ((size_t)65536)
#define SOVEREIGN_DATA_CAPACITY ((size_t)16777216)

typedef enum sovereign_status {
    SOVEREIGN_OK = 0,
    SOVEREIGN_INVALID_ARGUMENT,
    SOVEREIGN_INVALID_STATE,
    SOVEREIGN_UNSUPPORTED_PLATFORM,
    SOVEREIGN_SIZE_OVERFLOW,
    SOVEREIGN_CAPACITY_EXCEEDED,
    SOVEREIGN_PLATFORM_ERROR,
    SOVEREIGN_PROTECTION_FAILED
} sovereign_status;

typedef enum sovereign_state {
    SOVEREIGN_UNINITIALIZED = 0,
    SOVEREIGN_WRITABLE,
    SOVEREIGN_SEALED,
    SOVEREIGN_FAILED
} sovereign_state;

/*
 * Declare each object at file scope with static storage duration, for example:
 *     static control_arena_t control;
 *     static data_arena_t data;
 * Both entire objects must initially be zero-initialized and must not overlap.
 * Do not put the 16 MiB data object on a thread's stack. Do not copy or move a
 * live object. Metadata is public for layout, but callers must not modify it.
 *
 * The buffer starts on a new 4096-byte page; its length contains whole pages.
 * Metadata and unrelated objects therefore occupy no page protected with the
 * buffer on a supported platform. Initialization rejects other page sizes.
 */
typedef struct control_arena {
    size_t offset;
    unsigned long last_platform_error;
    sovereign_state state;
    unsigned char reserved_metadata[SOVEREIGN_PAGE_BYTES - sizeof(size_t) -
                                    sizeof(unsigned long) -
                                    sizeof(sovereign_state)];
    SOVEREIGN_ALIGNAS(4096) unsigned char buffer[SOVEREIGN_CONTROL_CAPACITY];
} control_arena_t;

typedef struct data_arena {
    size_t offset;
    unsigned long last_platform_error;
    sovereign_state state;
    unsigned char reserved_metadata[SOVEREIGN_PAGE_BYTES - sizeof(size_t) -
                                    sizeof(unsigned long) -
                                    sizeof(sovereign_state)];
    SOVEREIGN_ALIGNAS(4096) unsigned char buffer[SOVEREIGN_DATA_CAPACITY];
} data_arena_t;

/*
 * Ownership/lifetime contract:
 * - One owner performs initialization, allocation, sealing, and reset. The API
 *   is not thread-safe. Publish sealed control bytes with external thread
 *   synchronization before concurrent readers use them.
 * - Control pointers remain readable for the object's lifetime. Successful
 *   sealing is permanent in this API. Only const control pointers are returned.
 * - Reset invalidates all prior data allocations for application use. It is an
 *   O(1) offset rewind and does not scrub bytes. Raw stale pointers are not
 *   detected. Call reset only when no reader or writer uses prior allocations.
 * - Both buffers are declared unsigned char arrays. Returned spans are byte
 *   storage; 64-byte alignment does not create float, struct, or C++ objects.
 *   Access spans as unsigned char, or copy bytes with memcpy/memmove to/from
 *   already-live typed objects when their object representations permit it.
 *   C++ object-representation copies must obey the language's type/lifetime
 *   rules, including the restrictions for non-trivially-copyable types.
 *   Casting a returned span to an arbitrary typed pointer and dereferencing
 *   it is outside this API's contract. No typed construction API is provided.
 * - No heap allocation, mapping allocation, destruction, or unseal occurs.
 *   A failed setup or protection transition requires a fresh object/process;
 *   do not zero, reinitialize, or reuse the failed object.
 * - Page permissions do not defend against hostile code in the same process,
 *   authenticate prompt text, establish LLM instruction priority, or configure
 *   CUDA/VRAM mappings.
 *
 * Non-null output arguments must refer to writable pointer objects outside
 * both arenas. A supplied source must be readable for len bytes when the write
 * is accepted. Source/destination overlap is supported. Invalid memory passed
 * by a caller can fault; this interface cannot validate arbitrary pointers.
 * Failed argument/state/size/capacity checks do not alter arena bytes or offset.
 * Every non-null output argument is cleared before validation. Zero-length
 * operations succeed only in WRITABLE state, return NULL, and consume no space.
 */

/*
 * Supported targets: Windows x64 and Linux x86-64 with 4096-byte OS pages.
 * Linux READ_IMPLIES_EXEC personality is rejected: read permission must not
 * implicitly add executable permission to these buffers.
 */
sovereign_status sovereign_init(control_arena_t *control, data_arena_t *data);
sovereign_status control_arena_write(control_arena_t *arena,
                                     const void *source, size_t len,
                                     const void **out);
/* Idempotent after success. On protection failure, control becomes FAILED. */
sovereign_status control_arena_seal(control_arena_t *arena);
sovereign_status data_arena_alloc(data_arena_t *arena, size_t len, void **out);
sovereign_status data_arena_reset(data_arena_t *arena);

#ifdef SOVEREIGN_MEM_TESTING
/* Test-build-only process-local platform fault injection; not thread-safe. */
void sovereign_test_reset_hooks(void);
void sovereign_test_override_page_size(size_t page_size);
void sovereign_test_fail_protect_call(size_t one_based_call,
                                      unsigned long platform_error);
size_t sovereign_test_protect_call_count(void);
#endif

#ifdef __cplusplus
}
#endif
#undef SOVEREIGN_ALIGNAS

#endif
