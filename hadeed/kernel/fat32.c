#include "fat32.h"

#define FAT32_EOC_MIN       0x0FFFFFF8U
#define FAT32_BAD_CLUSTER   0x0FFFFFF7U
#define FAT32_CLUSTER_MASK  0x0FFFFFFFU
#define FAT32_MIN_CLUSTERS  65525U
#define FAT32_MBR_PART_OFF  446U
#define FAT32_MBR_PART_CNT  4U
#define FAT32_BOOT_SIG_OFF  510U
#define FAT32_BOOT_SIG      0xAA55U

static inline uint16_t rd16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static inline uint32_t rd32_le(const uint8_t *p)
{
    return ((uint32_t)p[0])        |
           ((uint32_t)p[1] << 8U)  |
           ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static int is_pow2_u32(uint32_t v)
{
    return v != 0U && (v & (v - 1U)) == 0U;
}

static char ascii_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int str_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (ascii_upper(*a) != ascii_upper(*b)) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

static uint8_t short_name_checksum(const uint8_t *short11)
{
    uint8_t sum = 0U;
    for (unsigned i = 0U; i < 11U; ++i) {
        sum = (uint8_t)(((sum & 1U) ? 0x80U : 0U) + (sum >> 1U) + short11[i]);
    }
    return sum;
}

static void format_short_name(const uint8_t *short11, char *out)
{
    size_t pos = 0U;
    size_t base_end = 8U;
    while (base_end > 0U && short11[base_end - 1U] == ' ') --base_end;
    for (size_t i = 0U; i < base_end; ++i) {
        const uint8_t ch = (i == 0U && short11[0] == 0x05U) ? 0xE5U : short11[i];
        out[pos++] = (char)ch;
    }
    size_t ext_end = 3U;
    while (ext_end > 0U && short11[8U + ext_end - 1U] == ' ') --ext_end;
    if (ext_end > 0U) {
        out[pos++] = '.';
        for (size_t i = 0U; i < ext_end; ++i) {
            out[pos++] = (char)short11[8U + i];
        }
    }
    out[pos] = '\0';
}

static void lfn_extract_part(const uint8_t *ent, char *slot13)
{
    static const uint8_t offsets[13] = {
        1U, 3U, 5U, 7U, 9U, 14U, 16U, 18U, 20U, 22U, 24U, 28U, 30U
    };
    for (unsigned i = 0U; i < 13U; ++i) {
        const uint16_t u = rd16_le(ent + offsets[i]);
        if (u == 0x0000U || u == 0xFFFFU) {
            slot13[i] = '\0';
        } else if (u < 0x0080U) {
            slot13[i] = (char)u;
        } else {
            slot13[i] = '?';
        }
    }
}

static int validate_bpb(
    const uint8_t   *vbr,
    uint64_t         part_lba,
    uint64_t         part_sectors_limit,
    struct fat32_fs *fs
)
{
    if (rd16_le(vbr + FAT32_BOOT_SIG_OFF) != FAT32_BOOT_SIG) return FAT32_ERR_BAD_FS;
    if (vbr[0] != 0xEBU && vbr[0] != 0xE9U) return FAT32_ERR_BAD_FS;

    const uint16_t bps = rd16_le(vbr + 11U);
    const uint32_t spc = vbr[13U];
    const uint16_t rsvd = rd16_le(vbr + 14U);
    const uint8_t nfats = vbr[16U];
    const uint16_t root_ents = rd16_le(vbr + 17U);
    const uint16_t tot16 = rd16_le(vbr + 19U);
    const uint16_t fatsz16 = rd16_le(vbr + 22U);
    const uint32_t tot32 = rd32_le(vbr + 32U);
    const uint32_t fatsz32 = rd32_le(vbr + 36U);
    const uint32_t root_clus = rd32_le(vbr + 44U);
    const uint32_t fsinfo_sec = rd16_le(vbr + 48U);

    if (bps != FAT32_SECTOR_SIZE) return FAT32_ERR_BAD_FS;
    if (!is_pow2_u32(spc) || spc > 128U) return FAT32_ERR_BAD_FS;
    if (rsvd == 0U || nfats == 0U) return FAT32_ERR_BAD_FS;
    if (root_ents != 0U || tot16 != 0U || fatsz16 != 0U) return FAT32_ERR_BAD_FS;
    if (tot32 == 0U || fatsz32 == 0U) return FAT32_ERR_BAD_FS;
    if ((uint64_t)tot32 > part_sectors_limit) return FAT32_ERR_BAD_FS;

    const uint64_t fat_total = (uint64_t)nfats * (uint64_t)fatsz32;
    const uint64_t data_off = (uint64_t)rsvd + fat_total;
    if (data_off >= (uint64_t)tot32) return FAT32_ERR_BAD_FS;

    const uint64_t data_sectors = (uint64_t)tot32 - data_off;
    const uint64_t clusters64 = data_sectors / (uint64_t)spc;
    if (clusters64 < FAT32_MIN_CLUSTERS || clusters64 > 0x0FFFFFF0ULL) return FAT32_ERR_BAD_FS;

    const uint32_t total_clusters = (uint32_t)clusters64;
    if (root_clus < 2U || (uint64_t)root_clus >= 2ULL + total_clusters) return FAT32_ERR_BAD_FS;

    fs->part_lba = part_lba;
    fs->total_sectors = tot32;
    fs->sectors_per_cluster = spc;
    fs->reserved_sectors = rsvd;
    fs->num_fats = nfats;
    fs->fat_size_sectors = fatsz32;
    fs->root_cluster = root_clus;
    fs->fsinfo_sector = fsinfo_sec;
    fs->total_clusters = total_clusters;
    fs->fat_start_lba = part_lba + rsvd;
    fs->data_start_lba = part_lba + data_off;
    return FAT32_OK;
}

static int fat32_mount_impl(
    struct fat32_fs       *fs,
    fat32_read_sector_fn   read_sector,
    fat32_write_sector_fn  write_sector,
    void                  *ctx,
    uint64_t               device_sectors
)
{
    uint8_t sec0[FAT32_SECTOR_SIZE];
    if (!fs || !read_sector || device_sectors == 0ULL) return FAT32_ERR_ARG;

    fs->read_sector = read_sector;
    fs->write_sector = write_sector;
    fs->fsinfo_sector = 0xFFFFU;
    fs->ctx = ctx;

    if (read_sector(ctx, 0ULL, sec0) != 0) return FAT32_ERR_IO;

    /* Try superfloppy VBR first, then MBR FAT32 partitions (0x0B / 0x0C). */
    if (validate_bpb(sec0, 0ULL, device_sectors, fs) == FAT32_OK) {
        return FAT32_OK;
    }

    if (rd16_le(sec0 + FAT32_BOOT_SIG_OFF) != FAT32_BOOT_SIG) {
        return FAT32_ERR_BAD_FS;
    }

    for (unsigned i = 0U; i < FAT32_MBR_PART_CNT; ++i) {
        const uint8_t *p = sec0 + FAT32_MBR_PART_OFF + (i * 16U);
        const uint8_t ptype = p[4U];
        if (ptype != 0x0BU && ptype != 0x0CU) continue;
        const uint32_t p_lba = rd32_le(p + 8U);
        const uint32_t p_secs = rd32_le(p + 12U);
        if (p_lba == 0U || p_secs == 0U) continue;
        if ((uint64_t)p_lba >= device_sectors || (uint64_t)p_secs > device_sectors - p_lba) continue;
        uint8_t vbr[FAT32_SECTOR_SIZE];
        if (read_sector(ctx, p_lba, vbr) != 0) return FAT32_ERR_IO;
        if (validate_bpb(vbr, p_lba, p_secs, fs) == FAT32_OK) {
            return FAT32_OK;
        }
    }

    return FAT32_ERR_BAD_FS;
}

int fat32_mount_rw(
    struct fat32_fs       *fs,
    fat32_read_sector_fn   read_sector,
    fat32_write_sector_fn  write_sector,
    void                  *ctx,
    uint64_t               device_sectors
)
{
    if (!write_sector) return FAT32_ERR_ARG;
    return fat32_mount_impl(fs, read_sector, write_sector, ctx, device_sectors);
}

int fat32_mount(
    struct fat32_fs      *fs,
    fat32_read_sector_fn  read_sector,
    void                 *ctx,
    uint64_t              device_sectors
)
{
    return fat32_mount_impl(fs, read_sector, NULL, ctx, device_sectors);
}

static int fat32_next_cluster(const struct fat32_fs *fs, uint32_t cluster, uint32_t *next_out)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    if (cluster < 2U || (uint64_t)cluster >= 2ULL + fs->total_clusters) {
        return FAT32_ERR_CORRUPT_FAT;
    }
    const uint64_t byte_off = (uint64_t)cluster * 4ULL;
    const uint64_t fat_sec = byte_off / FAT32_SECTOR_SIZE;
    const size_t sec_off = (size_t)(byte_off % FAT32_SECTOR_SIZE);
    if (fat_sec >= fs->fat_size_sectors) return FAT32_ERR_CORRUPT_FAT;
    if (fs->read_sector(fs->ctx, fs->fat_start_lba + fat_sec, sec) != 0) return FAT32_ERR_IO;

    const uint32_t val = rd32_le(sec + sec_off) & FAT32_CLUSTER_MASK;
    if (val == 0U || val == FAT32_BAD_CLUSTER || val == cluster) return FAT32_ERR_CORRUPT_FAT;
    if (val < FAT32_EOC_MIN && (val < 2U || (uint64_t)val >= 2ULL + fs->total_clusters)) {
        return FAT32_ERR_CORRUPT_FAT;
    }
    *next_out = val;
    return FAT32_OK;
}

static uint64_t cluster_to_lba(const struct fat32_fs *fs, uint32_t cluster)
{
    return fs->data_start_lba + ((uint64_t)(cluster - 2U) * fs->sectors_per_cluster);
}

static int scan_dir_cluster_chain(
    const struct fat32_fs *fs,
    uint32_t               start_cluster,
    fat32_dir_cb           cb,
    void                  *user
)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    char lfn_buf[FAT32_MAX_NAME];
    uint8_t lfn_cksum = 0U;
    uint8_t lfn_expect_seq = 0U;
    int lfn_active = 0;

    uint32_t cluster = start_cluster;
    uint32_t tortoise = start_cluster;
    uint32_t steps = 0U;
    while (cluster < FAT32_EOC_MIN) {
        if (++steps > fs->total_clusters) return FAT32_ERR_CORRUPT_FAT;
        const uint64_t base_lba = cluster_to_lba(fs, cluster);

        for (uint32_t s = 0U; s < fs->sectors_per_cluster; ++s) {
            if (fs->read_sector(fs->ctx, base_lba + s, sec) != 0) return FAT32_ERR_IO;
            for (size_t off = 0U; off < FAT32_SECTOR_SIZE; off += 32U) {
                const uint8_t *ent = sec + off;
                const uint8_t first = ent[0U];
                if (first == 0x00U) return FAT32_OK;
                if (first == 0xE5U) {
                    lfn_active = 0;
                    continue;
                }
                const uint8_t attr = ent[11U];
                if (attr == FAT32_ATTR_LFN) {
                    const uint8_t seq = first & 0x1FU;
                    const uint8_t cksum = ent[13U];
                    if ((first & 0x40U) != 0U) {
                        for (size_t k = 0U; k < sizeof(lfn_buf); ++k) lfn_buf[k] = '\0';
                        if (seq == 0U || seq > 20U) {
                            lfn_active = 0;
                            continue;
                        }
                        lfn_active = 1;
                        lfn_cksum = cksum;
                        lfn_expect_seq = seq;
                    } else if (!lfn_active || seq != lfn_expect_seq || cksum != lfn_cksum) {
                        lfn_active = 0;
                        continue;
                    }
                    char part[13];
                    lfn_extract_part(ent, part);
                    const size_t base = (size_t)(seq - 1U) * 13U;
                    for (size_t k = 0U; k < 13U && base + k < FAT32_MAX_NAME - 1U; ++k) {
                        lfn_buf[base + k] = part[k];
                    }
                    --lfn_expect_seq;
                    continue;
                }

                if ((attr & FAT32_ATTR_VOLUME_ID) != 0U) {
                    lfn_active = 0;
                    continue;
                }

                struct fat32_dirent item;
                if (lfn_active && lfn_expect_seq == 0U &&
                    lfn_cksum == short_name_checksum(ent) && lfn_buf[0] != '\0') {
                    size_t k = 0U;
                    while (k < FAT32_MAX_NAME - 1U && lfn_buf[k] != '\0') {
                        item.name[k] = lfn_buf[k];
                        ++k;
                    }
                    item.name[k] = '\0';
                } else {
                    format_short_name(ent, item.name);
                }
                lfn_active = 0;

                item.attr = attr;
                item.first_cluster = (((uint32_t)rd16_le(ent + 20U)) << 16U) | rd16_le(ent + 26U);
                item.size = rd32_le(ent + 28U);

                if (cb(&item, user) != 0) return FAT32_OK;
            }
        }

        const int rc = fat32_next_cluster(fs, cluster, &cluster);
        if (rc != FAT32_OK) return rc;
        if ((steps & 1U) == 0U) {
            const int trc = fat32_next_cluster(fs, tortoise, &tortoise);
            if (trc != FAT32_OK) return trc;
            if (cluster < FAT32_EOC_MIN && cluster == tortoise) return FAT32_ERR_CORRUPT_FAT;
        }
    }

    return FAT32_OK;
}

struct find_ctx {
    const char          *target;
    struct fat32_dirent *out;
    int                  found;
};

static int find_entry_cb(const struct fat32_dirent *entry, void *user)
{
    struct find_ctx *ctx = (struct find_ctx *)user;
    if (str_ieq(entry->name, ctx->target)) {
        *ctx->out = *entry;
        ctx->found = 1;
        return 1;
    }
    return 0;
}

static const char *skip_drive_and_seps(const char *p)
{
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') {
        p += 2;
    }
    while (*p == '/' || *p == '\\') ++p;
    return p;
}

static int resolve_path(const struct fat32_fs *fs, const char *path, struct fat32_dirent *out)
{
    if (!fs || !fs->read_sector || !path || !out) return FAT32_ERR_ARG;

    const char *p = skip_drive_and_seps(path);
    uint32_t cur_cluster = fs->root_cluster;

    if (*p == '\0') {
        out->name[0] = '\0';
        out->attr = FAT32_ATTR_DIRECTORY;
        out->first_cluster = fs->root_cluster;
        out->size = 0U;
        return FAT32_OK;
    }

    for (;;) {
        char comp[FAT32_MAX_NAME];
        size_t len = 0U;
        while (*p != '\0' && *p != '/' && *p != '\\') {
            if (len >= FAT32_MAX_NAME - 1U) return FAT32_ERR_ARG;
            comp[len++] = *p++;
        }
        comp[len] = '\0';
        while (*p == '/' || *p == '\\') ++p;

        if (len == 0U) return FAT32_ERR_NOT_FOUND;

        struct fat32_dirent found_ent;
        struct find_ctx fctx = { comp, &found_ent, 0 };
        const int rc = scan_dir_cluster_chain(fs, cur_cluster, find_entry_cb, &fctx);
        if (rc != FAT32_OK) return rc;
        if (!fctx.found) return FAT32_ERR_NOT_FOUND;

        if (*p == '\0') {
            *out = found_ent;
            return FAT32_OK;
        }
        if ((found_ent.attr & FAT32_ATTR_DIRECTORY) == 0U) {
            return FAT32_ERR_NOT_DIR;
        }
        cur_cluster = (found_ent.first_cluster == 0U) ? fs->root_cluster : found_ent.first_cluster;
    }
}

int fat32_list_dir(const struct fat32_fs *fs, const char *path, fat32_dir_cb cb, void *user)
{
    if (!fs || !path || !cb) return FAT32_ERR_ARG;
    struct fat32_dirent dir;
    const int rc = resolve_path(fs, path, &dir);
    if (rc != FAT32_OK) return rc;
    if ((dir.attr & FAT32_ATTR_DIRECTORY) == 0U) return FAT32_ERR_NOT_DIR;
    const uint32_t start = (dir.first_cluster == 0U) ? fs->root_cluster : dir.first_cluster;
    return scan_dir_cluster_chain(fs, start, cb, user);
}

int fat32_stat(const struct fat32_fs *fs, const char *path, struct fat32_dirent *out_entry)
{
    return resolve_path(fs, path, out_entry);
}

int fat32_read_file(
    const struct fat32_fs *fs,
    const char            *path,
    uint8_t               *out_buf,
    size_t                 buf_cap,
    size_t                *out_size
)
{
    if (!fs || !path || !out_size) return FAT32_ERR_ARG;
    *out_size = 0U;

    struct fat32_dirent ent;
    const int rc = resolve_path(fs, path, &ent);
    if (rc != FAT32_OK) return rc;
    if ((ent.attr & FAT32_ATTR_DIRECTORY) != 0U) return FAT32_ERR_IS_DIR;

    const size_t total = (size_t)ent.size;
    if (total > buf_cap) return FAT32_ERR_TOO_LARGE;
    if (total > 0U && !out_buf) return FAT32_ERR_ARG;
    if (total == 0U) return FAT32_OK;
    if (ent.first_cluster < 2U) return FAT32_ERR_CORRUPT_FAT;

    uint8_t sec[FAT32_SECTOR_SIZE];
    uint32_t cluster = ent.first_cluster;
    uint32_t tortoise = ent.first_cluster;
    uint32_t steps = 0U;
    size_t copied = 0U;

    while (copied < total) {
        if (cluster >= FAT32_EOC_MIN) return FAT32_ERR_CORRUPT_FAT;
        if (++steps > fs->total_clusters) return FAT32_ERR_CORRUPT_FAT;

        const uint64_t base_lba = cluster_to_lba(fs, cluster);
        for (uint32_t s = 0U; s < fs->sectors_per_cluster && copied < total; ++s) {
            if (fs->read_sector(fs->ctx, base_lba + s, sec) != 0) return FAT32_ERR_IO;
            const size_t rem = total - copied;
            const size_t take = (rem < FAT32_SECTOR_SIZE) ? rem : FAT32_SECTOR_SIZE;
            for (size_t i = 0U; i < take; ++i) {
                out_buf[copied + i] = sec[i];
            }
            copied += take;
        }

        if (copied < total) {
            const int nrc = fat32_next_cluster(fs, cluster, &cluster);
            if (nrc != FAT32_OK) return nrc;
            if ((steps & 1U) == 0U) {
                const int trc = fat32_next_cluster(fs, tortoise, &tortoise);
                if (trc != FAT32_OK) return trc;
                if (cluster < FAT32_EOC_MIN && cluster == tortoise) return FAT32_ERR_CORRUPT_FAT;
            }
        }
    }

    *out_size = total;
    return FAT32_OK;
}

/* ---- Create/write slice 0a: create-only 8.3, RAM disk only ----
 * Write order: data clusters, FAT entries in all copies, FSInfo,
 * directory entry last. Deviation: the parent directory chain is
 * not extended; no free slot returns FAT32_ERR_NO_SPACE. */

#define FAT32_EOC_VALUE   0x0FFFFFFFU
#define FAT32_FIXED_TIME  0U
/* 2026-12-21: ((2026 - 1980) << 9) | (12 << 5) | 21 */
#define FAT32_FIXED_DATE  0x5D95U

static inline void wr16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
}

static inline void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static int read_sector_checked(const struct fat32_fs *fs, uint64_t lba, uint8_t *buf)
{
    if (lba < fs->part_lba || lba - fs->part_lba >= fs->total_sectors) {
        return FAT32_ERR_CORRUPT_FAT;
    }
    if (fs->read_sector(fs->ctx, lba, buf) != 0) return FAT32_ERR_IO;
    return FAT32_OK;
}

static int write_sector_checked(const struct fat32_fs *fs, uint64_t lba, const uint8_t *buf)
{
    if (lba < fs->part_lba || lba - fs->part_lba >= fs->total_sectors) {
        return FAT32_ERR_CORRUPT_FAT;
    }
    if (fs->write_sector(fs->ctx, lba, buf) != 0) return FAT32_ERR_IO;
    return FAT32_OK;
}

static int fat_entry_sector(const struct fat32_fs *fs, uint32_t copy,
                            uint32_t cluster, uint64_t *lba_out, size_t *off_out)
{
    if (copy >= fs->num_fats || cluster < 2U ||
        (uint64_t)cluster >= 2ULL + fs->total_clusters) {
        return FAT32_ERR_CORRUPT_FAT;
    }
    const uint64_t byte_off = (uint64_t)cluster * 4ULL;
    const uint64_t fat_sec = byte_off / FAT32_SECTOR_SIZE;
    if (fat_sec >= fs->fat_size_sectors) return FAT32_ERR_CORRUPT_FAT;
    *lba_out = fs->fat_start_lba + ((uint64_t)copy * fs->fat_size_sectors) + fat_sec;
    *off_out = (size_t)(byte_off % FAT32_SECTOR_SIZE);
    return FAT32_OK;
}

static int fat_entry_read(const struct fat32_fs *fs, uint32_t copy,
                          uint32_t cluster, uint32_t *raw_out)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    uint64_t lba = 0U;
    size_t off = 0U;
    const int rc = fat_entry_sector(fs, copy, cluster, &lba, &off);
    if (rc != FAT32_OK) return rc;
    const int rrc = read_sector_checked(fs, lba, sec);
    if (rrc != FAT32_OK) return rrc;
    *raw_out = rd32_le(sec + off);
    return FAT32_OK;
}

static int fat_entry_write_value(const struct fat32_fs *fs, uint32_t copy,
                                 uint32_t cluster, uint32_t value28)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    uint64_t lba = 0U;
    size_t off = 0U;
    const int rc = fat_entry_sector(fs, copy, cluster, &lba, &off);
    if (rc != FAT32_OK) return rc;
    const int rrc = read_sector_checked(fs, lba, sec);
    if (rrc != FAT32_OK) return rrc;
    const uint32_t raw = rd32_le(sec + off);
    wr32_le(sec + off, (raw & 0xF0000000U) | (value28 & FAT32_CLUSTER_MASK));
    return write_sector_checked(fs, lba, sec);
}

static int fat_find_free_from(const struct fat32_fs *fs, uint32_t start,
                              uint32_t *cluster_out)
{
    if (start < 2U) start = 2U;
    for (uint64_t c = start; c < 2ULL + fs->total_clusters; ++c) {
        uint32_t raw = 0U;
        const int rc = fat_entry_read(fs, 0U, (uint32_t)c, &raw);
        if (rc != FAT32_OK) return rc;
        if ((raw & FAT32_CLUSTER_MASK) == 0U) {
            *cluster_out = (uint32_t)c;
            return FAT32_OK;
        }
    }
    return FAT32_ERR_NO_SPACE;
}

static int fat_count_free(const struct fat32_fs *fs, uint32_t limit,
                          uint32_t *count_out)
{
    uint32_t count = 0U;
    for (uint64_t c = 2ULL; c < 2ULL + fs->total_clusters && count < limit; ++c) {
        uint32_t raw = 0U;
        const int rc = fat_entry_read(fs, 0U, (uint32_t)c, &raw);
        if (rc != FAT32_OK) return rc;
        if ((raw & FAT32_CLUSTER_MASK) == 0U) ++count;
    }
    *count_out = count;
    return FAT32_OK;
}

static int create_name_char_ok(char ch)
{
    return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           ch == '_' || ch == '-';
}

static int short_base_eq(const uint8_t *short11, size_t base_len, const char *word)
{
    size_t word_len = 0U;
    while (word[word_len] != '\0') ++word_len;
    if (word_len != base_len) return 0;
    for (size_t i = 0U; i < base_len; ++i) {
        if (short11[i] != (uint8_t)word[i]) return 0;
    }
    return 1;
}

static int parse_create_name(const char *final, uint8_t short11[11])
{
    size_t len = 0U;
    while (final[len] != '\0') ++len;
    if (len == 0U || len > 12U) return FAT32_ERR_BAD_NAME;

    const char *dot = NULL;
    for (size_t i = 0U; i < len; ++i) {
        if (final[i] == '.') {
            if (dot != NULL) return FAT32_ERR_BAD_NAME;
            dot = final + i;
        }
    }
    const size_t base_len = (dot != NULL) ? (size_t)(dot - final) : len;
    const size_t ext_len = (dot != NULL) ? (len - base_len - 1U) : 0U;
    if (base_len == 0U || base_len > 8U) return FAT32_ERR_BAD_NAME;
    if (dot != NULL && (ext_len == 0U || ext_len > 3U)) return FAT32_ERR_BAD_NAME;

    for (size_t i = 0U; i < 11U; ++i) short11[i] = (uint8_t)' ';
    for (size_t i = 0U; i < base_len; ++i) {
        const char ch = ascii_upper(final[i]);
        if (!create_name_char_ok(ch)) return FAT32_ERR_BAD_NAME;
        short11[i] = (uint8_t)ch;
    }
    for (size_t i = 0U; i < ext_len; ++i) {
        const char ch = ascii_upper(final[base_len + 1U + i]);
        if (!create_name_char_ok(ch)) return FAT32_ERR_BAD_NAME;
        short11[8U + i] = (uint8_t)ch;
    }

    if (short_base_eq(short11, base_len, "CON") ||
        short_base_eq(short11, base_len, "PRN") ||
        short_base_eq(short11, base_len, "AUX") ||
        short_base_eq(short11, base_len, "NUL")) {
        return FAT32_ERR_BAD_NAME;
    }
    if (base_len == 4U && short11[3] >= (uint8_t)'1' && short11[3] <= (uint8_t)'9' &&
        (short_base_eq(short11, 3U, "COM") || short_base_eq(short11, 3U, "LPT"))) {
        return FAT32_ERR_BAD_NAME;
    }
    return FAT32_OK;
}

struct create_slot {
    uint64_t lba;
    size_t   off;
    int      was_zero;
    int      found;
};

static int scan_parent_raw(const struct fat32_fs *fs, uint32_t start_cluster,
                           const uint8_t short11[11], struct create_slot *slot)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    slot->lba = 0U;
    slot->off = 0U;
    slot->was_zero = 0;
    slot->found = 0;

    uint32_t cluster = start_cluster;
    uint32_t tortoise = start_cluster;
    uint32_t steps = 0U;
    while (cluster < FAT32_EOC_MIN) {
        if (++steps > fs->total_clusters) return FAT32_ERR_CORRUPT_FAT;
        const uint64_t base_lba = cluster_to_lba(fs, cluster);
        for (uint32_t s = 0U; s < fs->sectors_per_cluster; ++s) {
            const int rc = read_sector_checked(fs, base_lba + s, sec);
            if (rc != FAT32_OK) return rc;
            for (size_t off = 0U; off < FAT32_SECTOR_SIZE; off += 32U) {
                const uint8_t first = sec[off];
                if (first == 0x00U) {
                    if (!slot->found) {
                        slot->lba = base_lba + s;
                        slot->off = off;
                        slot->was_zero = 1;
                        slot->found = 1;
                    }
                    return FAT32_OK;
                }
                if (first == 0xE5U) {
                    if (!slot->found) {
                        slot->lba = base_lba + s;
                        slot->off = off;
                        slot->was_zero = 0;
                        slot->found = 1;
                    }
                    continue;
                }
                if (sec[off + 11U] == FAT32_ATTR_LFN) continue;
                int same = 1;
                for (size_t k = 0U; k < 11U; ++k) {
                    if (sec[off + k] != short11[k]) same = 0;
                }
                if (same) return FAT32_ERR_EXISTS;
            }
        }
        const int rc = fat32_next_cluster(fs, cluster, &cluster);
        if (rc != FAT32_OK) return rc;
        if ((steps & 1U) == 0U) {
            const int trc = fat32_next_cluster(fs, tortoise, &tortoise);
            if (trc != FAT32_OK) return trc;
            if (cluster < FAT32_EOC_MIN && cluster == tortoise) {
                return FAT32_ERR_CORRUPT_FAT;
            }
        }
    }
    return FAT32_OK;
}

static void rollback_chain(const struct fat32_fs *fs, uint32_t first_cluster,
                           uint32_t needed)
{
    uint32_t cluster = first_cluster;
    for (uint32_t i = 0U; i < needed; ++i) {
        if (cluster < 2U || (uint64_t)cluster >= 2ULL + fs->total_clusters) break;
        uint32_t raw = 0U;
        uint32_t next = 0U;
        if (fat_entry_read(fs, 0U, cluster, &raw) == FAT32_OK) {
            next = raw & FAT32_CLUSTER_MASK;
        }
        for (uint32_t copy = 0U; copy < fs->num_fats; ++copy) {
            (void)fat_entry_write_value(fs, copy, cluster, 0U);
        }
        if (next < 2U || next >= FAT32_EOC_MIN ||
            (uint64_t)next >= 2ULL + fs->total_clusters) {
            break;
        }
        cluster = next;
    }
}

struct fsinfo_state {
    int      valid;
    uint8_t  sec[FAT32_SECTOR_SIZE];
    uint32_t free_count;
    uint32_t next_free;
};

static int fsinfo_read(const struct fat32_fs *fs, struct fsinfo_state *st)
{
    st->valid = 0;
    st->free_count = 0xFFFFFFFFU;
    st->next_free = 0xFFFFFFFFU;
    if (fs->fsinfo_sector == 0xFFFFU ||
        fs->fsinfo_sector >= fs->reserved_sectors) {
        return FAT32_OK;
    }
    const int rc = read_sector_checked(fs, fs->part_lba + fs->fsinfo_sector, st->sec);
    if (rc != FAT32_OK) return rc;
    if (rd32_le(st->sec) != 0x41615252U ||
        rd32_le(st->sec + 484U) != 0x61417272U ||
        rd32_le(st->sec + 508U) != 0xAA550000U) {
        return FAT32_OK;
    }
    st->valid = 1;
    st->free_count = rd32_le(st->sec + 488U);
    st->next_free = rd32_le(st->sec + 492U);
    return FAT32_OK;
}

static int fsinfo_write_updated(const struct fat32_fs *fs,
                                const struct fsinfo_state *st, uint32_t needed)
{
    if (!st->valid || needed == 0U) return FAT32_OK;
    uint8_t sec[FAT32_SECTOR_SIZE];
    for (size_t i = 0U; i < FAT32_SECTOR_SIZE; ++i) sec[i] = st->sec[i];

    if (st->free_count != 0xFFFFFFFFU) {
        const uint32_t updated = (st->free_count >= needed)
            ? (st->free_count - needed) : 0xFFFFFFFFU;
        wr32_le(sec + 488U, updated);
    }
    if (st->next_free != 0xFFFFFFFFU) {
        int advance = 0;
        uint32_t start = 2U;
        if (st->next_free < 2U ||
            (uint64_t)st->next_free >= 2ULL + fs->total_clusters) {
            advance = 1;
        } else {
            uint32_t raw = 0U;
            const int rc = fat_entry_read(fs, 0U, st->next_free, &raw);
            if (rc != FAT32_OK) return rc;
            start = st->next_free;
            if ((raw & FAT32_CLUSTER_MASK) != 0U) advance = 1;
        }
        if (advance) {
            uint32_t next_free = 0U;
            const int rc = fat_find_free_from(fs, start, &next_free);
            if (rc != FAT32_OK && rc != FAT32_ERR_NO_SPACE) return rc;
            wr32_le(sec + 492U, (rc == FAT32_OK) ? next_free : 0xFFFFFFFFU);
        }
    }
    return write_sector_checked(fs, fs->part_lba + fs->fsinfo_sector, sec);
}

static void fsinfo_restore(const struct fat32_fs *fs, const struct fsinfo_state *st)
{
    if (!st->valid) return;
    (void)write_sector_checked(fs, fs->part_lba + fs->fsinfo_sector, st->sec);
}

int fat32_create_file(const struct fat32_fs *fs, const char *path,
                      const uint8_t *data, size_t size)
{
    if (!fs || !fs->read_sector || !path) return FAT32_ERR_ARG;
    if (size > 0U && !data) return FAT32_ERR_ARG;
    if ((uint64_t)size > 0xFFFFFFFFULL) return FAT32_ERR_TOO_LARGE;
    if (!fs->write_sector) return FAT32_ERR_READ_ONLY;
    if (fs->sectors_per_cluster == 0U || fs->num_fats == 0U ||
        fs->fat_size_sectors == 0U || fs->total_clusters == 0U) {
        return FAT32_ERR_BAD_FS;
    }

    const char *p = skip_drive_and_seps(path);
    if (*p == '\0') return FAT32_ERR_BAD_NAME;
    const char *last_sep = NULL;
    for (const char *q = p; *q != '\0'; ++q) {
        if (*q == '/' || *q == '\\') last_sep = q;
    }
    const char *final = (last_sep != NULL) ? (last_sep + 1) : p;
    if (*final == '\0') return FAT32_ERR_BAD_NAME;

    uint8_t short11[11];
    int rc = parse_create_name(final, short11);
    if (rc != FAT32_OK) return rc;

    char parent_buf[512];
    if (last_sep != NULL) {
        const size_t parent_len = (size_t)(final - path);
        if (parent_len >= sizeof(parent_buf)) return FAT32_ERR_ARG;
        for (size_t i = 0U; i < parent_len; ++i) parent_buf[i] = path[i];
        parent_buf[parent_len] = '\0';
    } else {
        parent_buf[0] = '\\';
        parent_buf[1] = '\0';
    }

    struct fat32_dirent parent;
    rc = resolve_path(fs, parent_buf, &parent);
    if (rc != FAT32_OK) return rc;
    if ((parent.attr & FAT32_ATTR_DIRECTORY) == 0U) return FAT32_ERR_NOT_DIR;
    const uint32_t parent_cluster = parent.first_cluster;
    if (parent_cluster < 2U ||
        (uint64_t)parent_cluster >= 2ULL + fs->total_clusters) {
        return FAT32_ERR_CORRUPT_FAT;
    }

    char formatted[13];
    format_short_name(short11, formatted);
    struct fat32_dirent existing;
    struct find_ctx fctx = { formatted, &existing, 0 };
    rc = scan_dir_cluster_chain(fs, parent_cluster, find_entry_cb, &fctx);
    if (rc != FAT32_OK) return rc;
    if (fctx.found) return FAT32_ERR_EXISTS;

    struct create_slot slot;
    rc = scan_parent_raw(fs, parent_cluster, short11, &slot);
    if (rc != FAT32_OK) return rc;
    if (!slot.found) return FAT32_ERR_NO_SPACE;

    const uint64_t cluster_bytes =
        (uint64_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    uint32_t needed = 0U;
    if (size > 0U) {
        const uint64_t need64 = ((uint64_t)size + cluster_bytes - 1ULL) / cluster_bytes;
        if (need64 > fs->total_clusters) return FAT32_ERR_NO_SPACE;
        needed = (uint32_t)need64;
        uint32_t free_count = 0U;
        rc = fat_count_free(fs, needed, &free_count);
        if (rc != FAT32_OK) return rc;
        if (free_count < needed) return FAT32_ERR_NO_SPACE;
    }

    struct fsinfo_state fsinfo;
    rc = fsinfo_read(fs, &fsinfo);
    if (rc != FAT32_OK) return rc;

    /* Data clusters first. Failure here leaves FAT, FSInfo, and the
     * directory untouched; written bytes sit in still-free clusters. */
    uint32_t first_cluster = 0U;
    uint32_t prev = 0U;
    for (uint32_t i = 0U; i < needed; ++i) {
        uint32_t cluster = 0U;
        rc = fat_find_free_from(fs, (prev != 0U) ? (prev + 1U) : 2U, &cluster);
        if (rc != FAT32_OK) return rc;
        if (i == 0U) first_cluster = cluster;
        const uint64_t base_lba = cluster_to_lba(fs, cluster);
        for (uint32_t s = 0U; s < fs->sectors_per_cluster; ++s) {
            uint8_t sec[FAT32_SECTOR_SIZE];
            for (size_t k = 0U; k < FAT32_SECTOR_SIZE; ++k) sec[k] = 0U;
            const uint64_t file_off =
                ((uint64_t)i * cluster_bytes) + ((uint64_t)s * FAT32_SECTOR_SIZE);
            if (file_off < (uint64_t)size) {
                const uint64_t rem = (uint64_t)size - file_off;
                const size_t take = (rem < FAT32_SECTOR_SIZE)
                    ? (size_t)rem : (size_t)FAT32_SECTOR_SIZE;
                for (size_t k = 0U; k < take; ++k) {
                    sec[k] = data[(size_t)file_off + k];
                }
            }
            rc = write_sector_checked(fs, base_lba + s, sec);
            if (rc != FAT32_OK) return rc;
        }
        prev = cluster;
    }

    /* FAT entries, copy 1 in full, then each remaining copy. The
     * allocated set is the ascending free clusters, so copy 1 can be
     * enumerated by first-free-after-previous while it is written,
     * and later copies follow the finished copy 1 chain. */
    for (uint32_t copy = 0U; copy < fs->num_fats; ++copy) {
        uint32_t prev_c = 0U;
        uint32_t next_c = 0U;
        for (uint32_t i = 0U; i < needed; ++i) {
            uint32_t cluster = 0U;
            uint32_t value = 0U;
            if (copy == 0U) {
                rc = fat_find_free_from(fs, (prev_c != 0U) ? (prev_c + 1U) : 2U,
                                        &cluster);
                if (rc != FAT32_OK) {
                    rollback_chain(fs, first_cluster, needed);
                    return rc;
                }
                if (i + 1U < needed) {
                    rc = fat_find_free_from(fs, cluster + 1U, &next_c);
                    if (rc != FAT32_OK) {
                        rollback_chain(fs, first_cluster, needed);
                        return rc;
                    }
                    value = next_c;
                } else {
                    value = FAT32_EOC_VALUE;
                }
            } else {
                cluster = (i == 0U) ? first_cluster : next_c;
                uint32_t raw = 0U;
                rc = fat_entry_read(fs, 0U, cluster, &raw);
                if (rc != FAT32_OK) {
                    rollback_chain(fs, first_cluster, needed);
                    return rc;
                }
                value = raw & FAT32_CLUSTER_MASK;
                next_c = value;
            }
            rc = fat_entry_write_value(fs, copy, cluster, value);
            if (rc != FAT32_OK) {
                rollback_chain(fs, first_cluster, needed);
                return rc;
            }
            prev_c = cluster;
        }
    }

    const int fsinfo_attempted = (fsinfo.valid && needed > 0U);
    rc = fsinfo_write_updated(fs, &fsinfo, needed);
    if (rc != FAT32_OK) {
        if (fsinfo_attempted) fsinfo_restore(fs, &fsinfo);
        rollback_chain(fs, first_cluster, needed);
        return rc;
    }

    /* Directory entry last. */
    uint8_t sec[FAT32_SECTOR_SIZE];
    rc = read_sector_checked(fs, slot.lba, sec);
    if (rc != FAT32_OK) {
        if (fsinfo_attempted) fsinfo_restore(fs, &fsinfo);
        rollback_chain(fs, first_cluster, needed);
        return rc;
    }
    uint8_t *ent = sec + slot.off;
    for (size_t k = 0U; k < 32U; ++k) ent[k] = 0U;
    for (size_t k = 0U; k < 11U; ++k) ent[k] = short11[k];
    ent[11] = (uint8_t)FAT32_ATTR_ARCHIVE;
    ent[12] = 0U;
    ent[13] = 0U;
    wr16_le(ent + 14U, (uint16_t)FAT32_FIXED_TIME);
    wr16_le(ent + 16U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 18U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 20U, (uint16_t)((first_cluster >> 16U) & 0xFFFFU));
    wr16_le(ent + 22U, (uint16_t)FAT32_FIXED_TIME);
    wr16_le(ent + 24U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 26U, (uint16_t)(first_cluster & 0xFFFFU));
    wr32_le(ent + 28U, (uint32_t)size);
    if (slot.was_zero && slot.off + 32U < FAT32_SECTOR_SIZE) {
        sec[slot.off + 32U] = 0x00U;
    }
    rc = write_sector_checked(fs, slot.lba, sec);
    if (rc != FAT32_OK) {
        if (fsinfo_attempted) fsinfo_restore(fs, &fsinfo);
        rollback_chain(fs, first_cluster, needed);
        return rc;
    }
    return FAT32_OK;
}
