#ifndef HADEED_DISK_H
#define HADEED_DISK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int (*blk_read_fn)(void *ctx, uint64_t lba, uint32_t count, void *buf);
typedef int (*blk_write_fn)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
typedef int (*blk_flush_fn)(void *ctx);
struct blkdev {
    char name[16];
    uint64_t sectors;
    uint32_t sector_size;
    blk_read_fn read;
    blk_write_fn write; /* NULL when the device cannot be written */
    blk_flush_fn flush;
    void *ctx;
};
struct partition {
    struct blkdev *dev;
    uint32_t index;
    uint64_t first_lba, last_lba;
    uint8_t type_guid[16];
    uint8_t mbr_type;
    bool bootable;
    char name[37];
};
uint32_t hadeed_crc32(const void *data, size_t len);
int disk_register(struct blkdev *dev);
int disk_count(void);
struct blkdev *disk_get(int i);
int partition_scan(struct blkdev *dev, struct partition *out, int max);
#endif
