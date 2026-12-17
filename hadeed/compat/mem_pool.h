#ifndef NATIVE_MEM_POOL_H
#define NATIVE_MEM_POOL_H

#include <stddef.h>
#include <stdint.h>

#define MEM_POOL_MIN_ALIGN ((size_t)1U)
#define MEM_POOL_MAX_ALIGN ((size_t)4096U)

typedef struct {
    uint8_t *base;
    size_t   capacity;
    size_t   offset;
} mem_pool_t;

#ifdef PE_FREESTANDING
/* Freestanding memory primitives (no libc dependency). */
void *memcpy(void *restrict dst, const void *restrict src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int value, size_t n);
#endif

/* Initialize pool over 4096-byte aligned caller-provided storage; performs no allocation. */
int mem_pool_init(mem_pool_t *pool, uint8_t *base, size_t capacity);

/* Allocate size bytes aligned to align, a power of two in 1..4096. On failure *out_ptr is
 * NULL, the pool is unchanged, and the result is ERR_INVALID_ARG, ERR_MISALIGNED or
 * ERR_POOL_EXHAUSTED. */
int mem_pool_alloc(mem_pool_t *pool, size_t size, size_t align, void **out_ptr);

/* The same, with the returned range set to zero. */
int mem_pool_alloc_zero(mem_pool_t *pool, size_t size, size_t align, void **out_ptr);

/* Reset pool offset to zero without scrubbing backing memory. */
void mem_pool_reset(mem_pool_t *pool);

/* Capture and restore pool offset for transactional rollback on loader failure. */
size_t mem_pool_mark(const mem_pool_t *pool);
int mem_pool_rollback(mem_pool_t *pool, size_t mark);

/* AVX-512 non-temporal memory scrub (defined in scrub_avx512.asm). */
int      cpu_has_avx512_f_bw(void);
void     scrub_avx512(void *dst, size_t len, uint8_t value);
void     scrub_avx512_msabi(void *dst, size_t len, uint8_t value) __attribute__((ms_abi));
uint32_t scrub_get_last_path(void);

#endif /* NATIVE_MEM_POOL_H */
