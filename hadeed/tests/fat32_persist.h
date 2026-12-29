/* The file the two-boot FAT32 test writes, for the kernel and the host. */
#ifndef HADEED_FAT32_PERSIST_H
#define HADEED_FAT32_PERSIST_H

#include <stddef.h>
#include <stdint.h>

/* Written in three parts. With 512-byte clusters the first ends inside a
 * cluster, the second exactly at the end of one, the third in a later one. */
#define PERSIST_PART1 3000U
#define PERSIST_PART2 3072U
#define PERSIST_BYTES 4700U

static inline uint8_t persist_byte(size_t i)
{
    return (uint8_t)(i * i * 31U + i * 7U + (i >> 8U) * 13U + 5U);
}

static inline uint64_t persist_fnv1a(const uint8_t *data, size_t size)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0U; i < size; ++i) h = (h ^ data[i]) * 0x100000001b3ULL;
    return h;
}

#endif /* HADEED_FAT32_PERSIST_H */
