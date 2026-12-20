/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "dma.h"

#include "memory.h"

uint64_t dma_alloc_pages(uint32_t order)
{
    const uint64_t phys = page_alloc(order);
    if (!phys)
        return 0U;
    volatile uint8_t *p = (volatile uint8_t *)(usize)phys;
    for (uint64_t i = 0; i < (HADEED_PAGE_SIZE << order); ++i)
        p[i] = 0U;
    return phys;
}
