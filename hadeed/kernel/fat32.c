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
    fs->total_clusters = total_clusters;
    fs->fat_start_lba = part_lba + rsvd;
    fs->data_start_lba = part_lba + data_off;
    return FAT32_OK;
}

int fat32_mount(
    struct fat32_fs      *fs,
    fat32_read_sector_fn  read_sector,
    void                 *ctx,
    uint64_t              device_sectors
)
{
    uint8_t sec0[FAT32_SECTOR_SIZE];
    if (!fs || !read_sector || device_sectors == 0ULL) return FAT32_ERR_ARG;

    fs->read_sector = read_sector;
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
