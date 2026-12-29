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
    FAT32_ERR_BAD_NAME,
    FAT32_ERR_NOT_EMPTY
};

typedef int (*fat32_read_sector_fn)(void *ctx, uint64_t lba, uint8_t *buf512);
typedef int (*fat32_write_sector_fn)(void *ctx, uint64_t lba, const uint8_t *buf512);
typedef int (*fat32_flush_fn)(void *ctx);

struct fat32_fs {
    fat32_read_sector_fn  read_sector;
    fat32_write_sector_fn write_sector; /* NULL: the volume is read-only */
    fat32_flush_fn       flush;
    void                *ctx;
    uint64_t             part_lba;
    uint64_t             total_sectors;
    uint32_t             sectors_per_cluster;
    uint32_t             reserved_sectors;
    uint32_t             num_fats;
    uint32_t             fat_size_sectors;
    uint32_t             root_cluster;
    uint32_t             fsinfo_sector;
    uint32_t             backup_boot_sector;
    uint32_t             ext_flags;
    uint32_t             active_fat;
    uint32_t             version;
    uint32_t             total_clusters;
    uint64_t             fat_start_lba;
    uint64_t             data_start_lba;
};

/* name is UTF-8: the long name, or the 8.3 name when there is none that fits. */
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

/* Mounts for writing. A volume that can be read but fails a check the write
 * path needs stays mounted with write_sector NULL, and every write returns
 * FAT32_ERR_READ_ONLY. */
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
/* Streaming read of up to max_bytes starting at byte offset. Returns FAT32_OK
 * with *out_read == 0 when offset is at or past EOF. */
int fat32_read_file_at(
    const struct fat32_fs *fs,
    const char            *path,
    uint64_t               offset,
    uint8_t               *out_buf,
    size_t                 max_bytes,
    size_t                *out_read
);

/* The device cache flush, called with the mount's ctx. Set it right after
 * fat32_mount_rw; without one, ordering relies on the device alone. */
static inline void fat32_set_flush(struct fat32_fs *fs, fat32_flush_fn flush)
{
    fs->flush = flush;
}

#define FAT32_WRITE_CREATE 0x01U /* create the file when it is missing */
#define FAT32_WRITE_TRUNC  0x02U /* replace the whole content */
#define FAT32_WRITE_APPEND 0x04U /* write at the end; offset is ignored */
#define FAT32_WRITE_EXCL   0x08U /* fail with FAT32_ERR_EXISTS if it exists */

/* New names are 8.3; lower case ASCII is stored as upper case. The parent
 * directory must exist. Bytes between the old end and offset read as zero.
 * On an error before the final flush the metadata is as it was before. */
int fat32_write_file(
    const struct fat32_fs *fs,
    const char            *path,
    uint64_t               offset,
    const uint8_t         *data,
    size_t                 size,
    unsigned               flags
);

/* fat32_write_file with FAT32_WRITE_CREATE | FAT32_WRITE_EXCL at offset 0. */
int fat32_create_file(
    const struct fat32_fs *fs,
    const char            *path,
    const uint8_t         *data,
    size_t                 size
);

int fat32_mkdir(const struct fat32_fs *fs, const char *path);
int fat32_rmdir(const struct fat32_fs *fs, const char *path);
int fat32_rename(const struct fat32_fs *fs, const char *old_path, const char *new_path);
int fat32_unlink(const struct fat32_fs *fs, const char *path);
int fat32_sync(const struct fat32_fs *fs);

/* The space-padded 11-byte form of an 8.3 name, or FAT32_ERR_BAD_NAME. */
int fat32_make_short_name(const char *name, uint8_t short11[11]);

/* Nonzero when [lba, lba + count) lies inside the partition. */
int fat32_range_ok(uint64_t part_start, uint64_t part_sectors, uint64_t lba, uint64_t count);

#endif /* HADEED_FAT32_H */
