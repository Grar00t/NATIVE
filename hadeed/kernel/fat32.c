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

static void lfn_extract_part(const uint8_t *ent, uint16_t *slot13)
{
    static const uint8_t offsets[13] = {
        1U, 3U, 5U, 7U, 9U, 14U, 16U, 18U, 20U, 22U, 24U, 28U, 30U
    };
    for (unsigned i = 0U; i < 13U; ++i) {
        const uint16_t u = rd16_le(ent + offsets[i]);
        slot13[i] = u == 0xFFFFU ? 0U : u;
    }
}

/* A long name from UTF-16 to UTF-8. 0 when it does not fit, or when half a
 * surrogate pair stands alone: the entry then goes by its 8.3 name, so that no
 * two entries are shown under one name. */
static int lfn_to_utf8(const uint16_t *units, char out[FAT32_MAX_NAME])
{
    size_t n = 0U;
    for (size_t i = 0U; units[i] != 0U; ++i) {
        uint32_t c = units[i];
        if (c >= 0xD800U && c < 0xE000U) {
            const uint32_t low = units[i + 1U];
            if (c >= 0xDC00U || low < 0xDC00U || low >= 0xE000U) return 0;
            c = 0x10000U + ((c - 0xD800U) << 10U) + (low - 0xDC00U);
            ++i;
        }
        const size_t bytes = c < 0x80U ? 1U : c < 0x800U ? 2U : c < 0x10000U ? 3U : 4U;
        if (n + bytes >= FAT32_MAX_NAME) return 0;
        static const uint8_t lead[5] = { 0U, 0x00U, 0xC0U, 0xE0U, 0xF0U };
        out[n] = (char)(lead[bytes] | (c >> (6U * (bytes - 1U))));
        for (size_t k = 1U; k < bytes; ++k) {
            out[n + k] = (char)(0x80U | ((c >> (6U * (bytes - 1U - k))) & 0x3FU));
        }
        n += bytes;
    }
    out[n] = '\0';
    return n > 0U;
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
    const uint32_t ext_flags = rd16_le(vbr + 40U);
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
    fs->backup_boot_sector = rd16_le(vbr + 50U);
    fs->version = rd16_le(vbr + 42U);
    fs->ext_flags = ext_flags;
    /* Bit 7 set: only the FAT in the low four bits is current. */
    fs->active_fat = (ext_flags & 0x80U) != 0U && (ext_flags & 0x0FU) < nfats
        ? (ext_flags & 0x0FU) : 0U;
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
    fs->flush = NULL;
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

/* What the write path needs beyond validate_bpb: one or two FATs, each big
 * enough for every cluster, a valid active FAT and format version 0. */
static int write_allowed(const struct fat32_fs *fs)
{
    if (fs->num_fats > 2U || fs->version != 0U) return 0;
    if ((uint64_t)fs->fat_size_sectors * (FAT32_SECTOR_SIZE / 4U) < 2ULL + fs->total_clusters) return 0;
    if ((fs->ext_flags & 0x80U) != 0U && (fs->ext_flags & 0x0FU) >= fs->num_fats) return 0;
    return fs->part_lba <= UINT64_MAX - fs->total_sectors;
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
    const int rc = fat32_mount_impl(fs, read_sector, write_sector, ctx, device_sectors);
    if (rc == FAT32_OK && !write_allowed(fs)) fs->write_sector = NULL;
    return rc;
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

static int cluster_valid(const struct fat32_fs *fs, uint32_t cluster)
{
    return cluster >= 2U && (uint64_t)cluster < 2ULL + fs->total_clusters;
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
    const uint64_t fat_lba = fs->fat_start_lba + (uint64_t)fs->active_fat * fs->fat_size_sectors;
    if (fs->read_sector(fs->ctx, fat_lba + fat_sec, sec) != 0) return FAT32_ERR_IO;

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

/* What a directory scan leaves for the write path. The cur and lfn fields
 * describe the entry given to the callback; lfn has room for the short entry
 * after the 20 long-name entries. */
#define FAT32_LFN_MAX 20U
struct dir_scan {
    const uint8_t *want_label;  /* raw name to look for among volume labels */
    int            label_found;
    uint64_t       cur_lba;
    uint32_t       cur_off;
    uint8_t        raw[32];
    uint32_t       lfn_count;
    struct { uint64_t lba; uint32_t off; uint8_t first; } lfn[FAT32_LFN_MAX + 1U];
    int            free_found;  /* first deleted slot, else the end marker */
    int            free_was_end;
    uint64_t       free_lba;
    uint32_t       free_off;
    uint32_t       free_cluster;
    uint32_t       free_sector;
};

static void scan_note_free(struct dir_scan *scan, uint64_t lba, size_t off,
                           uint32_t cluster, uint32_t sector, int was_end)
{
    if (!scan || scan->free_found) return;
    scan->free_found = 1;
    scan->free_was_end = was_end;
    scan->free_lba = lba;
    scan->free_off = (uint32_t)off;
    scan->free_cluster = cluster;
    scan->free_sector = sector;
}

static void scan_note_lfn(struct dir_scan *scan, uint64_t lba, size_t off, uint8_t first)
{
    if (!scan || scan->lfn_count >= FAT32_LFN_MAX) return;
    scan->lfn[scan->lfn_count].lba = lba;
    scan->lfn[scan->lfn_count].off = (uint32_t)off;
    scan->lfn[scan->lfn_count].first = first;
    ++scan->lfn_count;
}

static int scan_dir_cluster_chain(
    const struct fat32_fs *fs,
    uint32_t               start_cluster,
    fat32_dir_cb           cb,
    void                  *user,
    struct dir_scan       *scan
)
{
    if (scan) {
        scan->label_found = 0;
        scan->lfn_count = 0U;
        scan->free_found = 0;
        scan->free_was_end = 0;
    }
    uint8_t sec[FAT32_SECTOR_SIZE];
    uint16_t lfn_buf[FAT32_LFN_MAX * 13U + 1U];
    uint8_t lfn_cksum = 0U;
    uint8_t lfn_expect_seq = 0U;
    int lfn_active = 0;

    if (!cluster_valid(fs, start_cluster)) return FAT32_ERR_CORRUPT_FAT;
    uint32_t cluster = start_cluster;
    uint32_t tortoise = start_cluster;
    uint32_t steps = 0U;
    while (cluster < FAT32_EOC_MIN) {
        if (++steps > fs->total_clusters || !cluster_valid(fs, cluster)) return FAT32_ERR_CORRUPT_FAT;
        const uint64_t base_lba = cluster_to_lba(fs, cluster);

        for (uint32_t s = 0U; s < fs->sectors_per_cluster; ++s) {
            if (fs->read_sector(fs->ctx, base_lba + s, sec) != 0) return FAT32_ERR_IO;
            for (size_t off = 0U; off < FAT32_SECTOR_SIZE; off += 32U) {
                const uint8_t *ent = sec + off;
                const uint8_t first = ent[0U];
                if (first == 0x00U) {
                    scan_note_free(scan, base_lba + s, off, cluster, s, 1);
                    return FAT32_OK;
                }
                if (first == 0xE5U) {
                    scan_note_free(scan, base_lba + s, off, cluster, s, 0);
                    lfn_active = 0;
                    continue;
                }
                const uint8_t attr = ent[11U];
                if (attr == FAT32_ATTR_LFN) {
                    const uint8_t seq = first & 0x1FU;
                    const uint8_t cksum = ent[13U];
                    if ((first & 0x40U) != 0U) {
                        for (size_t k = 0U; k < FAT32_LFN_MAX * 13U + 1U; ++k) lfn_buf[k] = 0U;
                        if (seq == 0U || seq > FAT32_LFN_MAX) {
                            lfn_active = 0;
                            continue;
                        }
                        lfn_active = 1;
                        if (scan) scan->lfn_count = 0U;
                        lfn_cksum = cksum;
                        lfn_expect_seq = seq;
                    } else if (!lfn_active || seq != lfn_expect_seq || cksum != lfn_cksum) {
                        lfn_active = 0;
                        continue;
                    }
                    uint16_t part[13];
                    lfn_extract_part(ent, part);
                    const size_t base = (size_t)(seq - 1U) * 13U;
                    for (size_t k = 0U; k < 13U; ++k) lfn_buf[base + k] = part[k];
                    --lfn_expect_seq;
                    scan_note_lfn(scan, base_lba + s, off, first);
                    continue;
                }

                if ((attr & FAT32_ATTR_VOLUME_ID) != 0U) {
                    if (scan && scan->want_label) {
                        int same = 1;
                        for (size_t k = 0U; k < 11U; ++k) {
                            if (ent[k] != scan->want_label[k]) same = 0;
                        }
                        if (same) scan->label_found = 1;
                    }
                    lfn_active = 0;
                    continue;
                }

                struct fat32_dirent item;
                const int has_long = lfn_active && lfn_expect_seq == 0U &&
                                     lfn_cksum == short_name_checksum(ent) && lfn_buf[0] != 0U;
                if (!has_long && scan) scan->lfn_count = 0U;
                if (!has_long || !lfn_to_utf8(lfn_buf, item.name)) format_short_name(ent, item.name);
                lfn_active = 0;
                if (scan) {
                    scan->cur_lba = base_lba + s;
                    scan->cur_off = (uint32_t)off;
                    for (size_t k = 0U; k < 32U; ++k) scan->raw[k] = ent[k];
                }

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

/* One component of a path, and the entry it names by its long or 8.3 name. */
struct target {
    const char          *name;
    int                  name_rc;      /* FAT32_OK when name is a valid 8.3 name */
    uint8_t              short11[11];
    uint32_t             parent;
    int                  found;
    struct fat32_dirent  entry;
    struct dir_scan      scan;
};

static int target_cb(const struct fat32_dirent *entry, void *user)
{
    struct target *t = (struct target *)user;
    int same = str_ieq(entry->name, t->name);
    if (!same && t->name_rc == FAT32_OK) {
        same = 1;
        for (size_t i = 0U; i < 11U; ++i) {
            if (t->scan.raw[i] != t->short11[i]) same = 0;
        }
    }
    if (!same) return 0;
    t->entry = *entry;
    t->found = 1;
    return 1;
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

        struct target t;
        t.name = comp;
        t.name_rc = fat32_make_short_name(comp, t.short11);
        t.found = 0;
        t.scan.want_label = NULL;
        const int rc = scan_dir_cluster_chain(fs, cur_cluster, target_cb, &t, &t.scan);
        if (rc != FAT32_OK) return rc;
        if (!t.found) return FAT32_ERR_NOT_FOUND;

        if (*p == '\0') {
            *out = t.entry;
            return FAT32_OK;
        }
        if ((t.entry.attr & FAT32_ATTR_DIRECTORY) == 0U) {
            return FAT32_ERR_NOT_DIR;
        }
        cur_cluster = (t.entry.first_cluster == 0U) ? fs->root_cluster : t.entry.first_cluster;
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
    return scan_dir_cluster_chain(fs, start, cb, user, NULL);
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
        if (++steps > fs->total_clusters || !cluster_valid(fs, cluster)) return FAT32_ERR_CORRUPT_FAT;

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

int fat32_read_file_at(
    const struct fat32_fs *fs,
    const char            *path,
    uint64_t               offset,
    uint8_t               *out_buf,
    size_t                 max_bytes,
    size_t                *out_read
)
{
    if (!fs || !path || !out_read) return FAT32_ERR_ARG;
    *out_read = 0U;

    struct fat32_dirent ent;
    const int rc = resolve_path(fs, path, &ent);
    if (rc != FAT32_OK) return rc;
    if ((ent.attr & FAT32_ATTR_DIRECTORY) != 0U) return FAT32_ERR_IS_DIR;

    const uint64_t total = (uint64_t)ent.size;
    if (offset >= total || max_bytes == 0U) return FAT32_OK;
    if (!out_buf) return FAT32_ERR_ARG;
    if (ent.first_cluster < 2U) return FAT32_ERR_CORRUPT_FAT;

    const uint64_t avail = total - offset;
    const size_t want = (avail < (uint64_t)max_bytes) ? (size_t)avail : max_bytes;
    const uint64_t cluster_bytes = (uint64_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    const uint64_t skip_clusters = offset / cluster_bytes;
    uint64_t in_cluster_off = offset % cluster_bytes;

    uint32_t cluster = ent.first_cluster;
    uint32_t tortoise = ent.first_cluster;
    uint32_t steps = 0U;

    for (uint64_t skip = 0ULL; skip < skip_clusters; ++skip) {
        if (cluster >= FAT32_EOC_MIN) return FAT32_ERR_CORRUPT_FAT;
        if (++steps > fs->total_clusters || !cluster_valid(fs, cluster)) return FAT32_ERR_CORRUPT_FAT;
        const int nrc = fat32_next_cluster(fs, cluster, &cluster);
        if (nrc != FAT32_OK) return nrc;
        if ((steps & 1U) == 0U) {
            const int trc = fat32_next_cluster(fs, tortoise, &tortoise);
            if (trc != FAT32_OK) return trc;
            if (cluster < FAT32_EOC_MIN && cluster == tortoise) return FAT32_ERR_CORRUPT_FAT;
        }
    }

    uint8_t sec[FAT32_SECTOR_SIZE];
    size_t copied = 0U;
    while (copied < want) {
        if (cluster >= FAT32_EOC_MIN) return FAT32_ERR_CORRUPT_FAT;
        if (++steps > fs->total_clusters || !cluster_valid(fs, cluster)) return FAT32_ERR_CORRUPT_FAT;

        const uint64_t base_lba = cluster_to_lba(fs, cluster);
        uint32_t s = (uint32_t)(in_cluster_off / FAT32_SECTOR_SIZE);
        size_t sec_off = (size_t)(in_cluster_off % FAT32_SECTOR_SIZE);
        in_cluster_off = 0ULL;

        for (; s < fs->sectors_per_cluster && copied < want; ++s) {
            if (fs->read_sector(fs->ctx, base_lba + s, sec) != 0) return FAT32_ERR_IO;
            const size_t sec_avail = FAT32_SECTOR_SIZE - sec_off;
            const size_t rem = want - copied;
            const size_t take = (rem < sec_avail) ? rem : sec_avail;
            for (size_t i = 0U; i < take; ++i) {
                out_buf[copied + i] = sec[sec_off + i];
            }
            copied += take;
            sec_off = 0U;
        }

        if (copied < want) {
            const int nrc = fat32_next_cluster(fs, cluster, &cluster);
            if (nrc != FAT32_OK) return nrc;
            if ((steps & 1U) == 0U) {
                const int trc = fat32_next_cluster(fs, tortoise, &tortoise);
                if (trc != FAT32_OK) return trc;
                if (cluster < FAT32_EOC_MIN && cluster == tortoise) return FAT32_ERR_CORRUPT_FAT;
            }
        }
    }

    *out_read = copied;
    return FAT32_OK;
}

/* ---- Write path ----
 * Order on disk: payload and zeroed clusters, FAT entries, device flush,
 * directory entry, FSInfo, device flush. Until the directory entry is
 * written a crash can only leave unreferenced clusters. Replacing a file
 * writes a new chain, switches the directory entry to it, then frees the
 * old chain, so it needs free space for the new content.
 * Names: 8.3 only. Lower case ASCII is stored as upper case. */

#define FAT32_EOC_VALUE   0x0FFFFFFFU
#define FAT32_NO_FSINFO   0xFFFFU
#define FAT32_UNKNOWN     0xFFFFFFFFU
#define FAT32_DIR_BYTES   (65536U * 32U)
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

static void bytes_zero(uint8_t *p, size_t n)
{
    for (size_t i = 0U; i < n; ++i) p[i] = 0U;
}

static void bytes_copy(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0U; i < n; ++i) dst[i] = src[i];
}

int fat32_range_ok(uint64_t part_start, uint64_t part_sectors, uint64_t lba, uint64_t count)
{
    if (part_sectors == 0ULL || part_start > UINT64_MAX - part_sectors) return 0;
    const uint64_t part_end = part_start + part_sectors;
    return !(lba < part_start || count == 0ULL || lba > part_end || count > part_end - lba);
}

static int read_sector_checked(const struct fat32_fs *fs, uint64_t lba, uint8_t *buf)
{
    if (!fat32_range_ok(fs->part_lba, fs->total_sectors, lba, 1U)) return FAT32_ERR_CORRUPT_FAT;
    return fs->read_sector(fs->ctx, lba, buf) != 0 ? FAT32_ERR_IO : FAT32_OK;
}

/* Every write goes through here except FSInfo: nothing below the first FAT
 * (partition tables, boot sector and its backup) and nothing past the end. */
static int write_sector_checked(const struct fat32_fs *fs, uint64_t lba, const uint8_t *buf)
{
    if (!fs->write_sector) return FAT32_ERR_READ_ONLY;
    if (lba < fs->fat_start_lba ||
        !fat32_range_ok(fs->part_lba, fs->total_sectors, lba, 1U)) {
        return FAT32_ERR_CORRUPT_FAT;
    }
    return fs->write_sector(fs->ctx, lba, buf) != 0 ? FAT32_ERR_IO : FAT32_OK;
}

static int device_flush(const struct fat32_fs *fs)
{
    return fs->flush && fs->flush(fs->ctx) != 0 ? FAT32_ERR_IO : FAT32_OK;
}

static int fat_entry_sector(const struct fat32_fs *fs, uint32_t copy,
                            uint32_t cluster, uint64_t *lba_out, size_t *off_out)
{
    if (copy >= fs->num_fats || !cluster_valid(fs, cluster)) return FAT32_ERR_CORRUPT_FAT;
    const uint64_t byte_off = (uint64_t)cluster * 4ULL;
    const uint64_t fat_sec = byte_off / FAT32_SECTOR_SIZE;
    if (fat_sec >= fs->fat_size_sectors) return FAT32_ERR_CORRUPT_FAT;
    *lba_out = fs->fat_start_lba + ((uint64_t)copy * fs->fat_size_sectors) + fat_sec;
    *off_out = (size_t)(byte_off % FAT32_SECTOR_SIZE);
    return FAT32_OK;
}

static int fat_entry_read(const struct fat32_fs *fs, uint32_t cluster, uint32_t *value_out)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    uint64_t lba = 0U;
    size_t off = 0U;
    int rc = fat_entry_sector(fs, fs->active_fat, cluster, &lba, &off);
    if (rc == FAT32_OK) rc = read_sector_checked(fs, lba, sec);
    if (rc == FAT32_OK) *value_out = rd32_le(sec + off) & FAT32_CLUSTER_MASK;
    return rc;
}

/* Writes the low 28 bits in every mirrored copy, or only in the active FAT
 * when mirroring is off. Each copy keeps its own top four bits. */
static int fat_entry_write(const struct fat32_fs *fs, uint32_t cluster, uint32_t value)
{
    const int mirrored = (fs->ext_flags & 0x80U) == 0U;
    const uint32_t first = mirrored ? 0U : fs->active_fat;
    const uint32_t end = mirrored ? fs->num_fats : first + 1U;
    for (uint32_t copy = first; copy < end; ++copy) {
        uint8_t sec[FAT32_SECTOR_SIZE];
        uint64_t lba = 0U;
        size_t off = 0U;
        int rc = fat_entry_sector(fs, copy, cluster, &lba, &off);
        if (rc == FAT32_OK) rc = read_sector_checked(fs, lba, sec);
        if (rc != FAT32_OK) return rc;
        const uint32_t raw = rd32_le(sec + off);
        wr32_le(sec + off, (raw & 0xF0000000U) | (value & FAT32_CLUSTER_MASK));
        rc = write_sector_checked(fs, lba, sec);
        if (rc != FAT32_OK) return rc;
    }
    return FAT32_OK;
}

/* For steps that must not stop half way: one more try after a failure. */
static int fat_entry_write_retry(const struct fat32_fs *fs, uint32_t cluster, uint32_t value)
{
    const int rc = fat_entry_write(fs, cluster, value);
    return rc == FAT32_OK ? rc : fat_entry_write(fs, cluster, value);
}

/* Counts free entries in [from, end) up to limit; the first one is returned
 * too. Reads each FAT sector once. Bad clusters are nonzero, so never free. */
static int fat_scan_free(const struct fat32_fs *fs, uint64_t from, uint64_t end,
                         uint32_t limit, uint32_t *count, uint32_t *first)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    uint64_t loaded = 0ULL;
    for (uint64_t c = from; c < end && *count < limit; ++c) {
        uint64_t lba = 0U;
        size_t off = 0U;
        int rc = fat_entry_sector(fs, fs->active_fat, (uint32_t)c, &lba, &off);
        if (rc == FAT32_OK && lba != loaded) {
            rc = read_sector_checked(fs, lba, sec);
            loaded = lba;
        }
        if (rc != FAT32_OK) return rc;
        if ((rd32_le(sec + off) & FAT32_CLUSTER_MASK) != 0U) continue;
        if (*count == 0U) *first = (uint32_t)c;
        ++*count;
    }
    return FAT32_OK;
}

static int require_free(const struct fat32_fs *fs, uint64_t needed)
{
    uint32_t count = 0U, first = 0U;
    if (needed == 0ULL) return FAT32_OK;
    if (needed > fs->total_clusters) return FAT32_ERR_NO_SPACE;
    const int rc = fat_scan_free(fs, 2ULL, 2ULL + fs->total_clusters,
                                 (uint32_t)needed, &count, &first);
    if (rc != FAT32_OK) return rc;
    return count < needed ? FAT32_ERR_NO_SPACE : FAT32_OK;
}

/* Length, last cluster and end marker of a chain. A loop is an error. */
static int chain_measure(const struct fat32_fs *fs, uint32_t first,
                         uint32_t *count_out, uint32_t *tail_out, uint32_t *eoc_out)
{
    uint32_t cluster = first, mark = first, steps = 0U, power = 1U;
    *count_out = 0U;
    *tail_out = 0U;
    *eoc_out = FAT32_EOC_VALUE;
    if (first == 0U) return FAT32_OK;
    for (;;) {
        uint32_t next = 0U;
        if (++steps > fs->total_clusters) return FAT32_ERR_CORRUPT_FAT;
        const int rc = fat32_next_cluster(fs, cluster, &next);
        if (rc != FAT32_OK) return rc;
        if (next >= FAT32_EOC_MIN) {
            *count_out = steps;
            *tail_out = cluster;
            *eoc_out = next;
            return FAT32_OK;
        }
        if (next == mark) return FAT32_ERR_CORRUPT_FAT;
        if (steps == power) {
            mark = next;
            power *= 2U;
        }
        cluster = next;
    }
}

struct fsinfo_state {
    int      valid;
    int      written;
    uint8_t  sec[FAT32_SECTOR_SIZE];
    uint32_t free_count;
    uint32_t next_free;
};

static int fsinfo_signed(const uint8_t *sec)
{
    return rd32_le(sec) == 0x41615252U && rd32_le(sec + 484U) == 0x61417272U &&
           rd32_le(sec + 508U) == 0xAA550000U;
}

static int fsinfo_usable(const struct fat32_fs *fs)
{
    return fs->fsinfo_sector > 0U && fs->fsinfo_sector != FAT32_NO_FSINFO &&
           fs->fsinfo_sector < fs->reserved_sectors &&
           fs->fsinfo_sector != fs->backup_boot_sector;
}

static int fsinfo_read(const struct fat32_fs *fs, struct fsinfo_state *st)
{
    st->valid = 0;
    st->written = 0;
    st->free_count = FAT32_UNKNOWN;
    st->next_free = FAT32_UNKNOWN;
    if (!fsinfo_usable(fs)) return FAT32_OK;
    const int rc = read_sector_checked(fs, fs->part_lba + fs->fsinfo_sector, st->sec);
    if (rc != FAT32_OK) return rc;
    if (!fsinfo_signed(st->sec)) return FAT32_OK;
    st->valid = 1;
    st->free_count = rd32_le(st->sec + 488U);
    st->next_free = rd32_le(st->sec + 492U);
    return FAT32_OK;
}

/* The one write below the first FAT: the sector the BPB names, and only with
 * a sector that carries all three FSInfo signatures. */
static int fsinfo_write(const struct fat32_fs *fs, const uint8_t *sec)
{
    if (!fs->write_sector) return FAT32_ERR_READ_ONLY;
    if (!fsinfo_usable(fs) || !fsinfo_signed(sec)) return FAT32_ERR_CORRUPT_FAT;
    const uint64_t lba = fs->part_lba + fs->fsinfo_sector;
    if (!fat32_range_ok(fs->part_lba, fs->total_sectors, lba, 1U)) return FAT32_ERR_CORRUPT_FAT;
    return fs->write_sector(fs->ctx, lba, sec) != 0 ? FAT32_ERR_IO : FAT32_OK;
}

/* What one operation has changed so far, for the FSInfo update or undo. */
struct wtxn {
    const struct fat32_fs *fs;
    struct fsinfo_state info;
    uint32_t hint;
    uint32_t allocated;
    uint32_t released;
    uint32_t last_allocated;
    uint32_t pending;       /* picked; its FAT entry may be half written */
    uint32_t chain_first;   /* new data chain */
    uint32_t chain_last;
    uint32_t link_tail;     /* old file tail joined to chain_first */
    uint32_t link_eoc;
    uint32_t dir_tail;      /* old directory tail joined to dir_new */
    uint32_t dir_eoc;
    uint32_t dir_new;
};

static int txn_begin(struct wtxn *t, const struct fat32_fs *fs)
{
    t->fs = fs;
    t->allocated = t->released = t->last_allocated = t->pending = 0U;
    t->chain_first = t->chain_last = 0U;
    t->link_tail = t->link_eoc = 0U;
    t->dir_tail = t->dir_eoc = t->dir_new = 0U;
    const int rc = fsinfo_read(fs, &t->info);
    t->hint = t->info.valid && cluster_valid(fs, t->info.next_free) ? t->info.next_free : 2U;
    return rc;
}

/* Picks a free cluster: from the hint to the end, then from the start. */
static int txn_pick(struct wtxn *t, uint32_t *cluster_out)
{
    const struct fat32_fs *fs = t->fs;
    uint32_t count = 0U;
    if (!cluster_valid(fs, t->hint)) t->hint = 2U;
    int rc = fat_scan_free(fs, t->hint, 2ULL + fs->total_clusters, 1U, &count, cluster_out);
    if (rc == FAT32_OK && count == 0U) {
        rc = fat_scan_free(fs, 2ULL, t->hint, 1U, &count, cluster_out);
    }
    if (rc != FAT32_OK) return rc;
    if (count == 0U) return FAT32_ERR_NO_SPACE;
    t->pending = *cluster_out;
    return FAT32_OK;
}

static void txn_took(struct wtxn *t, uint32_t cluster)
{
    ++t->allocated;
    t->last_allocated = cluster;
    t->hint = cluster + 1U;
}

/* Marks a cluster whose sectors are already written, and joins it to the
 * new data chain. */
static int txn_append(struct wtxn *t, uint32_t cluster)
{
    int rc = fat_entry_write(t->fs, cluster, FAT32_EOC_VALUE);
    if (rc == FAT32_OK && t->chain_last != 0U) {
        rc = fat_entry_write(t->fs, t->chain_last, cluster);
    }
    if (rc != FAT32_OK) return rc;
    if (t->chain_first == 0U) t->chain_first = cluster;
    t->chain_last = cluster;
    t->pending = 0U;
    txn_took(t, cluster);
    return FAT32_OK;
}

static void txn_rollback(struct wtxn *t)
{
    const struct fat32_fs *fs = t->fs;
    if (t->link_tail != 0U) (void)fat_entry_write_retry(fs, t->link_tail, t->link_eoc);
    uint32_t cluster = t->chain_first;
    for (uint32_t i = 0U; i <= t->allocated && cluster_valid(fs, cluster); ++i) {
        uint32_t next = 0U;
        if (fat_entry_read(fs, cluster, &next) != FAT32_OK) next = 0U;
        (void)fat_entry_write_retry(fs, cluster, 0U);
        cluster = next;
    }
    if (t->pending != 0U) (void)fat_entry_write_retry(fs, t->pending, 0U);
    if (t->dir_new != 0U) {
        (void)fat_entry_write_retry(fs, t->dir_tail, t->dir_eoc);
        (void)fat_entry_write_retry(fs, t->dir_new, 0U);
    }
    if (t->info.written && fsinfo_write(fs, t->info.sec) != FAT32_OK) {
        (void)fsinfo_write(fs, t->info.sec);
    }
    (void)device_flush(fs);
}

/* Frees a chain from its head. A failed entry is tried twice, and the rest
 * of the chain is still freed. */
static int txn_free_chain(struct wtxn *t, uint32_t first)
{
    int result = FAT32_OK;
    uint32_t cluster = first;
    for (uint32_t steps = 0U; cluster != 0U && cluster < FAT32_EOC_MIN; ++steps) {
        uint32_t next = 0U;
        if (steps >= t->fs->total_clusters || !cluster_valid(t->fs, cluster)) {
            return FAT32_ERR_CORRUPT_FAT;
        }
        int rc = fat_entry_read(t->fs, cluster, &next);
        if (rc != FAT32_OK) return rc;
        rc = fat_entry_write_retry(t->fs, cluster, 0U);
        if (rc == FAT32_OK) ++t->released;
        else result = rc;
        cluster = next;
    }
    return result;
}

static int txn_fsinfo(struct wtxn *t)
{
    const struct fat32_fs *fs = t->fs;
    uint8_t sec[FAT32_SECTOR_SIZE];
    if (!t->info.valid || (t->allocated == 0U && t->released == 0U)) return FAT32_OK;
    bytes_copy(sec, t->info.sec, sizeof(sec));
    uint32_t count = t->info.free_count;
    if (count != FAT32_UNKNOWN) {
        const uint64_t with_freed = (uint64_t)count + t->released;
        if (count > fs->total_clusters || with_freed < t->allocated ||
            with_freed - t->allocated > fs->total_clusters) {
            count = FAT32_UNKNOWN;
        } else {
            count = (uint32_t)(with_freed - t->allocated);
        }
    }
    wr32_le(sec + 488U, count);
    if (t->last_allocated != 0U) wr32_le(sec + 492U, t->last_allocated);
    t->info.written = 1;
    return fsinfo_write(fs, sec);
}

/* After the point of no return: FSInfo with one more try, then the flush. */
static int txn_finish(struct wtxn *t)
{
    int rc = txn_fsinfo(t);
    if (rc != FAT32_OK) rc = txn_fsinfo(t);
    const int frc = device_flush(t->fs);
    return rc != FAT32_OK ? rc : frc;
}

static int short_char_ok(char ch)
{
    static const char others[] = "$%'-_@~`!(){}^#&";
    if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) return 1;
    for (size_t i = 0U; others[i] != '\0'; ++i) {
        if (ch == others[i]) return 1;
    }
    return 0;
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

int fat32_make_short_name(const char *name, uint8_t short11[11])
{
    if (!name || !short11) return FAT32_ERR_ARG;
    size_t len = 0U;
    while (name[len] != '\0') {
        if (++len > 12U) return FAT32_ERR_BAD_NAME;
    }
    size_t base_len = len;
    for (size_t i = 0U; i < len; ++i) {
        if (name[i] != '.') continue;
        if (base_len != len) return FAT32_ERR_BAD_NAME;
        base_len = i;
    }
    const size_t ext_len = base_len == len ? 0U : len - base_len - 1U;
    if (base_len == 0U || base_len > 8U || ext_len > 3U) return FAT32_ERR_BAD_NAME;
    if (base_len != len && ext_len == 0U) return FAT32_ERR_BAD_NAME;

    for (size_t i = 0U; i < 11U; ++i) short11[i] = (uint8_t)' ';
    for (size_t i = 0U; i < len; ++i) {
        if (i == base_len) continue;
        const char ch = ascii_upper(name[i]);
        if (!short_char_ok(ch)) return FAT32_ERR_BAD_NAME;
        short11[i < base_len ? i : 8U + i - base_len - 1U] = (uint8_t)ch;
    }

    static const char *const reserved[] = { "CON", "PRN", "AUX", "NUL" };
    for (size_t i = 0U; i < 4U; ++i) {
        if (short_base_eq(short11, base_len, reserved[i])) return FAT32_ERR_BAD_NAME;
    }
    if (base_len == 4U && short11[3] >= (uint8_t)'1' && short11[3] <= (uint8_t)'9' &&
        (short_base_eq(short11, 3U, "COM") || short_base_eq(short11, 3U, "LPT"))) {
        return FAT32_ERR_BAD_NAME;
    }
    return FAT32_OK;
}

/* The last component of a path and its place in the parent directory. */
static int find_target(const struct fat32_fs *fs, const char *path, struct target *t)
{
    if (!fs || !fs->read_sector || !path) return FAT32_ERR_ARG;
    if (!fs->write_sector) return FAT32_ERR_READ_ONLY;

    const char *p = skip_drive_and_seps(path);
    const char *name = p;
    for (const char *q = p; *q != '\0'; ++q) {
        if (*q == '/' || *q == '\\') name = q + 1;
    }
    if (*name == '\0') return FAT32_ERR_BAD_NAME;
    /* Wildcards name no file. */
    for (const char *q = name; *q != '\0'; ++q) {
        if (*q == '?' || *q == '*') return FAT32_ERR_BAD_NAME;
    }
    t->name = name;
    t->name_rc = fat32_make_short_name(name, t->short11);
    t->parent = fs->root_cluster;
    t->found = 0;

    if (name != p) {
        char parent_path[512];
        struct fat32_dirent parent;
        const size_t len = (size_t)(name - path);
        if (len >= sizeof(parent_path)) return FAT32_ERR_ARG;
        for (size_t i = 0U; i < len; ++i) parent_path[i] = path[i];
        parent_path[len] = '\0';
        const int rc = resolve_path(fs, parent_path, &parent);
        if (rc != FAT32_OK) return rc;
        if ((parent.attr & FAT32_ATTR_DIRECTORY) == 0U) return FAT32_ERR_NOT_DIR;
        if (parent.first_cluster != 0U) t->parent = parent.first_cluster;
        if (!cluster_valid(fs, t->parent)) return FAT32_ERR_CORRUPT_FAT;
    }

    t->scan.want_label = t->name_rc == FAT32_OK ? t->short11 : NULL;
    return scan_dir_cluster_chain(fs, t->parent, target_cb, t, &t->scan);
}

static int zero_cluster(const struct fat32_fs *fs, uint32_t cluster)
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    bytes_zero(sec, sizeof(sec));
    int rc = FAT32_OK;
    for (uint32_t s = 0U; s < fs->sectors_per_cluster && rc == FAT32_OK; ++s) {
        rc = write_sector_checked(fs, cluster_to_lba(fs, cluster) + s, sec);
    }
    return rc;
}

/* Makes sure the target has a directory slot. A full directory gets a new
 * cluster, zeroed on disk before the FAT mentions it. */
static int txn_slot(struct wtxn *t, struct target *target)
{
    const struct fat32_fs *fs = t->fs;
    struct dir_scan *scan = &target->scan;
    uint8_t sec[FAT32_SECTOR_SIZE];
    int rc;

    if (scan->free_found) {
        /* Slot 15 of a sector was the end marker: the marker moves to the
         * next sector, which must then start with zero. */
        if (!scan->free_was_end || scan->free_off + 32U < FAT32_SECTOR_SIZE) return FAT32_OK;
        uint64_t next_lba = scan->free_lba + 1ULL;
        if (scan->free_sector + 1U >= fs->sectors_per_cluster) {
            uint32_t next = 0U;
            rc = fat32_next_cluster(fs, scan->free_cluster, &next);
            if (rc != FAT32_OK) return rc;
            if (next >= FAT32_EOC_MIN) return FAT32_OK;
            next_lba = cluster_to_lba(fs, next);
        }
        rc = read_sector_checked(fs, next_lba, sec);
        if (rc != FAT32_OK || sec[0] == 0U) return rc;
        sec[0] = 0U;
        return write_sector_checked(fs, next_lba, sec);
    }

    uint32_t cluster = 0U, count = 0U, tail = 0U, eoc = 0U;
    rc = chain_measure(fs, target->parent, &count, &tail, &eoc);
    if (rc != FAT32_OK) return rc;
    if (((uint64_t)count + 1ULL) * fs->sectors_per_cluster * FAT32_SECTOR_SIZE > FAT32_DIR_BYTES) {
        return FAT32_ERR_NO_SPACE;
    }
    rc = txn_pick(t, &cluster);
    if (rc == FAT32_OK) rc = zero_cluster(fs, cluster);
    if (rc == FAT32_OK) rc = fat_entry_write(fs, cluster, FAT32_EOC_VALUE);
    if (rc == FAT32_OK) rc = device_flush(fs);
    if (rc != FAT32_OK) return rc;
    t->dir_tail = tail;
    t->dir_eoc = eoc;
    t->dir_new = cluster;
    t->pending = 0U;
    txn_took(t, cluster);
    scan->free_found = 1;
    scan->free_was_end = 1;
    scan->free_lba = cluster_to_lba(fs, cluster);
    scan->free_off = 0U;
    return fat_entry_write(fs, tail, cluster);
}

static void make_entry(uint8_t ent[32], const uint8_t short11[11], uint8_t attr,
                       uint32_t cluster, uint32_t size)
{
    bytes_zero(ent, 32U);
    bytes_copy(ent, short11, 11U);
    ent[11] = attr;
    wr16_le(ent + 14U, (uint16_t)FAT32_FIXED_TIME);
    wr16_le(ent + 16U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 18U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 20U, (uint16_t)(cluster >> 16U));
    wr16_le(ent + 22U, (uint16_t)FAT32_FIXED_TIME);
    wr16_le(ent + 24U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 26U, (uint16_t)(cluster & 0xFFFFU));
    wr32_le(ent + 28U, size);
}

/* Replaces one 32-byte entry and returns the old one. A failed write puts
 * the old sector back. */
static int put_entry(const struct fat32_fs *fs, uint64_t lba, uint32_t off,
                     const uint8_t ent[32], int was_end, uint8_t old[32])
{
    uint8_t sec[FAT32_SECTOR_SIZE];
    int rc = read_sector_checked(fs, lba, sec);
    if (rc != FAT32_OK) return rc;
    uint8_t old_next = 0U;
    const int move_end = was_end && off + 32U < FAT32_SECTOR_SIZE;
    if (move_end) {
        old_next = sec[off + 32U];
        sec[off + 32U] = 0U;
    }
    bytes_copy(old, sec + off, 32U);
    bytes_copy(sec + off, ent, 32U);
    rc = write_sector_checked(fs, lba, sec);
    if (rc != FAT32_OK) {
        bytes_copy(sec + off, old, 32U);
        if (move_end) sec[off + 32U] = old_next;
        (void)write_sector_checked(fs, lba, sec);
    }
    return rc;
}

/* Publishes a directory entry for finished clusters, then FSInfo, then a
 * flush. A failure before the final flush undoes the whole operation. */
static int txn_publish(struct wtxn *t, uint64_t lba, uint32_t off,
                       const uint8_t ent[32], int was_end)
{
    uint8_t old[32], ignored[32];
    int rc = device_flush(t->fs);
    if (rc == FAT32_OK) rc = put_entry(t->fs, lba, off, ent, was_end, old);
    if (rc != FAT32_OK) {
        txn_rollback(t);
        return rc;
    }
    rc = device_flush(t->fs);
    if (rc == FAT32_OK) rc = txn_fsinfo(t);
    if (rc != FAT32_OK) {
        if (put_entry(t->fs, lba, off, old, 0, ignored) != FAT32_OK) {
            (void)put_entry(t->fs, lba, off, old, 0, ignored);
        }
        txn_rollback(t);
        return rc;
    }
    return device_flush(t->fs);
}

/* The bytes one operation puts in a file: data at [offset, end), zeros in
 * every other place at or after keep. */
struct payload {
    uint64_t       keep;
    uint64_t       offset;
    uint64_t       end;
    const uint8_t *data;
};

static void payload_fill(const struct payload *p, uint64_t file_off, uint8_t *sec)
{
    for (size_t i = 0U; i < FAT32_SECTOR_SIZE; ++i) {
        const uint64_t at = file_off + i;
        if (at >= p->offset && at < p->end) sec[i] = p->data[(size_t)(at - p->offset)];
        else if (at >= p->keep) sec[i] = 0U;
    }
}

/* Allocates count clusters for the file bytes from file_off on. Each one is
 * fully written before its FAT entry. */
static int txn_new_clusters(struct wtxn *t, const struct payload *p,
                            uint64_t file_off, uint32_t count)
{
    const struct fat32_fs *fs = t->fs;
    for (uint32_t i = 0U; i < count; ++i) {
        uint8_t sec[FAT32_SECTOR_SIZE];
        uint32_t cluster = 0U;
        int rc = txn_pick(t, &cluster);
        for (uint32_t s = 0U; s < fs->sectors_per_cluster && rc == FAT32_OK; ++s) {
            bytes_zero(sec, sizeof(sec));
            payload_fill(p, file_off, sec);
            rc = write_sector_checked(fs, cluster_to_lba(fs, cluster) + s, sec);
            file_off += FAT32_SECTOR_SIZE;
        }
        if (rc == FAT32_OK) rc = txn_append(t, cluster);
        if (rc != FAT32_OK) return rc;
    }
    return FAT32_OK;
}

/* Updates the part of the payload that falls in the file's own clusters. */
static int write_in_place(const struct fat32_fs *fs, uint32_t first, uint32_t have,
                          const struct payload *p)
{
    const uint64_t cluster_bytes = (uint64_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    const uint64_t from = p->offset < p->keep ? p->offset : p->keep;
    uint32_t cluster = first;
    for (uint32_t i = 0U; i < have && (uint64_t)i * cluster_bytes < p->end; ++i) {
        for (uint32_t s = 0U; s < fs->sectors_per_cluster; ++s) {
            uint8_t sec[FAT32_SECTOR_SIZE];
            const uint64_t at = (uint64_t)i * cluster_bytes + (uint64_t)s * FAT32_SECTOR_SIZE;
            if (at + FAT32_SECTOR_SIZE <= from || at >= p->end) continue;
            const uint64_t lba = cluster_to_lba(fs, cluster) + s;
            int rc = read_sector_checked(fs, lba, sec);
            if (rc != FAT32_OK) return rc;
            payload_fill(p, at, sec);
            rc = write_sector_checked(fs, lba, sec);
            if (rc != FAT32_OK) return rc;
        }
        if (i + 1U < have) {
            const int rc = fat32_next_cluster(fs, cluster, &cluster);
            if (rc != FAT32_OK) return rc;
        }
    }
    return FAT32_OK;
}

static uint64_t clusters_for(const struct fat32_fs *fs, uint64_t bytes)
{
    const uint64_t cluster_bytes = (uint64_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    return (bytes + cluster_bytes - 1ULL) / cluster_bytes;
}

static int write_new_file(const struct fat32_fs *fs, struct target *target,
                          const struct payload *p)
{
    struct wtxn t;
    uint8_t ent[32];
    if (target->name_rc != FAT32_OK) return target->name_rc;
    if (target->scan.label_found) return FAT32_ERR_EXISTS;
    const uint64_t need = clusters_for(fs, p->end);
    int rc = require_free(fs, need + (target->scan.free_found ? 0U : 1U));
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc != FAT32_OK) return rc;
    rc = txn_slot(&t, target);
    if (rc == FAT32_OK) rc = txn_new_clusters(&t, p, 0ULL, (uint32_t)need);
    if (rc != FAT32_OK) {
        txn_rollback(&t);
        return rc;
    }
    make_entry(ent, target->short11, (uint8_t)FAT32_ATTR_ARCHIVE, t.chain_first, (uint32_t)p->end);
    return txn_publish(&t, target->scan.free_lba, target->scan.free_off, ent,
                       target->scan.free_was_end);
}

static void update_entry(uint8_t ent[32], const uint8_t old[32], uint32_t first, uint32_t size)
{
    bytes_copy(ent, old, 32U);
    ent[11] = (uint8_t)(ent[11] | FAT32_ATTR_ARCHIVE);
    wr16_le(ent + 18U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 20U, (uint16_t)(first >> 16U));
    wr16_le(ent + 22U, (uint16_t)FAT32_FIXED_TIME);
    wr16_le(ent + 24U, (uint16_t)FAT32_FIXED_DATE);
    wr16_le(ent + 26U, (uint16_t)(first & 0xFFFFU));
    wr32_le(ent + 28U, size);
}

static int replace_file(const struct fat32_fs *fs, const struct target *target,
                        const struct payload *p)
{
    struct wtxn t;
    uint8_t ent[32], old[32];
    const uint64_t need = clusters_for(fs, p->end);
    int rc = require_free(fs, need);
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc != FAT32_OK) return rc;
    rc = txn_new_clusters(&t, p, 0ULL, (uint32_t)need);
    if (rc == FAT32_OK) rc = device_flush(fs);
    update_entry(ent, target->scan.raw, t.chain_first, (uint32_t)p->end);
    if (rc == FAT32_OK) {
        rc = put_entry(fs, target->scan.cur_lba, target->scan.cur_off, ent, 0, old);
    }
    if (rc == FAT32_OK) {
        rc = device_flush(fs);
        if (rc != FAT32_OK) (void)put_entry(fs, target->scan.cur_lba, target->scan.cur_off, old, 0, ent);
    }
    if (rc != FAT32_OK) {
        txn_rollback(&t);
        return rc;
    }
    rc = txn_free_chain(&t, target->entry.first_cluster);
    const int frc = txn_finish(&t);
    return rc != FAT32_OK ? rc : frc;
}

static int update_file(const struct fat32_fs *fs, const struct target *target,
                       const struct payload *p, uint32_t have, uint32_t tail, uint32_t eoc)
{
    struct wtxn t;
    uint8_t ent[32];
    const uint64_t cluster_bytes = (uint64_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    const uint64_t new_size = p->end > p->keep ? p->end : p->keep;
    const uint64_t need = clusters_for(fs, new_size);
    const uint32_t add = need > have ? (uint32_t)(need - have) : 0U;
    int rc = require_free(fs, add);
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc != FAT32_OK) return rc;
    rc = txn_new_clusters(&t, p, (uint64_t)have * cluster_bytes, add);
    if (rc == FAT32_OK) rc = write_in_place(fs, target->entry.first_cluster, have, p);
    if (rc == FAT32_OK && add != 0U && have != 0U) {
        rc = device_flush(fs);
        if (rc == FAT32_OK) {
            t.link_tail = tail;
            t.link_eoc = eoc;
            rc = fat_entry_write(fs, tail, t.chain_first);
        }
    }
    if (rc != FAT32_OK) {
        txn_rollback(&t);
        return rc;
    }
    update_entry(ent, target->scan.raw, have != 0U ? target->entry.first_cluster : t.chain_first,
                 (uint32_t)new_size);
    return txn_publish(&t, target->scan.cur_lba, target->scan.cur_off, ent, 0);
}

int fat32_write_file(const struct fat32_fs *fs, const char *path, uint64_t offset,
                     const uint8_t *data, size_t size, unsigned flags)
{
    struct target target;
    if (size > 0U && !data) return FAT32_ERR_ARG;
    if (offset > 0xFFFFFFFFULL || (uint64_t)size > 0xFFFFFFFFULL - offset) {
        return FAT32_ERR_TOO_LARGE;
    }
    int rc = find_target(fs, path, &target);
    if (rc != FAT32_OK) return rc;

    if (!target.found) {
        if ((flags & FAT32_WRITE_CREATE) == 0U) return FAT32_ERR_NOT_FOUND;
        const uint64_t at = (flags & FAT32_WRITE_APPEND) != 0U || size == 0U ? 0ULL : offset;
        const struct payload p = { 0ULL, at, at + size, data };
        return write_new_file(fs, &target, &p);
    }
    if ((flags & FAT32_WRITE_EXCL) != 0U) return FAT32_ERR_EXISTS;
    if ((target.entry.attr & FAT32_ATTR_DIRECTORY) != 0U) return FAT32_ERR_IS_DIR;
    if ((target.entry.attr & FAT32_ATTR_READ_ONLY) != 0U) return FAT32_ERR_READ_ONLY;

    const uint64_t old_size = target.entry.size;
    uint32_t have = 0U, tail = 0U, eoc = 0U;
    rc = chain_measure(fs, target.entry.first_cluster, &have, &tail, &eoc);
    if (rc != FAT32_OK) return rc;
    if (clusters_for(fs, old_size) > have) return FAT32_ERR_CORRUPT_FAT;

    if ((flags & FAT32_WRITE_TRUNC) != 0U) {
        const uint64_t at = (flags & FAT32_WRITE_APPEND) != 0U || size == 0U ? 0ULL : offset;
        const struct payload p = { 0ULL, at, at + size, data };
        return replace_file(fs, &target, &p);
    }
    if (size == 0U) return FAT32_OK;
    if ((flags & FAT32_WRITE_APPEND) != 0U) offset = old_size;
    if ((uint64_t)size > 0xFFFFFFFFULL - offset) return FAT32_ERR_TOO_LARGE;
    const struct payload p = { old_size, offset, offset + size, data };
    return update_file(fs, &target, &p, have, tail, eoc);
}

int fat32_create_file(const struct fat32_fs *fs, const char *path,
                      const uint8_t *data, size_t size)
{
    return fat32_write_file(fs, path, 0ULL, data, size, FAT32_WRITE_CREATE | FAT32_WRITE_EXCL);
}

int fat32_mkdir(const struct fat32_fs *fs, const char *path)
{
    static const uint8_t dot[11] = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    static const uint8_t dotdot[11] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
    struct target target;
    struct wtxn t;
    uint8_t sec[FAT32_SECTOR_SIZE], ent[32];
    uint32_t cluster = 0U;

    int rc = find_target(fs, path, &target);
    if (rc != FAT32_OK) return rc;
    if (target.found) return FAT32_ERR_EXISTS;
    if (target.name_rc != FAT32_OK) return target.name_rc;
    if (target.scan.label_found) return FAT32_ERR_EXISTS;
    rc = require_free(fs, target.scan.free_found ? 1U : 2U);
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc != FAT32_OK) return rc;

    rc = txn_slot(&t, &target);
    if (rc == FAT32_OK) rc = txn_pick(&t, &cluster);
    if (rc == FAT32_OK) rc = zero_cluster(fs, cluster);
    if (rc == FAT32_OK) {
        bytes_zero(sec, sizeof(sec));
        make_entry(sec, dot, (uint8_t)FAT32_ATTR_DIRECTORY, cluster, 0U);
        make_entry(sec + 32U, dotdot, (uint8_t)FAT32_ATTR_DIRECTORY,
                   target.parent == fs->root_cluster ? 0U : target.parent, 0U);
        rc = write_sector_checked(fs, cluster_to_lba(fs, cluster), sec);
    }
    if (rc == FAT32_OK) rc = txn_append(&t, cluster);
    if (rc != FAT32_OK) {
        txn_rollback(&t);
        return rc;
    }
    make_entry(ent, target.short11, (uint8_t)FAT32_ATTR_DIRECTORY, cluster, 0U);
    return txn_publish(&t, target.scan.free_lba, target.scan.free_off, ent,
                       target.scan.free_was_end);
}

/* Marks the long-name entries and then the short entry deleted, one write
 * per sector. On failure the sectors already written are restored. */
static int erase_entries(const struct fat32_fs *fs, struct dir_scan *scan)
{
    const uint32_t total = scan->lfn_count + 1U;
    scan->lfn[scan->lfn_count].lba = scan->cur_lba;
    scan->lfn[scan->lfn_count].off = scan->cur_off;
    scan->lfn[scan->lfn_count].first = scan->raw[0];

    uint32_t done = 0U;
    int rc = FAT32_OK;
    while (done < total && rc == FAT32_OK) {
        uint8_t sec[FAT32_SECTOR_SIZE];
        const uint64_t lba = scan->lfn[done].lba;
        uint32_t end = done;
        rc = read_sector_checked(fs, lba, sec);
        if (rc != FAT32_OK) break;
        while (end < total && scan->lfn[end].lba == lba) sec[scan->lfn[end++].off] = 0xE5U;
        rc = write_sector_checked(fs, lba, sec);
        if (rc == FAT32_OK) rc = device_flush(fs);
        done = end;
    }
    if (rc == FAT32_OK) return rc;
    for (uint32_t i = 0U; i < done; ++i) {
        uint8_t sec[FAT32_SECTOR_SIZE];
        if (read_sector_checked(fs, scan->lfn[i].lba, sec) != FAT32_OK) continue;
        if (sec[scan->lfn[i].off] == scan->lfn[i].first) continue;
        sec[scan->lfn[i].off] = scan->lfn[i].first;
        (void)write_sector_checked(fs, scan->lfn[i].lba, sec);
    }
    (void)device_flush(fs);
    return rc;
}

int fat32_unlink(const struct fat32_fs *fs, const char *path)
{
    struct target target;
    struct wtxn t;
    uint32_t have = 0U, tail = 0U, eoc = 0U;

    int rc = find_target(fs, path, &target);
    if (rc != FAT32_OK) return rc;
    if (!target.found) return target.scan.label_found ? FAT32_ERR_READ_ONLY : FAT32_ERR_NOT_FOUND;
    if ((target.entry.attr & FAT32_ATTR_DIRECTORY) != 0U) return FAT32_ERR_IS_DIR;
    if ((target.entry.attr & FAT32_ATTR_READ_ONLY) != 0U) return FAT32_ERR_READ_ONLY;
    rc = chain_measure(fs, target.entry.first_cluster, &have, &tail, &eoc);
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc == FAT32_OK) rc = erase_entries(fs, &target.scan);
    if (rc != FAT32_OK) return rc;
    rc = txn_free_chain(&t, target.entry.first_cluster);
    const int frc = txn_finish(&t);
    return rc != FAT32_OK ? rc : frc;
}

/* Returns FAT32_OK when directory cluster chain holds only '.', '..', LFN, or
 * deleted entries; FAT32_ERR_NOT_EMPTY if any live child exists. */
static int dir_check_empty(const struct fat32_fs *fs, uint32_t first_cluster)
{
    uint32_t cluster = first_cluster;
    uint32_t steps = 0U;
    uint8_t sec[FAT32_SECTOR_SIZE];
    if (first_cluster < 2U) return FAT32_OK;
    while (cluster < FAT32_EOC_MIN) {
        if (++steps > fs->total_clusters || !cluster_valid(fs, cluster)) {
            return FAT32_ERR_CORRUPT_FAT;
        }
        const uint64_t base = cluster_to_lba(fs, cluster);
        for (uint32_t s = 0U; s < fs->sectors_per_cluster; ++s) {
            const int rc = read_sector_checked(fs, base + s, sec);
            if (rc != FAT32_OK) return rc;
            for (uint32_t off = 0U; off < FAT32_SECTOR_SIZE; off += 32U) {
                const uint8_t b0 = sec[off];
                if (b0 == 0x00U) return FAT32_OK;
                if (b0 == 0xE5U) continue;
                const uint8_t attr = sec[off + 11U];
                if (attr == FAT32_ATTR_LFN) continue;
                if ((attr & FAT32_ATTR_VOLUME_ID) != 0U) continue;
                /* Ignore '.' and '..' short entries. */
                if (b0 == '.' && sec[off + 2U] == ' ' &&
                    (sec[off + 1U] == ' ' || sec[off + 1U] == '.')) {
                    int pad_ok = 1;
                    for (uint32_t k = 3U; k < 11U; ++k) {
                        if (sec[off + k] != ' ') { pad_ok = 0; break; }
                    }
                    if (pad_ok) continue;
                }
                return FAT32_ERR_NOT_EMPTY;
            }
        }
        uint32_t next = 0U;
        const int frc = fat_entry_read(fs, cluster, &next);
        if (frc != FAT32_OK) return frc;
        cluster = next;
    }
    return FAT32_OK;
}

int fat32_rmdir(const struct fat32_fs *fs, const char *path)
{
    struct target target;
    struct wtxn t;
    uint32_t have = 0U, tail = 0U, eoc = 0U;

    int rc = find_target(fs, path, &target);
    if (rc != FAT32_OK) return rc;
    if (!target.found) return target.scan.label_found ? FAT32_ERR_READ_ONLY : FAT32_ERR_NOT_FOUND;
    if ((target.entry.attr & FAT32_ATTR_DIRECTORY) == 0U) return FAT32_ERR_NOT_DIR;
    if ((target.entry.attr & FAT32_ATTR_READ_ONLY) != 0U) return FAT32_ERR_READ_ONLY;
    if (target.entry.first_cluster == fs->root_cluster) return FAT32_ERR_ARG;
    rc = dir_check_empty(fs, target.entry.first_cluster);
    if (rc == FAT32_OK) rc = chain_measure(fs, target.entry.first_cluster, &have, &tail, &eoc);
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc == FAT32_OK) rc = erase_entries(fs, &target.scan);
    if (rc != FAT32_OK) return rc;
    rc = txn_free_chain(&t, target.entry.first_cluster);
    const int frc = txn_finish(&t);
    return rc != FAT32_OK ? rc : frc;
}

int fat32_rename(const struct fat32_fs *fs, const char *old_path, const char *new_path)
{
    struct target src, dst;
    struct wtxn t;
    uint8_t ent[32];

    if (!fs || !old_path || !new_path) return FAT32_ERR_ARG;
    if (!fs->write_sector) return FAT32_ERR_READ_ONLY;
    int rc = find_target(fs, old_path, &src);
    if (rc != FAT32_OK) return rc;
    if (!src.found) return FAT32_ERR_NOT_FOUND;
    if ((src.entry.attr & FAT32_ATTR_READ_ONLY) != 0U) return FAT32_ERR_READ_ONLY;
    if ((src.entry.attr & FAT32_ATTR_DIRECTORY) != 0U &&
        src.entry.first_cluster == fs->root_cluster)
        return FAT32_ERR_ARG;

    rc = find_target(fs, new_path, &dst);
    if (rc != FAT32_OK) return rc;
    if (dst.found) {
        if (src.parent == dst.parent && src.scan.cur_lba == dst.scan.cur_lba &&
            src.scan.cur_off == dst.scan.cur_off)
            return FAT32_OK;
        return FAT32_ERR_EXISTS;
    }
    if (dst.name_rc != FAT32_OK) return dst.name_rc;
    if (dst.scan.label_found) return FAT32_ERR_EXISTS;

    /* Reject moving a directory into itself or one of its descendants. */
    if ((src.entry.attr & FAT32_ATTR_DIRECTORY) != 0U && src.parent != dst.parent) {
        uint32_t walk = dst.parent;
        uint32_t guard = 0U;
        uint8_t sec[FAT32_SECTOR_SIZE];
        while (walk >= 2U && walk != fs->root_cluster && guard++ < fs->total_clusters) {
            if (walk == src.entry.first_cluster) return FAT32_ERR_ARG;
            if (read_sector_checked(fs, cluster_to_lba(fs, walk), sec) != FAT32_OK) break;
            if (sec[32] != '.' || sec[33] != '.') break;
            const uint32_t up = ((uint32_t)rd16_le(sec + 32U + 20U) << 16U) |
                                (uint32_t)rd16_le(sec + 32U + 26U);
            if (up == 0U || up == walk) break;
            walk = up;
        }
    }

    bytes_copy(ent, src.scan.raw, 32U);
    bytes_copy(ent, dst.short11, 11U);

    rc = require_free(fs, dst.scan.free_found ? 0U : 1U);
    if (rc == FAT32_OK) rc = txn_begin(&t, fs);
    if (rc != FAT32_OK) return rc;
    rc = txn_slot(&t, &dst);
    if (rc != FAT32_OK) {
        txn_rollback(&t);
        return rc;
    }
    /* Publish the new directory entry first so the target never vanishes on crash. */
    rc = txn_publish(&t, dst.scan.free_lba, dst.scan.free_off, ent, dst.scan.free_was_end);
    if (rc != FAT32_OK) return rc;

    rc = erase_entries(fs, &src.scan);
    if (rc != FAT32_OK) return rc;

    /* Update '..' when moving a directory to a different parent. */
    if ((src.entry.attr & FAT32_ATTR_DIRECTORY) != 0U && src.parent != dst.parent &&
        cluster_valid(fs, src.entry.first_cluster)) {
        uint8_t sec[FAT32_SECTOR_SIZE];
        const uint64_t lba = cluster_to_lba(fs, src.entry.first_cluster);
        if (read_sector_checked(fs, lba, sec) == FAT32_OK &&
            sec[32] == '.' && sec[33] == '.') {
            const uint32_t new_parent = (dst.parent == fs->root_cluster) ? 0U : dst.parent;
            wr16_le(sec + 32U + 20U, (uint16_t)(new_parent >> 16U));
            wr16_le(sec + 32U + 26U, (uint16_t)(new_parent & 0xFFFFU));
            rc = write_sector_checked(fs, lba, sec);
            if (rc == FAT32_OK) rc = device_flush(fs);
        }
    }
    return rc;
}

int fat32_sync(const struct fat32_fs *fs)
{
    if (!fs) return FAT32_ERR_ARG;
    if (!fs->write_sector) return FAT32_ERR_READ_ONLY;
    return device_flush(fs);
}
