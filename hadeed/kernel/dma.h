/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_DMA_H
#define HADEED_KERNEL_DMA_H

#include <stdint.h>

/*
 * 2^order physically contiguous, zeroed 4 KiB pages for device DMA. The
 * desktop kernel identity maps usable RAM, so the returned physical
 * address is also the pointer. Returns 0 when no block is free.
 */
uint64_t dma_alloc_pages(uint32_t order);

#endif /* HADEED_KERNEL_DMA_H */
