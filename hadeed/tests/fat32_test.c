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

static int count_cb(const struct fat32_dirent *entry, void *user)
{
    (void)entry;
    int *count = (int *)user;
    ++(*count);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s FAT32_IMG\n", argv[0]);
        return 2;
    }

    FILE *f = fopen(argv[1], "rb");
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    const long sz = ftell(f);
    CHECK(sz > 0 && (sz % FAT32_SECTOR_SIZE) == 0);
    rewind(f);

    uint8_t *img = (uint8_t *)malloc((size_t)sz);
    CHECK(img != NULL);
    CHECK(fread(img, 1U, (size_t)sz, f) == (size_t)sz);
    fclose(f);

    struct mem_disk disk = { img, (uint64_t)sz / FAT32_SECTOR_SIZE };
    struct fat32_fs fs;
    CHECK(fat32_mount(&fs, mem_read_sector, &disk, disk.sectors) == FAT32_OK);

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

    /* Fail-closed checks */
    CHECK(fat32_read_file(&fs, "D:\\MISSING.TXT", small_buf, sizeof(small_buf), &out_sz) == FAT32_ERR_NOT_FOUND);
    CHECK(fat32_read_file(&fs, "D:\\SUB", small_buf, sizeof(small_buf), &out_sz) == FAT32_ERR_IS_DIR);
    CHECK(fat32_read_file(&fs, "D:\\SUB\\MULTI.BIN", small_buf, 8U, &out_sz) == FAT32_ERR_TOO_LARGE);

    /* Corrupt boot signature -> fail closed */
    uint8_t saved0 = img[510];
    img[510] = 0x00U;
    struct fat32_fs bad_fs;
    CHECK(fat32_mount(&bad_fs, mem_read_sector, &disk, disk.sectors) == FAT32_ERR_BAD_FS);
    img[510] = saved0;

    /* Corrupt cyclic FAT chain on MULTI.BIN first cluster -> FAT32_ERR_CORRUPT_FAT */
    struct fat32_dirent ent;
    CHECK(fat32_stat(&fs, "D:\\SUB\\MULTI.BIN", &ent) == FAT32_OK);
    const uint64_t fat_off = (fs.fat_start_lba * FAT32_SECTOR_SIZE) + ((uint64_t)ent.first_cluster * 4ULL);
    img[fat_off + 0U] = (uint8_t)(ent.first_cluster & 0xFFU);
    img[fat_off + 1U] = (uint8_t)((ent.first_cluster >> 8U) & 0xFFU);
    img[fat_off + 2U] = (uint8_t)((ent.first_cluster >> 16U) & 0xFFU);
    img[fat_off + 3U] = (uint8_t)((ent.first_cluster >> 24U) & 0x0FU);
    CHECK(fat32_read_file(&fs, "D:\\SUB\\MULTI.BIN", multi_buf, sizeof(multi_buf), &out_sz) == FAT32_ERR_CORRUPT_FAT);

    free(img);
    puts("FAT32_HOST_TEST=PASS");
    return 0;
}
