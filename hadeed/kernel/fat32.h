#ifndef HADEED_FAT32_H
#define HADEED_FAT32_H

#include <stddef.h>
#include <stdint.h>

#define FAT32_SECTOR_SIZE 512U
#define FAT32_MAX_NAME    256U

enum fat32_err {
    FAT32_OK = 0,
    FAT32_ERR_ARG,
    FAT32_ERR_IO,
    FAT32_ERR_BAD_FS,
    FAT32_ERR_NOT_FOUND,
    FAT32_ERR_NOT_DIR,
    FAT32_ERR_IS_DIR,
    FAT32_ERR_CORRUPT_FAT,
    FAT32_ERR_TOO_LARGE,
    FAT32_ERR_READ_ONLY,
    FAT32_ERR_EXISTS,
    FAT32_ERR_NO_SPACE,
    FAT32_ERR_BAD_NAME
};

typedef int (*fat32_read_sector_fn)(void *ctx, uint64_t lba, uint8_t *buf512);
typedef int (*fat32_write_sector_fn)(void *ctx, uint64_t lba, const uint8_t *buf512);

struct fat32_fs {
    fat32_read_sector_fn  read_sector;
    fat32_write_sector_fn write_sector;
    void                *ctx;
    uint64_t             part_lba;
    uint64_t             total_sectors;
    uint32_t             sectors_per_cluster;
    uint32_t             reserved_sectors;
    uint32_t             num_fats;
    uint32_t             fat_size_sectors;
    uint32_t             root_cluster;
    uint32_t             fsinfo_sector;
    uint32_t             total_clusters;
    uint64_t             fat_start_lba;
    uint64_t             data_start_lba;
};

struct fat32_dirent {
    char     name[FAT32_MAX_NAME];
    uint8_t  attr;
    uint32_t first_cluster;
    uint32_t size;
};

typedef int (*fat32_dir_cb)(const struct fat32_dirent *entry, void *user);

#define FAT32_ATTR_READ_ONLY 0x01U
#define FAT32_ATTR_HIDDEN    0x02U
#define FAT32_ATTR_SYSTEM    0x04U
#define FAT32_ATTR_VOLUME_ID 0x08U
#define FAT32_ATTR_DIRECTORY 0x10U
#define FAT32_ATTR_ARCHIVE   0x20U
#define FAT32_ATTR_LFN       0x0FU

int fat32_mount(
    struct fat32_fs      *fs,
    fat32_read_sector_fn  read_sector,
    void                 *ctx,
    uint64_t              device_sectors
);

int fat32_mount_rw(
    struct fat32_fs       *fs,
    fat32_read_sector_fn   read_sector,
    fat32_write_sector_fn  write_sector,
    void                  *ctx,
    uint64_t               device_sectors
);

int fat32_list_dir(const struct fat32_fs *fs, const char *path, fat32_dir_cb cb, void *user);
int fat32_stat(const struct fat32_fs *fs, const char *path, struct fat32_dirent *out_entry);
int fat32_read_file(
    const struct fat32_fs *fs,
    const char            *path,
    uint8_t               *out_buf,
    size_t                 buf_cap,
    size_t                *out_size
);

/* Create-only 8.3 file creation. Parent directory must exist and is
 * not extended in this slice. Requires a fat32_mount_rw mount. */
int fat32_create_file(
    const struct fat32_fs *fs,
    const char            *path,
    const uint8_t         *data,
    size_t                 size
);

#endif /* HADEED_FAT32_H */
