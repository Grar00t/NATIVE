#include "mem_pool.h"
#include "err.h"

#ifndef PE_FREESTANDING
#include <string.h>
#endif

#ifdef PE_FREESTANDING
__attribute__((used))
void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    for (size_t i = 0U; i < n; ++i) {
        d[i] = s[i];
    }
    return dst;
}

__attribute__((used))
void *memmove(void *dst, const void *src, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    if ((uintptr_t)d == (uintptr_t)s || n == 0U) {
        return dst;
    }
    if ((uintptr_t)d < (uintptr_t)s) {
        for (size_t i = 0U; i < n; ++i) {
            d[i] = s[i];
        }
    } else {
        for (size_t i = n; i > 0U; --i) {
            d[i - 1U] = s[i - 1U];
        }
    }
    return dst;
}

__attribute__((used))
void *memset(void *dst, int value, size_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t byte_val = (uint8_t)value;
    for (size_t i = 0U; i < n; ++i) {
        d[i] = byte_val;
    }
    return dst;
}
#endif

int mem_pool_init(mem_pool_t *pool, uint8_t *base, size_t capacity) {
    if (pool == NULL) {
        return ERR_INVALID_ARG;
    }
    pool->base = NULL;
    pool->capacity = 0U;
    pool->offset = 0U;
    if (base == NULL || capacity == 0U) {
        return ERR_INVALID_ARG;
    }
    if (((uintptr_t)base & (MEM_POOL_MAX_ALIGN - 1U)) != 0U) {
        return ERR_MISALIGNED;
    }
    pool->base = base;
    pool->capacity = capacity;
    pool->offset = 0U;
    return ERR_OK;
}

int mem_pool_alloc(mem_pool_t *pool, size_t size, size_t align, void **out_ptr) {
    if (out_ptr == NULL) {
        return ERR_INVALID_ARG;
    }
    *out_ptr = NULL;
    if (pool == NULL || pool->base == NULL) {
        return ERR_INVALID_ARG;
    }
    if (align < MEM_POOL_MIN_ALIGN || align > MEM_POOL_MAX_ALIGN || (align & (align - 1U)) != 0U) {
        return ERR_MISALIGNED;
    }

    /* The base is aligned to the largest alignment, so aligning the offset is enough. */
    const size_t mask = align - 1U;
    if (pool->offset > SIZE_MAX - mask) {
        return ERR_POOL_EXHAUSTED;
    }
    const size_t aligned_offset = (pool->offset + mask) & ~mask;
    if (aligned_offset > pool->capacity || size > pool->capacity - aligned_offset) {
        return ERR_POOL_EXHAUSTED;
    }

    pool->offset = aligned_offset + size;
    *out_ptr = pool->base + aligned_offset;
    return ERR_OK;
}

int mem_pool_alloc_zero(mem_pool_t *pool, size_t size, size_t align, void **out_ptr) {
    const int rc = mem_pool_alloc(pool, size, align, out_ptr);
    if (rc == ERR_OK && size > 0U) {
        memset(*out_ptr, 0, size);
    }
    return rc;
}

void mem_pool_reset(mem_pool_t *pool) {
    if (pool != NULL) {
        pool->offset = 0U;
    }
}

size_t mem_pool_mark(const mem_pool_t *pool) {
    return (pool != NULL) ? pool->offset : 0U;
}

int mem_pool_rollback(mem_pool_t *pool, size_t mark) {
    if (pool == NULL || mark > pool->offset) {
        return ERR_INVALID_ARG;
    }
    pool->offset = mark;
    return ERR_OK;
}
