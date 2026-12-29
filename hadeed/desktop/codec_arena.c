/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * One arena for one decode at a time: no kernel heap, no fragmentation,
 * and a hard ceiling on what a hostile file can ask for. Blocks are handed out
 * in order; only the newest one can grow in place or be given back. */
#include "codecs.h"

#define ALIGNMENT 16U

/* Not in the kernel's image: that has to stay below the reserved boundary. */
static unsigned char *arena;
static size_t used, newest; /* newest: offset of the last block's header */
static int was_full;

struct header { _Alignas(ALIGNMENT) size_t size; };

void codec_arena_use(void *memory)
{
    arena = memory;
    codec_arena_reset();
}

void codec_arena_reset(void)
{
    used = newest = 0;
    was_full = 0;
}

int codec_arena_was_full(void) { return was_full; }

void *codec_alloc(size_t size)
{
    const size_t need = sizeof(struct header) + ((size + ALIGNMENT - 1U) & ~(size_t)(ALIGNMENT - 1U));
    if (!arena || size > CODEC_ARENA_BYTES || need > CODEC_ARENA_BYTES - used) {
        was_full = 1;
        return NULL;
    }
    struct header *const h = (struct header *)(void *)(arena + used);
    h->size = size;
    newest = used;
    used += need;
    return h + 1;
}

void *codec_realloc(void *ptr, size_t size)
{
    if (!ptr) return codec_alloc(size);
    struct header *const h = (struct header *)ptr - 1;
    const size_t old = h->size;
    if ((unsigned char *)h == arena + newest) {
        used = newest;
        if (codec_alloc(size)) return ptr; /* the same place, the new size */
        (void)codec_alloc(old);
        return NULL;
    }
    unsigned char *const copy = codec_alloc(size);
    if (!copy) return NULL;
    const unsigned char *const from = ptr;
    for (size_t i = 0; i < old && i < size; ++i) copy[i] = from[i];
    return copy;
}

void codec_free(void *ptr)
{
    if (ptr && (unsigned char *)((struct header *)ptr - 1) == arena + newest) used = newest;
}
