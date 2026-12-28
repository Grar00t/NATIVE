/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_DMA_H
#define HADEED_KERNEL_DMA_H

#include <stdint.h>

#define HADEED_DMA_LIMIT_32BIT 0x100000000ULL
#define HADEED_DMA_LIMIT_64BIT (~0ULL)

/*
 * 2^order physically contiguous, zeroed 4 KiB pages for device DMA. The
 * desktop kernel identity maps usable RAM, so the returned physical
 * address is also the pointer. Returns 0 when no block is free.
 */
uint64_t dma_alloc_pages(uint32_t order);

/*
 * Same as dma_alloc_pages(), constrained so the allocated block ends at or
 * below limit (in bytes). Use HADEED_DMA_LIMIT_32BIT for 32-bit-only DMA
 * controllers and HADEED_DMA_LIMIT_64BIT for 64-bit-capable controllers.
 */
uint64_t dma_alloc_pages_below(uint32_t order, uint64_t limit);

#endif /* HADEED_KERNEL_DMA_H */
