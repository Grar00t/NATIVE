#include "fat32.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

struct mem_disk {
    uint8_t *data;
    uint64_t sectors;
};

static int mem_read_sector(void *ctx, uint64_t lba, uint8_t *buf512)
{
    const struct mem_disk *d = (const struct mem_disk *)ctx;
    if (!d || lba >= d->sectors) return -1;
    memcpy(buf512, d->data + (lba * FAT32_SECTOR_SIZE), FAT32_SECTOR_SIZE);
    return 0;
}

static int mem_write_sector(void *ctx, uint64_t lba, const uint8_t *buf512)
{
    struct mem_disk *d = (struct mem_disk *)ctx;
    if (!d || lba >= d->sectors) return -1;
    memcpy(d->data + (lba * FAT32_SECTOR_SIZE), buf512, FAT32_SECTOR_SIZE);
    return 0;
}

static int count_cb(const struct fat32_dirent *entry, void *user)
{
    (void)entry;
    int *count = (int *)user;
    ++(*count);
    return 0;
}

static uint64_t image_checksum(const uint8_t *data, size_t len)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0U; i < len; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint8_t *dup_img(const uint8_t *img, size_t len)
{
    uint8_t *copy = (uint8_t *)malloc(len);
    CHECK(copy != NULL);
    memcpy(copy, img, len);
    return copy;
}

static int root_count_of(const struct fat32_fs *fs)
{
    int count = 0;
    CHECK(fat32_list_dir(fs, "D:\\", count_cb, &count) == FAT32_OK);
    return count;
}

static uint16_t test_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static uint32_t test_rd32(const uint8_t *p)
{
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

int main(int argc, char **argv)
{
    if (argc != 2 && argc != 3) {
        fprintf(stderr, "usage: %s FAT32_IMG [DUMP_IMG]\n", argv[0]);
        return 2;
    }

    FILE *f = fopen(argv[1], "rb");
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    const long sz = ftell(f);
    CHECK(sz > 0 && (sz % FAT32_SECTOR_SIZE) == 0);
    rewind(f);
    const size_t img_len = (size_t)sz;

    uint8_t *img = (uint8_t *)malloc(img_len);
    CHECK(img != NULL);
    CHECK(fread(img, 1U, img_len, f) == img_len);
    fclose(f);

    /* Existing read-only behavior, on a mutable copy. */
    uint8_t *work = dup_img(img, img_len);
    struct mem_disk disk = { work, (uint64_t)img_len / FAT32_SECTOR_SIZE };
    struct fat32_fs fs;
    CHECK(fat32_mount(&fs, mem_read_sector, &disk, disk.sectors) == FAT32_OK);
    CHECK(fs.write_sector == NULL);

    int root_count = 0;
    CHECK(fat32_list_dir(&fs, "D:\\", count_cb, &root_count) == FAT32_OK);
    CHECK(root_count >= 2);

    uint8_t small_buf[64];
    size_t out_sz = 0U;
    CHECK(fat32_read_file(&fs, "D:\\HELLO.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == 16U);
    CHECK(memcmp(small_buf, "HADEED FAT32 OK\n", 16U) == 0);

    uint8_t multi_buf[16384];
    CHECK(fat32_read_file(&fs, "d:/sub/multi.bin", multi_buf, sizeof(multi_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == sizeof(multi_buf));
    for (size_t i = 0U; i < sizeof(multi_buf); ++i) {
        CHECK(multi_buf[i] == (uint8_t)((i * 7U + 3U) & 0xFFU));
    }

    CHECK(fat32_read_file(&fs, "D:\\MISSING.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_ERR_NOT_FOUND);
    CHECK(fat32_read_file(&fs, "D:\\SUB", small_buf, sizeof(small_buf), &out_sz) == FAT32_ERR_IS_DIR);
    CHECK(fat32_read_file(&fs, "D:\\SUB\\MULTI.BIN", small_buf, 8U, &out_sz) == FAT32_ERR_TOO_LARGE);

    uint8_t saved0 = work[510];
    work[510] = 0x00U;
    struct fat32_fs bad_fs;
    CHECK(fat32_mount(&bad_fs, mem_read_sector, &disk, disk.sectors) == FAT32_ERR_BAD_FS);
    work[510] = saved0;

    struct fat32_dirent ent;
    CHECK(fat32_stat(&fs, "D:\\SUB\\MULTI.BIN", &ent) == FAT32_OK);
    const uint64_t fat_off = (fs.fat_start_lba * FAT32_SECTOR_SIZE) + ((uint64_t)ent.first_cluster * 4ULL);
    work[fat_off + 0U] = (uint8_t)(ent.first_cluster & 0xFFU);
    work[fat_off + 1U] = (uint8_t)((ent.first_cluster >> 8U) & 0xFFU);
    work[fat_off + 2U] = (uint8_t)((ent.first_cluster >> 16U) & 0xFFU);
    work[fat_off + 3U] = (uint8_t)((ent.first_cluster >> 24U) & 0x0FU);
    CHECK(fat32_read_file(&fs, "D:\\SUB\\MULTI.BIN", multi_buf, sizeof(multi_buf), &out_sz) == FAT32_ERR_CORRUPT_FAT);
    free(work);

    /* Create tests on one cumulative image, dumped for fsck. */
    uint8_t *cimg = dup_img(img, img_len);
    struct mem_disk cdisk = { cimg, (uint64_t)img_len / FAT32_SECTOR_SIZE };
    struct fat32_fs cfs;
    CHECK(fat32_mount_rw(&cfs, mem_read_sector, mem_write_sector, &cdisk, cdisk.sectors) == FAT32_OK);
    CHECK(cfs.write_sector == mem_write_sector);
    CHECK(cfs.fsinfo_sector != 0xFFFFU);

    const int root_before = root_count_of(&cfs);
    static const char new_data[] = "HADEED NEW FILE\n";
    CHECK(fat32_create_file(&cfs, "D:\\NEW.TXT",
                            (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_OK);
    CHECK(fat32_read_file(&cfs, "D:\\NEW.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == sizeof(new_data) - 1U);
    CHECK(memcmp(small_buf, new_data, out_sz) == 0);
    CHECK(root_count_of(&cfs) == root_before + 1);
    CHECK(fat32_stat(&cfs, "D:\\NEW.TXT", &ent) == FAT32_OK);
    CHECK(ent.size == sizeof(new_data) - 1U);
    CHECK(ent.first_cluster >= 2U);
    CHECK(strcmp(ent.name, "NEW.TXT") == 0);

    const size_t cluster_bytes = (size_t)cfs.sectors_per_cluster * FAT32_SECTOR_SIZE;
    const size_t big_size = (3U * cluster_bytes) + 17U;
    uint8_t *big = (uint8_t *)malloc(big_size);
    uint8_t *big_back = (uint8_t *)malloc(big_size);
    CHECK(big != NULL && big_back != NULL);
    for (size_t i = 0U; i < big_size; ++i) {
        big[i] = (uint8_t)((i * 31U + 7U) & 0xFFU);
    }
    CHECK(fat32_create_file(&cfs, "D:\\BIG.BIN", big, big_size) == FAT32_OK);
    CHECK(fat32_read_file(&cfs, "D:\\BIG.BIN", big_back, big_size, &out_sz) == FAT32_OK);
    CHECK(out_sz == big_size);
    CHECK(memcmp(big, big_back, big_size) == 0);
    CHECK(fat32_stat(&cfs, "D:\\BIG.BIN", &ent) == FAT32_OK);
    CHECK(ent.size == big_size);
    CHECK(ent.first_cluster >= 2U);
    free(big);
    free(big_back);

    static const char inner_data[] = "INNER OK\n";
    CHECK(fat32_create_file(&cfs, "D:\\SUB\\INNER.TXT",
                            (const uint8_t *)inner_data, sizeof(inner_data) - 1U) == FAT32_OK);
    CHECK(fat32_read_file(&cfs, "D:\\SUB\\INNER.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == sizeof(inner_data) - 1U);
    CHECK(memcmp(small_buf, inner_data, out_sz) == 0);

    static const char lower_data[] = "LOWER\n";
    CHECK(fat32_create_file(&cfs, "D:\\new2.txt",
                            (const uint8_t *)lower_data, sizeof(lower_data) - 1U) == FAT32_OK);
    CHECK(fat32_stat(&cfs, "D:\\NEW2.TXT", &ent) == FAT32_OK);
    CHECK(strcmp(ent.name, "NEW2.TXT") == 0);
    CHECK(fat32_read_file(&cfs, "d:/new2.txt", small_buf, sizeof(small_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == sizeof(lower_data) - 1U);
    CHECK(memcmp(small_buf, lower_data, out_sz) == 0);

    CHECK(fat32_create_file(&cfs, "D:\\ZERO.TXT", NULL, 0U) == FAT32_OK);
    CHECK(fat32_stat(&cfs, "D:\\ZERO.TXT", &ent) == FAT32_OK);
    CHECK(ent.size == 0U);
    CHECK(ent.first_cluster == 0U);
    CHECK(fat32_read_file(&cfs, "D:\\ZERO.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == 0U);

    const uint32_t reserved = test_rd16(cimg + 14U);
    const uint32_t num_fats = cimg[16];
    const uint32_t fat_size = test_rd32(cimg + 36U);
    CHECK(num_fats >= 2U);
    CHECK(reserved == cfs.reserved_sectors);
    CHECK(num_fats == cfs.num_fats);
    CHECK(fat_size == cfs.fat_size_sectors);
    for (uint32_t copy = 1U; copy < num_fats; ++copy) {
        const uint8_t *first_fat = cimg + ((size_t)reserved * FAT32_SECTOR_SIZE);
        const uint8_t *other_fat = cimg + ((size_t)(reserved + (copy * fat_size)) * FAT32_SECTOR_SIZE);
        CHECK(memcmp(first_fat, other_fat, (size_t)fat_size * FAT32_SECTOR_SIZE) == 0);
    }

    if (argc == 3) {
        FILE *out = fopen(argv[2], "wb");
        CHECK(out != NULL);
        CHECK(fwrite(cimg, 1U, img_len, out) == img_len);
        CHECK(fclose(out) == 0);
    }
    free(cimg);

    /* Existing name: fresh copy, zero writes, content unchanged. */
    uint8_t *eimg = dup_img(img, img_len);
    struct mem_disk edisk = { eimg, (uint64_t)img_len / FAT32_SECTOR_SIZE };
    struct fat32_fs efs;
    CHECK(fat32_mount_rw(&efs, mem_read_sector, mem_write_sector, &edisk, edisk.sectors) == FAT32_OK);
    uint64_t sum_before = image_checksum(eimg, img_len);
    CHECK(fat32_create_file(&efs, "D:\\HELLO.TXT",
                            (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_ERR_EXISTS);
    CHECK(fat32_create_file(&efs, "D:\\SUB",
                            (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_ERR_EXISTS);
    CHECK(image_checksum(eimg, img_len) == sum_before);
    CHECK(fat32_read_file(&efs, "D:\\HELLO.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_OK);
    CHECK(out_sz == 16U);
    CHECK(memcmp(small_buf, "HADEED FAT32 OK\n", 16U) == 0);
    free(eimg);

    /* Bad names: fresh copy, zero writes, no dirent created. */
    uint8_t *bimg = dup_img(img, img_len);
    struct mem_disk bdisk = { bimg, (uint64_t)img_len / FAT32_SECTOR_SIZE };
    struct fat32_fs bfs;
    CHECK(fat32_mount_rw(&bfs, mem_read_sector, mem_write_sector, &bdisk, bdisk.sectors) == FAT32_OK);
    const int bad_root_before = root_count_of(&bfs);
    sum_before = image_checksum(bimg, img_len);
    static const char *bad_names[] = {
        "longname123.txt", "A B.TXT", ".TXT", "CON.TXT",
        "COM1.TXT", "LPT9", "A.", "A..TXT", "TOOLONG.TXTX"
    };
    for (size_t i = 0U; i < sizeof(bad_names) / sizeof(bad_names[0]); ++i) {
        char path[64];
        CHECK(snprintf(path, sizeof(path), "D:\\%s", bad_names[i]) > 0);
        CHECK(fat32_create_file(&bfs, path,
                                (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_ERR_BAD_NAME);
    }
    CHECK(image_checksum(bimg, img_len) == sum_before);
    CHECK(root_count_of(&bfs) == bad_root_before);
    free(bimg);

    /* Read-only mount: create refused, image byte identical. */
    uint8_t *rimg = dup_img(img, img_len);
    struct mem_disk rdisk = { rimg, (uint64_t)img_len / FAT32_SECTOR_SIZE };
    struct fat32_fs rfs;
    CHECK(fat32_mount(&rfs, mem_read_sector, &rdisk, rdisk.sectors) == FAT32_OK);
    sum_before = image_checksum(rimg, img_len);
    CHECK(fat32_create_file(&rfs, "D:\\NEW.TXT",
                            (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_ERR_READ_ONLY);
    CHECK(image_checksum(rimg, img_len) == sum_before);
    struct fat32_fs null_write_fs;
    CHECK(fat32_mount_rw(&null_write_fs, mem_read_sector, NULL, &rdisk, rdisk.sectors) == FAT32_ERR_ARG);
    free(rimg);

    /* Parent must exist and be a directory: fresh copy, zero writes. */
    uint8_t *pimg = dup_img(img, img_len);
    struct mem_disk pdisk = { pimg, (uint64_t)img_len / FAT32_SECTOR_SIZE };
    struct fat32_fs pfs;
    CHECK(fat32_mount_rw(&pfs, mem_read_sector, mem_write_sector, &pdisk, pdisk.sectors) == FAT32_OK);
    sum_before = image_checksum(pimg, img_len);
    CHECK(fat32_create_file(&pfs, "D:\\NOPE\\X.TXT",
                            (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_ERR_NOT_FOUND);
    CHECK(fat32_create_file(&pfs, "D:\\HELLO.TXT\\X.TXT",
                            (const uint8_t *)new_data, sizeof(new_data) - 1U) == FAT32_ERR_NOT_DIR);
    CHECK(image_checksum(pimg, img_len) == sum_before);
    free(pimg);

    free(img);
    puts("FAT32_HOST_TEST=PASS");
    return 0;
}
