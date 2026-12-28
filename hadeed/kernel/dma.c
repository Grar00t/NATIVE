/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "dma.h"

#include "memory.h"

uint64_t dma_alloc_pages_below(uint32_t order, uint64_t limit)
{
    const uint64_t phys = (limit == HADEED_DMA_LIMIT_64BIT)
                              ? page_alloc(order)
                              : page_alloc_below(order, limit);
    if (!phys)
        return 0U;
#ifndef HADEED_HOST_TEST
    volatile uint8_t *p = (volatile uint8_t *)(usize)phys;
    for (uint64_t i = 0; i < (HADEED_PAGE_SIZE << order); ++i)
        p[i] = 0U;
#endif
    return phys;
}

uint64_t dma_alloc_pages(uint32_t order)
{
    return dma_alloc_pages_below(order, HADEED_DMA_LIMIT_64BIT);
}
