/* Host tests of the FAT32 write path on RAM volumes this file formats, with
 * its own consistency checker and with injected write and flush failures.
 * usage: fat32-write-test [OUT.IMG]  (OUT.IMG is left for fsck.fat) */
#include "fat32.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)
#define SEC FAT32_SECTOR_SIZE
#define CLUSTERS 66500U
#define RESERVED 32U

struct undo { uint64_t lba; uint8_t old[SEC]; };
struct vol {
    uint8_t *data;
    uint64_t sectors, part;
    uint32_t spc, nfats, fatsz;
    uint32_t writes, flushes;
    uint32_t fail_write, fail_flush; /* 1-based; 0 is never */
    int cut;                         /* fail_write and everything after it */
    int torn;                        /* half a failed write lands: 1 first, 2 last */
    int hit;
    uint64_t lowest;
    struct undo *log;
    size_t logged, log_cap;
    int logging;
    int old_tail;                    /* the test put data after an end marker */
    struct fat32_fs fs;
};

static uint32_t rd(const uint8_t *p, unsigned n)
{
    uint32_t v = 0U;
    while (n-- > 0U) v = (v << 8U) | p[n];
    return v;
}
static void wr(uint8_t *p, uint32_t v, unsigned n)
{
    for (unsigned i = 0U; i < n; ++i) p[i] = (uint8_t)(v >> (8U * i));
}

static int vread(void *ctx, uint64_t lba, uint8_t *buf)
{
    const struct vol *v = ctx;
    if (lba >= v->sectors) return -1;
    memcpy(buf, v->data + lba * SEC, SEC);
    return 0;
}
static int vwrite(void *ctx, uint64_t lba, const uint8_t *buf)
{
    struct vol *v = ctx;
    ++v->writes;
    if (v->fail_write && (v->writes == v->fail_write || (v->cut && v->writes > v->fail_write))) {
        v->hit = 1;
        if (!v->torn) return -1;
    }
    CHECK(lba < v->sectors);
    if (lba < v->lowest) v->lowest = lba;
    if (v->logging) {
        if (v->logged == v->log_cap) {
            v->log_cap = v->log_cap ? v->log_cap * 2U : 64U;
            v->log = realloc(v->log, v->log_cap * sizeof(*v->log));
            CHECK(v->log != NULL);
        }
        v->log[v->logged].lba = lba;
        memcpy(v->log[v->logged++].old, v->data + lba * SEC, SEC);
    }
    if (v->torn && v->writes == v->fail_write) {
        const size_t half = v->torn == 1 ? 0U : SEC / 2U;
        memcpy(v->data + lba * SEC + half, buf + half, SEC / 2U);
        return -1;
    }
    memcpy(v->data + lba * SEC, buf, SEC);
    return 0;
}
static int vflush(void *ctx)
{
    struct vol *v = ctx;
    ++v->flushes;
    if (v->cut && v->hit) return -1;
    if (v->fail_flush && v->flushes == v->fail_flush) {
        v->hit = 1;
        return -1;
    }
    return 0;
}
static void undo_all(struct vol *v)
{
    while (v->logged > 0U) {
        --v->logged;
        memcpy(v->data + v->log[v->logged].lba * SEC, v->log[v->logged].old, SEC);
    }
}

static uint8_t *bpb(struct vol *v) { return v->data + v->part * SEC; }
static uint8_t *fat(struct vol *v, uint32_t copy)
{
    return bpb(v) + (RESERVED + (size_t)copy * v->fatsz) * SEC;
}
static uint8_t *clus(struct vol *v, uint32_t c)
{
    return bpb(v) + (RESERVED + (size_t)v->nfats * v->fatsz + (size_t)(c - 2U) * v->spc) * SEC;
}
static uint32_t fat_get(struct vol *v, uint32_t copy, uint32_t c) { return rd(fat(v, copy) + c * 4U, 4U); }
static void fat_put(struct vol *v, uint32_t c, uint32_t raw)
{
    for (uint32_t i = 0U; i < v->nfats; ++i) wr(fat(v, i) + c * 4U, raw, 4U);
}
static uint8_t *fsinfo(struct vol *v) { return bpb(v) + SEC; }

static void format(struct vol *v, uint32_t spc, uint32_t nfats, uint64_t part, uint32_t ext_flags)
{
    memset(v, 0, sizeof(*v));
    v->spc = spc;
    v->nfats = nfats;
    v->part = part;
    v->fatsz = (CLUSTERS + 2U + 127U) / 128U;
    v->lowest = UINT64_MAX;
    const uint32_t total = RESERVED + nfats * v->fatsz + CLUSTERS * spc;
    v->sectors = part + total + 8U; /* 8 sectors past the volume */
    v->data = calloc(v->sectors, SEC);
    CHECK(v->data != NULL);
    if (part != 0U) {
        uint8_t *e = v->data + 446U;
        e[4] = 0x0CU;
        wr(e + 8U, (uint32_t)part, 4U);
        wr(e + 12U, total, 4U);
        v->data[510] = 0x55U;
        v->data[511] = 0xAAU;
    }
    uint8_t *b = bpb(v);
    static const uint8_t jump[] = { 0xEB, 0x58, 0x90, 'M', 'S', 'W', 'I', 'N', '4', '.', '1' };
    memcpy(b, jump, sizeof(jump));
    wr(b + 11, SEC, 2U);
    b[13] = (uint8_t)spc;
    wr(b + 14, RESERVED, 2U);
    b[16] = (uint8_t)nfats;
    b[21] = 0xF8U;
    wr(b + 24, 32U, 2U);
    wr(b + 26, 64U, 2U);
    wr(b + 28, (uint32_t)part, 4U);
    wr(b + 32, total, 4U);
    wr(b + 36, v->fatsz, 4U);
    wr(b + 40, ext_flags, 2U);
    wr(b + 44, 2U, 4U);
    wr(b + 48, 1U, 2U);
    wr(b + 50, 6U, 2U);
    b[64] = 0x80U;
    b[66] = 0x29U;
    memcpy(b + 71, "NO NAME    FAT32   ", 19U);
    b[510] = 0x55U;
    b[511] = 0xAAU;
    memcpy(b + 6U * SEC, b, SEC);
    uint8_t *fi = fsinfo(v);
    wr(fi, 0x41615252U, 4U);
    wr(fi + 484, 0x61417272U, 4U);
    wr(fi + 488, CLUSTERS - 1U, 4U);
    wr(fi + 492, 3U, 4U);
    wr(fi + 508, 0xAA550000U, 4U);
    /* Free clusters hold old data, so a missing zero fill shows. */
    if (spc <= 4U) memset(clus(v, 3U), 0x5A, (size_t)(CLUSTERS - 1U) * spc * SEC);
    fat_put(v, 0U, 0x0FFFFFF8U);
    fat_put(v, 1U, 0x0FFFFFFFU);
    fat_put(v, 2U, 0x0FFFFFFFU);
}
static void mount(struct vol *v)
{
    CHECK(fat32_mount_rw(&v->fs, vread, vwrite, v, v->sectors) == FAT32_OK);
    CHECK(v->fs.write_sector != NULL);
    fat32_set_flush(&v->fs, vflush);
}
static void vfree(struct vol *v) { free(v->data); free(v->log); }

/* ---- consistency checker, written against the format and not fat32.c ----
 * strict: also no lost clusters, equal FATs, exact chain lengths and a right
 * FSInfo count. Not strict: what a power cut may leave. */
static uint8_t used[CLUSTERS + 2U];

static uint32_t walk(struct vol *v, uint32_t c, uint32_t copy)
{
    uint32_t n = 0U;
    for (;;) {
        CHECK(c >= 2U && c < CLUSTERS + 2U);
        CHECK(used[c] == 0U); /* cross link or loop */
        used[c] = 1U;
        ++n;
        c = fat_get(v, copy, c) & 0x0FFFFFFFU;
        CHECK(c != 0U && c != 0x0FFFFFF7U);
        if (c >= 0x0FFFFFF8U) return n;
    }
}
static uint8_t sum11(const uint8_t *n)
{
    uint8_t s = 0U;
    for (unsigned i = 0U; i < 11U; ++i) s = (uint8_t)(((s & 1U) << 7U) + (s >> 1U) + n[i]);
    return s;
}
static void check_dir(struct vol *v, uint32_t first, uint32_t parent, uint32_t copy, int strict)
{
    uint32_t c = first, index = 0U, lfn_left = 0U;
    uint8_t lfn_sum = 0U;
    int ended = 0, lfn_open = 0;
    walk(v, first, copy);
    for (; c < 0x0FFFFFF8U; c = fat_get(v, copy, c) & 0x0FFFFFFFU) {
        for (uint32_t i = 0U; i < v->spc * 16U; ++i, ++index) {
            const uint8_t *e = clus(v, c) + i * 32U;
            /* new directory clusters are zeroed, not only ended */
            if (ended) { CHECK(!strict || v->old_tail || e[0] == 0U); continue; }
            if (e[0] == 0U) { ended = 1; CHECK(!lfn_open || !strict); continue; }
            if (e[0] == 0xE5U) { CHECK(!lfn_open || !strict); lfn_open = 0; continue; }
            if (e[11] == 0x0FU) {
                if (e[0] & 0x40U) { lfn_left = e[0] & 0x1FU; lfn_sum = e[13]; lfn_open = 1; }
                else if (strict) CHECK(lfn_open && (e[0] & 0x1FU) == lfn_left && e[13] == lfn_sum);
                if (lfn_left > 0U) --lfn_left;
                continue;
            }
            if (lfn_open && strict) CHECK(lfn_left == 0U && sum11(e) == lfn_sum);
            lfn_open = 0;
            if (e[11] & 0x08U) continue;
            const uint32_t clu = (rd(e + 20, 2U) << 16U) | rd(e + 26, 2U);
            const uint32_t size = rd(e + 28, 4U);
            if (e[0] == '.') {
                CHECK(first != 2U && index < 2U && (e[11] & 0x10U) && size == 0U);
                CHECK(clu == (index == 0U ? first : parent == 2U ? 0U : parent));
                continue;
            }
            if (first != 2U) CHECK(index >= 2U);
            if (e[11] & 0x10U) {
                CHECK(size == 0U);
                check_dir(v, clu, first, copy, strict);
            } else if (clu == 0U) {
                CHECK(size == 0U);
            } else {
                const uint32_t n = walk(v, clu, copy);
                const uint32_t want = (uint32_t)(((uint64_t)size + v->spc * SEC - 1U) / (v->spc * SEC));
                if (strict) CHECK(n == want);
                else CHECK(n >= want);
            }
        }
    }
}
static void verify(struct vol *v, int strict)
{
    const uint32_t ext = rd(bpb(v) + 40, 2U);
    const uint32_t copy = (ext & 0x80U) ? (ext & 0x0FU) : 0U;
    memset(used, 0, sizeof(used));
    check_dir(v, 2U, 2U, copy, strict);
    for (uint64_t i = v->sectors * SEC - 8U * SEC; i < v->sectors * SEC; ++i) CHECK(v->data[i] == 0U);
    CHECK(memcmp(bpb(v), bpb(v) + 6U * SEC, SEC) == 0);
    if (!strict) return;
    uint32_t free_count = 0U;
    for (uint32_t c = 2U; c < CLUSTERS + 2U; ++c) {
        const uint32_t e = fat_get(v, copy, c) & 0x0FFFFFFFU;
        if (e == 0U) ++free_count;
        else CHECK(used[c] || e == 0x0FFFFFF7U); /* lost cluster */
    }
    if (!(ext & 0x80U) && v->nfats == 2U)
        CHECK(memcmp(fat(v, 0U), fat(v, 1U), (size_t)v->fatsz * SEC) == 0);
    const uint32_t stated = rd(fsinfo(v) + 488, 4U);
    CHECK(stated == 0xFFFFFFFFU || stated == free_count);
}

/* ---- helpers ---- */
static uint8_t pattern[1U << 20U], back[1U << 20U];

static void expect(struct vol *v, const char *path, const uint8_t *want, size_t n)
{
    size_t got = 0U;
    CHECK(fat32_read_file(&v->fs, path, back, sizeof(back), &got) == FAT32_OK);
    CHECK(got == n && memcmp(back, want, n) == 0);
}
static int is_file(struct vol *v, const char *path, const uint8_t *want, size_t n)
{
    size_t got = 0U;
    return fat32_read_file(&v->fs, path, back, sizeof(back), &got) == FAT32_OK &&
           got == n && memcmp(back, want, n) == 0;
}
static int put(struct vol *v, const char *path, const uint8_t *d, size_t n, unsigned flags)
{
    return fat32_write_file(&v->fs, path, 0U, d, n, flags);
}
#define REPLACE (FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC)
#define APPEND  (FAT32_WRITE_CREATE | FAT32_WRITE_APPEND)

static uint32_t entry_cluster(struct vol *v, const char *path)
{
    struct fat32_dirent e;
    CHECK(fat32_stat(&v->fs, path, &e) == FAT32_OK);
    return e.first_cluster;
}

static void test_names(void)
{
    static const char *const good[] = {
        "A", "FILE.TXT", "12345678.123", "$%'-_@~.`!(", "){}^#&", "COM0", "COM10", "LPT", "CONX", "NULL.A" };
    static const char *const bad[] = {
        "", ".", "..", " A", "A B", "A ", "A.", ".A", "A..B", "A.B.C", "123456789", "A.1234",
        "A\"", "A*", "A+", "A,", "A/", "A:", "A;", "A<", "A=", "A>", "A?", "A[", "A\\", "A]", "A|",
        "A\x01", "A\x1f", "A\x7f", "A\x80", "\xe5", "A\tB", "CON", "PRN", "AUX", "NUL", "con.txt",
        "NUL.TXT", "Aux.c", "COM1", "COM9.X", "LPT1", "lpt9.txt" };
    uint8_t s[11];
    for (size_t i = 0U; i < sizeof(good) / sizeof(good[0]); ++i) CHECK(fat32_make_short_name(good[i], s) == FAT32_OK);
    for (size_t i = 0U; i < sizeof(bad) / sizeof(bad[0]); ++i) CHECK(fat32_make_short_name(bad[i], s) == FAT32_ERR_BAD_NAME);
    CHECK(fat32_make_short_name("ab.c", s) == FAT32_OK && memcmp(s, "AB      C  ", 11U) == 0);
    /* every byte value, against the list in the format */
    for (unsigned ch = 1U; ch < 256U; ++ch) {
        const char name[3] = { 'Z', (char)ch, '\0' };
        const int ok = (ch < 0x80U) && ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') || strchr("$%'-_@~`!(){}^#&", (int)ch) != NULL);
        CHECK((fat32_make_short_name(name, s) == FAT32_OK) == ok);
    }
    puts("NAMES=PASS");
}

static void test_bounds(void)
{
    CHECK(fat32_range_ok(100U, 50U, 100U, 50U));
    CHECK(fat32_range_ok(100U, 50U, 149U, 1U));
    CHECK(!fat32_range_ok(100U, 50U, 99U, 1U));
    CHECK(!fat32_range_ok(100U, 50U, 150U, 1U));
    CHECK(!fat32_range_ok(100U, 50U, 149U, 2U));
    CHECK(!fat32_range_ok(100U, 50U, 120U, 0U));
    CHECK(!fat32_range_ok(100U, 50U, 120U, UINT64_MAX));
    CHECK(!fat32_range_ok(UINT64_MAX - 4U, 10U, UINT64_MAX - 3U, 1U));
    CHECK(!fat32_range_ok(0U, 0U, 0U, 1U));
    puts("BOUNDS=PASS");
}

/* A BPB that reads but must not be written stays mounted read-only. */
static void test_gate(void)
{
    struct vol v;
    static const struct { unsigned off, bytes; uint32_t value; int mounts; } cases[] = {
        { 11U, 2U, 1024U, 0 }, { 13U, 1U, 3U, 0 }, { 13U, 1U, 0U, 0 }, { 14U, 2U, 0U, 0 },
        { 16U, 1U, 0U, 0 }, { 17U, 2U, 512U, 0 }, { 22U, 2U, 9U, 0 }, { 36U, 4U, 0U, 0 },
        { 44U, 4U, 1U, 0 }, { 44U, 4U, CLUSTERS + 2U, 0 }, { 32U, 4U, 60000U, 0 },
        { 32U, 4U, 0xFFFFFFFFU, 0 }, { 16U, 1U, 3U, 1 }, { 40U, 2U, 0x82U, 1 },
        { 42U, 2U, 1U, 1 }, { 36U, 4U, 512U, 1 } };
    format(&v, 1U, 2U, 0U, 0U);
    uint8_t save[SEC];
    memcpy(save, bpb(&v), SEC);
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wr(bpb(&v) + cases[i].off, cases[i].value, cases[i].bytes);
        const int rc = fat32_mount_rw(&v.fs, vread, vwrite, &v, v.sectors);
        CHECK((rc == FAT32_OK) == cases[i].mounts);
        if (rc == FAT32_OK) {
            CHECK(v.fs.write_sector == NULL);
            CHECK(put(&v, "A.TXT", pattern, 5U, REPLACE) == FAT32_ERR_READ_ONLY);
            CHECK(fat32_mkdir(&v.fs, "A") == FAT32_ERR_READ_ONLY);
            CHECK(fat32_unlink(&v.fs, "A") == FAT32_ERR_READ_ONLY);
            CHECK(fat32_sync(&v.fs) == FAT32_ERR_READ_ONLY);
        }
        memcpy(bpb(&v), save, SEC);
    }
    CHECK(v.writes == 0U);
    vfree(&v);
    puts("MOUNT_GATE=PASS");
}

static void test_files(uint32_t spc, uint32_t nfats, uint64_t part, uint32_t ext, const char *dump)
{
    struct vol v;
    format(&v, spc, nfats, part, ext);
    mount(&v);
    const size_t cb = (size_t)spc * SEC;
    uint8_t *before_fat = malloc((size_t)v.fatsz * SEC);
    CHECK(before_fat != NULL);
    memcpy(before_fat, fat(&v, 0U), (size_t)v.fatsz * SEC);

    CHECK(put(&v, "ZERO.TXT", NULL, 0U, REPLACE) == FAT32_OK);
    CHECK(entry_cluster(&v, "ZERO.TXT") == 0U);
    expect(&v, "ZERO.TXT", pattern, 0U);
    verify(&v, 1);
    CHECK(fat32_unlink(&v.fs, "ZERO.TXT") == FAT32_OK);
    verify(&v, 1);
    CHECK(fat32_unlink(&v.fs, "ZERO.TXT") == FAT32_ERR_NOT_FOUND);
    CHECK(put(&v, "NONE.TXT", pattern, 1U, 0U) == FAT32_ERR_NOT_FOUND);

    /* sizes around sector and cluster edges, each then appended to */
    const size_t sizes[] = { 1U, SEC - 1U, SEC, SEC + 1U, cb - 1U, cb, cb + 1U, 3U * cb, 4U * cb + 17U };
    const size_t adds[] = { 1U, SEC, cb, 2U * cb + 3U };
    for (size_t i = 0U; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        for (size_t k = 0U; k < sizeof(adds) / sizeof(adds[0]); ++k) {
            CHECK(put(&v, "SIB.BIN", pattern + 5U, 2U * cb + 9U, REPLACE) == FAT32_OK);
            CHECK(put(&v, "F.BIN", pattern, sizes[i], REPLACE) == FAT32_OK);
            expect(&v, "F.BIN", pattern, sizes[i]);
            CHECK(put(&v, "f.bin", pattern + sizes[i], adds[k], APPEND) == FAT32_OK);
            expect(&v, "F.BIN", pattern, sizes[i] + adds[k]);
            expect(&v, "SIB.BIN", pattern + 5U, 2U * cb + 9U);
            verify(&v, 1);
            CHECK(fat32_unlink(&v.fs, "F.BIN") == FAT32_OK);
        }
    }
    /* overwrite shorter and longer; arbitrary offsets; a gap reads as zero */
    CHECK(put(&v, "O.BIN", pattern, 5U * cb, REPLACE) == FAT32_OK);
    CHECK(put(&v, "O.BIN", pattern + 1U, cb + 1U, REPLACE) == FAT32_OK);
    expect(&v, "O.BIN", pattern + 1U, cb + 1U);
    verify(&v, 1);
    CHECK(put(&v, "O.BIN", pattern + 2U, 9U * cb, REPLACE) == FAT32_OK);
    expect(&v, "O.BIN", pattern + 2U, 9U * cb);
    static uint8_t model[1U << 20U];
    memcpy(model, pattern + 2U, 9U * cb);
    size_t len = 9U * cb;
    uint32_t seed = 12345U;
    for (unsigned i = 0U; i < 60U; ++i) {
        seed = seed * 1103515245U + 12345U;
        const size_t off = (seed >> 8U) % (len + 2U * cb);
        seed = seed * 1103515245U + 12345U;
        const size_t n = 1U + (seed >> 8U) % (3U * cb);
        CHECK(fat32_write_file(&v.fs, "O.BIN", off, pattern + i, n, 0U) == FAT32_OK);
        if (off > len) memset(model + len, 0, off - len);
        memcpy(model + off, pattern + i, n);
        if (off + n > len) len = off + n;
        expect(&v, "O.BIN", model, len);
        if (len > 200U * cb) {
            CHECK(put(&v, "O.BIN", model, cb, REPLACE) == FAT32_OK);
            len = cb;
        }
    }
    CHECK(put(&v, "O.BIN", NULL, 0U, REPLACE) == FAT32_OK);
    CHECK(entry_cluster(&v, "O.BIN") == 0U);
    CHECK(put(&v, "O.BIN", pattern, 7U, APPEND) == FAT32_OK);
    expect(&v, "O.BIN", pattern, 7U);
    expect(&v, "SIB.BIN", pattern + 5U, 2U * cb + 9U);
    CHECK(fat32_write_file(&v.fs, "O.BIN", 0xFFFFFFFFULL, pattern, 1U, 0U) == FAT32_ERR_TOO_LARGE);
    verify(&v, 1);

    /* directories */
    CHECK(fat32_mkdir(&v.fs, "D:\\A") == FAT32_OK);
    CHECK(fat32_mkdir(&v.fs, "C:/A/B") == FAT32_OK);
    CHECK(rd(clus(&v, entry_cluster(&v, "A")) + 32U + 26U, 2U) == 0U);
    CHECK(rd(clus(&v, entry_cluster(&v, "A\\B")) + 32U + 26U, 2U) == entry_cluster(&v, "A"));
    CHECK(fat32_mkdir(&v.fs, "a") == FAT32_ERR_EXISTS);
    CHECK(fat32_mkdir(&v.fs, "SIB.BIN") == FAT32_ERR_EXISTS);
    CHECK(fat32_create_file(&v.fs, "A", pattern, 1U) == FAT32_ERR_EXISTS);
    CHECK(fat32_create_file(&v.fs, "sib.bin", pattern, 1U) == FAT32_ERR_EXISTS);
    CHECK(put(&v, "A", pattern, 1U, REPLACE) == FAT32_ERR_IS_DIR);
    CHECK(fat32_unlink(&v.fs, "A") == FAT32_ERR_IS_DIR);
    CHECK(fat32_unlink(&v.fs, "A\\.") == FAT32_ERR_IS_DIR);
    CHECK(fat32_mkdir(&v.fs, "NOPE\\X") == FAT32_ERR_NOT_FOUND);
    CHECK(fat32_mkdir(&v.fs, "SIB.BIN\\X") == FAT32_ERR_NOT_DIR);
    CHECK(fat32_mkdir(&v.fs, "D:\\") == FAT32_ERR_BAD_NAME);
    CHECK(put(&v, "A\\B\\..\\UP.TXT", pattern, 3U, REPLACE) == FAT32_OK);
    expect(&v, "A\\UP.TXT", pattern, 3U);
    CHECK(put(&v, "A\\..\\TOP.TXT", pattern, 4U, REPLACE) == FAT32_OK);
    expect(&v, "TOP.TXT", pattern, 4U);
    char path[64];
    const unsigned many = spc * 16U * 2U + 5U;
    for (unsigned i = 0U; i < many; ++i) {
        snprintf(path, sizeof(path), "A\\B\\N%u.T", i);
        CHECK(put(&v, path, pattern + i, 10U, REPLACE) == FAT32_OK);
    }
    for (unsigned i = 0U; i < many; ++i) {
        snprintf(path, sizeof(path), "A\\B\\N%u.T", i);
        expect(&v, path, pattern + i, 10U);
    }
    verify(&v, 1);
    /* a deleted slot is reused before the end marker */
    struct vol *pv = &v;
    uint8_t *slot = clus(pv, entry_cluster(&v, "A\\B")) + 3U * 32U;
    CHECK(memcmp(slot, "N1      T  ", 11U) == 0);
    CHECK(fat32_unlink(&v.fs, "A\\B\\N1.T") == FAT32_OK && slot[0] == 0xE5U);
    CHECK(put(&v, "A\\B\\REUSE.T", pattern, 2U, REPLACE) == FAT32_OK);
    CHECK(memcmp(slot, "REUSE   T  ", 11U) == 0);
    verify(&v, 1);

    CHECK(v.lowest == part + 1U); /* FSInfo is the only write below the FAT */
    if (ext & 0x80U) {
        const uint32_t idle = 1U - (ext & 0x0FU);
        CHECK(memcmp(before_fat, fat(&v, idle), (size_t)v.fatsz * SEC) == 0);
    }
    free(before_fat);
    if (dump) {
        FILE *f = fopen(dump, "wb");
        CHECK(f != NULL);
        CHECK(fwrite(bpb(&v), SEC, v.sectors - part - 8U, f) == v.sectors - part - 8U && fclose(f) == 0);
    }
    vfree(&v);
    printf("FILES spc=%u fats=%u part=%u ext=%x=PASS\n", spc, nfats, (unsigned)part, ext);
}

static uint32_t root_entry(struct vol *v, uint32_t index, const char *name11, uint8_t attr)
{
    uint8_t *e = clus(v, 2U) + index * 32U;
    memcpy(e, name11, 11U);
    e[11] = attr;
    return index;
}

/* Long name entries in root slots [index, index+n), then the short one. */
static void put_lfn16(struct vol *v, uint32_t index, const uint16_t *lname, uint32_t len, const char *name11, uint32_t cluster, uint32_t size)
{
    const uint32_t n = (len + 12U) / 13U;
    static const uint8_t at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    for (uint32_t i = 0U; i < n; ++i) {
        const uint32_t seq = n - i;
        uint8_t *e = clus(v, 2U) + (index + i) * 32U;
        e[0] = (uint8_t)(seq | (i == 0U ? 0x40U : 0U));
        e[11] = 0x0FU;
        e[13] = sum11((const uint8_t *)name11);
        for (uint32_t k = 0U; k < 13U; ++k) {
            const uint32_t p = (seq - 1U) * 13U + k;
            wr(e + at[k], p < len ? lname[p] : p == len ? 0U : 0xFFFFU, 2U);
        }
    }
    root_entry(v, index + n, name11, 0x20U);
    uint8_t *e = clus(v, 2U) + (index + n) * 32U;
    wr(e + 20, cluster >> 16U, 2U);
    wr(e + 26, cluster & 0xFFFFU, 2U);
    wr(e + 28, size, 4U);
}

static void put_lfn(struct vol *v, uint32_t index, const char *lname, const char *name11, uint32_t cluster, uint32_t size)
{
    uint16_t wide[256];
    const uint32_t len = (uint32_t)strlen(lname);
    CHECK(len < 256U);
    for (uint32_t i = 0U; i < len; ++i) wide[i] = (uint8_t)lname[i];
    put_lfn16(v, index, wide, len, name11, cluster, size);
}

struct seen { char name[8][FAT32_MAX_NAME]; unsigned count; };
static int see(const struct fat32_dirent *entry, void *user)
{
    struct seen *s = user;
    CHECK(s->count < 8U);
    strcpy(s->name[s->count++], entry->name);
    return 0;
}

/* What the reader makes of names and clusters other systems wrote. */
static void test_reading(void)
{
    static const uint16_t one[] = { 0x0633, 0x0644, 0x0627, 0x0645, '.', 't', 'x', 't' };
    static const uint16_t two[] = { 0x0643, 0x062A, 0x0627, 0x0628, '.', 't', 'x', 't' };
    static const uint16_t face[] = { 0xD83D, 0xDE00, 0x20AC, 'a' }, half[] = { 'a', 0xD83D, 'b' };
    static const char one8[] = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85.txt", two8[] = "\xD9\x83\xD8\xAA\xD8\xA7\xD8\xA8.txt";
    uint16_t wide[255];
    uint8_t buf[SEC];
    size_t n = 0U;
    struct vol v;
    struct seen s = { .count = 0U };
    for (unsigned i = 0U; i < 255U; ++i) wide[i] = 0x0633U;
    format(&v, 1U, 2U, 2048U, 0U);
    for (uint32_t c = 3U; c < 9U; ++c) {
        fat_put(&v, c, 0x0FFFFFFFU);
        clus(&v, c)[0] = (uint8_t)('0' + c);
    }
    put_lfn16(&v, 0U, one, 8U, "ONE~1   TXT", 3U, 1U);
    put_lfn16(&v, 2U, two, 8U, "TWO~1   TXT", 4U, 1U);
    put_lfn16(&v, 4U, face, 4U, "FACE~1     ", 5U, 1U);
    put_lfn16(&v, 6U, half, 3U, "HALF~1     ", 6U, 1U);
    fat_put(&v, 2U, 9U);
    fat_put(&v, 9U, 10U);
    fat_put(&v, 10U, 0x0FFFFFFFU);
    wr(fsinfo(&v) + 488, 0xFFFFFFFFU, 4U);
    mount(&v);
    CHECK(fat32_list_dir(&v.fs, "D:\\", see, &s) == FAT32_OK);
    CHECK(s.count == 4U && !strcmp(s.name[0], one8) && !strcmp(s.name[1], two8));
    CHECK(!strcmp(s.name[2], "\xF0\x9F\x98\x80\xE2\x82\xAC" "a") && !strcmp(s.name[3], "HALF~1"));
    /* Each opens by its own name and by its 8.3 name. */
    CHECK(fat32_read_file(&v.fs, one8, buf, sizeof buf, &n) == FAT32_OK && n == 1U && buf[0] == '3');
    CHECK(fat32_read_file(&v.fs, two8, buf, sizeof buf, &n) == FAT32_OK && n == 1U && buf[0] == '4');
    CHECK(fat32_read_file(&v.fs, "two~1.txt", buf, sizeof buf, &n) == FAT32_OK && buf[0] == '4');
    CHECK(fat32_read_file(&v.fs, "????.txt", buf, sizeof buf, &n) == FAT32_ERR_NOT_FOUND);
    CHECK(fat32_read_file(&v.fs, "half~1", buf, sizeof buf, &n) == FAT32_OK && buf[0] == '6');
    vfree(&v);

    /* 255 characters of two bytes each do not fit: the 8.3 name stands in. */
    format(&v, 8U, 2U, 0U, 0U);
    put_lfn16(&v, 0U, wide, 255U, "LONG~1  TXT", 0U, 0U);
    mount(&v);
    s.count = 0U;
    CHECK(fat32_list_dir(&v.fs, "", see, &s) == FAT32_OK && s.count == 1U && !strcmp(s.name[0], "LONG~1.TXT"));
    vfree(&v);

    /* First clusters past the end of the volume are refused before any read:
     * the disk goes on after the partition, and that data is not the file's. */
    static const uint32_t outside[] = { CLUSTERS + 2U, CLUSTERS + 3U, 0x0FFFFFF0U, 1U, 0xFFFFFFFFU };
    for (unsigned i = 0U; i < sizeof outside / sizeof outside[0]; ++i) {
        format(&v, 1U, 2U, 2048U, 0U);
        put_lfn(&v, 0U, "stray", "STRAY      ", outside[i], 28U);
        put_lfn(&v, 2U, "straydir", "STRAYDIR   ", outside[i], 0U);
        clus(&v, 2U)[3U * 32U + 11U] = FAT32_ATTR_DIRECTORY;
        mount(&v);
        s.count = 0U;
        CHECK(fat32_read_file(&v.fs, "stray", buf, sizeof buf, &n) == FAT32_ERR_CORRUPT_FAT && n == 0U);
        CHECK(fat32_list_dir(&v.fs, "straydir", see, &s) == FAT32_ERR_CORRUPT_FAT && s.count == 0U);
        vfree(&v);
    }
}

static void test_special(void)
{
    struct vol v;
    /* LFN run across a sector edge: entries 14..17 with 16 per sector */
    format(&v, 2U, 2U, 0U, 0U);
    for (uint32_t i = 0U; i < 14U; ++i) {
        char n[12];
        snprintf(n, sizeof(n), "P%02u     TXT", i);
        root_entry(&v, i, n, 0x20U);
    }
    fat_put(&v, 3U, 4U);
    fat_put(&v, 4U, 0x0FFFFFFFU);
    put_lfn(&v, 14U, "A long file name with spaces.text", "ALONGF~1TEX", 3U, 1500U);
    root_entry(&v, 18U, "LABEL      ", 0x08U);
    root_entry(&v, 19U, "LOCKED  TXT", 0x21U);
    wr(fsinfo(&v) + 488, CLUSTERS - 3U, 4U);
    mount(&v);
    verify(&v, 1);
    CHECK(fat32_create_file(&v.fs, "ALONGF~1.TEX", pattern, 1U) == FAT32_ERR_EXISTS);
    CHECK(fat32_unlink(&v.fs, "LABEL") == FAT32_ERR_READ_ONLY);
    CHECK(fat32_mkdir(&v.fs, "LABEL") == FAT32_ERR_EXISTS);
    CHECK(fat32_unlink(&v.fs, "LOCKED.TXT") == FAT32_ERR_READ_ONLY);
    CHECK(put(&v, "LOCKED.TXT", pattern, 1U, REPLACE) == FAT32_ERR_READ_ONLY);
    CHECK(fat32_unlink(&v.fs, "A?") == FAT32_ERR_BAD_NAME);
    CHECK(v.writes == 0U);
    CHECK(put(&v, "a LONG file name with spaces.text", pattern, 3U, FAT32_WRITE_APPEND) == FAT32_OK);
    verify(&v, 1);
    v.logging = 1;
    for (uint32_t n = 1U;; ++n) { /* each failed write of the unlink */
        v.writes = 0U; v.fail_write = n; v.hit = 0;
        const int rc = fat32_unlink(&v.fs, "A long file name with spaces.text");
        verify(&v, 1);
        CHECK((rc == FAT32_OK) == (n > 2U));
        const int hit = v.hit;
        if (!hit) break;
        undo_all(&v);
        verify(&v, 1);
    }
    v.fail_write = 0U;
    for (uint32_t i = 14U; i < 18U; ++i) CHECK(clus(&v, 2U)[i * 32U] == 0xE5U);
    CHECK((fat_get(&v, 0U, 3U) | fat_get(&v, 0U, 4U)) == 0U);
    vfree(&v);

    /* reserved bits, bad clusters, wrap and unknown FSInfo values */
    format(&v, 1U, 2U, 0U, 0U);
    for (uint32_t c = 3U; c < CLUSTERS + 2U; ++c) fat_put(&v, c, 0xA0000000U);
    fat_put(&v, CLUSTERS, 0x0FFFFFF7U);
    fat_put(&v, 4U, 0x0FFFFFF7U);
    wr(fsinfo(&v) + 488, CLUSTERS - 3U, 4U);
    wr(fsinfo(&v) + 492, CLUSTERS - 1U, 4U);
    mount(&v);
    CHECK(put(&v, "WRAP.BIN", pattern, 5U * SEC, REPLACE) == FAT32_OK);
    CHECK(entry_cluster(&v, "WRAP.BIN") == CLUSTERS - 1U);
    CHECK(fat_get(&v, 0U, CLUSTERS - 1U) == (0xA0000000U | (CLUSTERS + 1U)));
    CHECK(fat_get(&v, 1U, CLUSTERS + 1U) == 0xA0000003U);
    CHECK(fat_get(&v, 0U, 3U) == 0xA0000005U && fat_get(&v, 0U, 5U) == 0xA0000006U);
    CHECK(fat_get(&v, 0U, 6U) == 0xAFFFFFFFU && fat_get(&v, 0U, 4U) == 0x0FFFFFF7U);
    expect(&v, "WRAP.BIN", pattern, 5U * SEC);
    verify(&v, 1);
    CHECK(fat32_unlink(&v.fs, "WRAP.BIN") == FAT32_OK);
    CHECK(fat_get(&v, 1U, 6U) == 0xA0000000U);
    verify(&v, 1);
    wr(fsinfo(&v) + 488, 0xFFFFFFFFU, 4U);
    wr(fsinfo(&v) + 492, 0xFFFFFFFFU, 4U);
    CHECK(put(&v, "U.BIN", pattern, 600U, REPLACE) == FAT32_OK);
    CHECK(rd(fsinfo(&v) + 488, 4U) == 0xFFFFFFFFU);
    wr(fsinfo(&v) + 488, 1U, 4U); /* too small: must not underflow */
    CHECK(put(&v, "U2.BIN", pattern, 600U, REPLACE) == FAT32_OK);
    CHECK(rd(fsinfo(&v) + 488, 4U) == 0xFFFFFFFFU);
    verify(&v, 1);
    uint8_t fi[SEC];
    fsinfo(&v)[484] = 0U; /* a damaged FSInfo is never written */
    memcpy(fi, fsinfo(&v), SEC);
    CHECK(put(&v, "U3.BIN", pattern, 600U, REPLACE) == FAT32_OK);
    CHECK(memcmp(fi, fsinfo(&v), SEC) == 0);
    vfree(&v);

    /* loops: a two-cluster loop and a tail that points back */
    for (uint32_t back_to = 3U; back_to <= 6U; ++back_to) {
        format(&v, 1U, 2U, 0U, 0U);
        for (uint32_t c = 3U; c < 7U; ++c) fat_put(&v, c, c + 1U);
        fat_put(&v, 7U, back_to);
        root_entry(&v, 0U, "LOOP    BIN", 0x20U);
        wr(clus(&v, 2U) + 26, 3U, 2U);
        wr(clus(&v, 2U) + 28, 2000U, 4U);
        mount(&v);
        CHECK(fat32_unlink(&v.fs, "LOOP.BIN") == FAT32_ERR_CORRUPT_FAT);
        CHECK(put(&v, "LOOP.BIN", pattern, 9U, APPEND) == FAT32_ERR_CORRUPT_FAT);
        CHECK(put(&v, "LOOP.BIN", pattern, 9U, REPLACE) == FAT32_ERR_CORRUPT_FAT);
        CHECK(v.writes == 0U);
        vfree(&v);
    }

    /* a full volume: no write is started, and freed space is usable again */
    format(&v, 1U, 2U, 0U, 0U);
    for (uint32_t c = 6U; c < CLUSTERS + 2U; ++c) fat_put(&v, c, 0x0FFFFFF7U);
    wr(fsinfo(&v) + 488, 3U, 4U);
    mount(&v);
    CHECK(put(&v, "BIG.BIN", pattern, 4U * SEC, REPLACE) == FAT32_ERR_NO_SPACE && v.writes == 0U);
    CHECK(put(&v, "OK.BIN", pattern, 3U * SEC, REPLACE) == FAT32_OK);
    CHECK(put(&v, "OK.BIN", pattern, 1U, APPEND) == FAT32_ERR_NO_SPACE);
    CHECK(fat32_mkdir(&v.fs, "D") == FAT32_ERR_NO_SPACE);
    verify(&v, 1);
    CHECK(fat32_unlink(&v.fs, "OK.BIN") == FAT32_OK);
    CHECK(fat32_mkdir(&v.fs, "D") == FAT32_OK);
    verify(&v, 1);

    /* garbage after the end marker, which then moves into that sector */
    vfree(&v);
    format(&v, 2U, 2U, 0U, 0U);
    memset(clus(&v, 2U) + SEC, 0x41, 64U);
    v.old_tail = 1;
    mount(&v);
    for (unsigned i = 0U; i < 16U; ++i) {
        char n[8];
        snprintf(n, sizeof(n), "G%u", i);
        CHECK(put(&v, n, NULL, 0U, REPLACE) == FAT32_OK);
        verify(&v, 1);
    }
    CHECK(clus(&v, 2U)[SEC] == 0U);
    vfree(&v);
    puts("SPECIAL=PASS");
}

/* ---- failures ---- */
enum op { OP_CREATE, OP_CREATE_GROW, OP_MKDIR, OP_MKDIR_GROW, OP_EXTEND, OP_EXTEND_EMPTY, OP_REPLACE, OP_UNLINK, OP_COUNT };
static const char *const op_name[] = {
    "create", "create_grow", "mkdir", "mkdir_grow", "extend", "extend_empty", "replace", "unlink" };

static int run_op(struct vol *v, enum op op)
{
    switch (op) {
    case OP_CREATE: return put(v, "NEW.BIN", pattern, 3U * SEC + 5U, REPLACE);
    case OP_CREATE_GROW: return put(v, "FULL\\NEW.BIN", pattern, 3U * SEC + 5U, REPLACE);
    case OP_MKDIR: return fat32_mkdir(&v->fs, "SUB\\NEW");
    case OP_MKDIR_GROW: return fat32_mkdir(&v->fs, "FULL\\NEW");
    case OP_EXTEND: return put(v, "OLD.BIN", pattern + 1000U, 3U * SEC, APPEND);
    case OP_EXTEND_EMPTY: return put(v, "EMPTY.BIN", pattern, 3U * SEC, APPEND);
    case OP_REPLACE: return put(v, "OLD.BIN", pattern + 7U, 4U * SEC, REPLACE);
    default: return fat32_unlink(&v->fs, "OLD.BIN");
    }
}
static int count_cb(const struct fat32_dirent *e, void *user) { (void)e; ++*(int *)user; return 0; }

static void setup(struct vol *v, uint32_t spc)
{
    char path[32];
    format(v, spc, 2U, 63U, 0U);
    mount(v);
    CHECK(put(v, "OLD.BIN", pattern, 1000U, REPLACE) == FAT32_OK);
    CHECK(put(v, "SIB.BIN", pattern + 9U, 1700U, REPLACE) == FAT32_OK);
    CHECK(put(v, "EMPTY.BIN", NULL, 0U, REPLACE) == FAT32_OK);
    CHECK(fat32_mkdir(&v->fs, "SUB") == FAT32_OK);
    CHECK(fat32_mkdir(&v->fs, "FULL") == FAT32_OK);
    for (unsigned i = 0U; i < spc * 16U - 2U; ++i) {
        snprintf(path, sizeof(path), "FULL\\F%u", i);
        CHECK(put(v, path, NULL, 0U, REPLACE) == FAT32_OK);
    }
    verify(v, 1);
    v->logging = 1;
}

static void test_faults(uint32_t spc)
{
    struct vol v;
    setup(&v, spc);
    const size_t meta = (RESERVED + 2U * (size_t)v.fatsz) * SEC;
    uint8_t *meta0 = malloc(meta);
    CHECK(meta0 != NULL);
    memcpy(meta0, bpb(&v), meta);
    unsigned total = 0U;
    for (int op = 0; op < OP_COUNT; ++op) {
        /* mode 0: one write fails; 1: one flush fails; 2: power cut;
         * 3, 4: one write fails after its first or last half landed */
        for (int mode = 0; mode < 5; ++mode) {
            for (uint32_t n = 1U;; ++n) {
                v.writes = v.flushes = 0U;
                v.hit = 0;
                v.cut = mode == 2;
                v.torn = mode > 2 ? mode - 2 : 0;
                v.fail_write = mode == 1 ? 0U : n;
                v.fail_flush = mode == 1 ? n : 0U;
                const int rc = run_op(&v, (enum op)op);
                const int hit = v.hit;
                v.fail_write = v.fail_flush = 0U;
                v.cut = v.torn = 0;
                if (!hit) CHECK(rc == FAT32_OK);
                if (mode == 2 && hit) CHECK(rc != FAT32_OK);
                verify(&v, mode != 2);
                if (rc != FAT32_OK && (mode == 0 || mode > 2)) {
                    CHECK(memcmp(meta0, bpb(&v), meta) == 0); /* both FATs and FSInfo */
                }
                expect(&v, "SIB.BIN", pattern + 9U, 1700U);
                struct fat32_dirent e;
                int listed = 0;
                CHECK(fat32_list_dir(&v.fs, "\\", count_cb, &listed) == FAT32_OK);
                const int old_ok = is_file(&v, "OLD.BIN", pattern, 1000U);
                switch ((enum op)op) {
                case OP_CREATE:
                    CHECK(fat32_stat(&v.fs, "NEW.BIN", &e) == FAT32_ERR_NOT_FOUND ||
                          is_file(&v, "NEW.BIN", pattern, 3U * SEC + 5U));
                    CHECK(old_ok);
                    break;
                case OP_CREATE_GROW:
                    CHECK(fat32_stat(&v.fs, "FULL\\NEW.BIN", &e) == FAT32_ERR_NOT_FOUND ||
                          is_file(&v, "FULL\\NEW.BIN", pattern, 3U * SEC + 5U));
                    break;
                case OP_EXTEND: {
                    static uint8_t want[4096];
                    memcpy(want, pattern, 1000U + 3U * SEC);
                    CHECK(old_ok || is_file(&v, "OLD.BIN", want, 1000U + 3U * SEC));
                    break;
                }
                case OP_REPLACE: CHECK(old_ok || is_file(&v, "OLD.BIN", pattern + 7U, 4U * SEC)); break;
                case OP_UNLINK: CHECK(old_ok || fat32_stat(&v.fs, "OLD.BIN", &e) == FAT32_ERR_NOT_FOUND); break;
                default: CHECK(old_ok); break;
                }
                undo_all(&v);
                CHECK(memcmp(meta0, bpb(&v), meta) == 0);
                if (!hit) break;
                ++total;
            }
        }
        printf("FAULTS spc=%u %s=PASS\n", spc, op_name[op]);
    }
    printf("FAULT_POINTS spc=%u %u\n", spc, total);
    free(meta0);
    vfree(&v);
}

static void test_rmdir_rename_stream(void)
{
    struct vol v;
    struct fat32_dirent e;
    format(&v, 8U, 2U, 0U, 0U);
    mount(&v);

    /* Create dirs and files, test rename (same dir & cross dir) and rmdir. */
    CHECK(fat32_mkdir(&v.fs, "DIRA") == FAT32_OK);
    CHECK(fat32_mkdir(&v.fs, "DIRB") == FAT32_OK);
    CHECK(fat32_create_file(&v.fs, "DIRA\\ONE.TXT", (const uint8_t *)"hello-hadeed", 12U) == FAT32_OK);
    /* Non-empty rmdir must fail. */
    CHECK(fat32_rmdir(&v.fs, "DIRA") == FAT32_ERR_NOT_EMPTY);
    /* Same-directory rename. */
    CHECK(fat32_rename(&v.fs, "DIRA\\ONE.TXT", "DIRA\\TWO.TXT") == FAT32_OK);
    CHECK(fat32_stat(&v.fs, "DIRA\\ONE.TXT", &e) == FAT32_ERR_NOT_FOUND);
    CHECK(is_file(&v, "DIRA\\TWO.TXT", (const uint8_t *)"hello-hadeed", 12U));
    /* Cross-directory file move. */
    CHECK(fat32_rename(&v.fs, "DIRA\\TWO.TXT", "DIRB\\MOVED.TXT") == FAT32_OK);
    CHECK(fat32_stat(&v.fs, "DIRA\\TWO.TXT", &e) == FAT32_ERR_NOT_FOUND);
    CHECK(is_file(&v, "DIRB\\MOVED.TXT", (const uint8_t *)"hello-hadeed", 12U));
    /* Now DIRA is empty; rmdir must succeed and reclaim its cluster. */
    CHECK(fat32_rmdir(&v.fs, "DIRA") == FAT32_OK);
    CHECK(fat32_stat(&v.fs, "DIRA", &e) == FAT32_ERR_NOT_FOUND);
    /* Directory rename + cycle rejection. */
    CHECK(fat32_mkdir(&v.fs, "DIRB\\SUB") == FAT32_OK);
    CHECK(fat32_rename(&v.fs, "DIRB", "DIRB\\SUB\\LOOP") == FAT32_ERR_ARG);
    CHECK(fat32_rename(&v.fs, "DIRB\\SUB", "SUBROOT") == FAT32_OK);
    CHECK(fat32_rmdir(&v.fs, "SUBROOT") == FAT32_OK);
    CHECK(fat32_unlink(&v.fs, "DIRB\\MOVED.TXT") == FAT32_OK);
    CHECK(fat32_rmdir(&v.fs, "DIRB") == FAT32_OK);

    /* Streaming write + fat32_read_file_at across > 128 KiB (multiple clusters). */
    enum { BIG_SZ = 131072 + 777 };
    uint8_t *big = (uint8_t *)malloc(BIG_SZ);
    CHECK(big != NULL);
    for (size_t i = 0U; i < BIG_SZ; ++i) big[i] = (uint8_t)((i * 131U + 17U) & 0xFFU);
    CHECK(fat32_write_file(&v.fs, "STREAM.BIN", 0ULL, big, BIG_SZ,
                           FAT32_WRITE_CREATE | FAT32_WRITE_TRUNC) == FAT32_OK);
    uint8_t chunk[4099];
    size_t pos = 0U;
    while (pos < BIG_SZ) {
        size_t got = 0U;
        CHECK(fat32_read_file_at(&v.fs, "STREAM.BIN", pos, chunk, sizeof(chunk), &got) == FAT32_OK);
        CHECK(got > 0U && pos + got <= BIG_SZ);
        CHECK(memcmp(chunk, big + pos, got) == 0);
        pos += got;
    }
    size_t eof_got = 99U;
    CHECK(fat32_read_file_at(&v.fs, "STREAM.BIN", BIG_SZ, chunk, sizeof(chunk), &eof_got) == FAT32_OK && eof_got == 0U);
    free(big);
    vfree(&v);
    puts("RMDIR_RENAME_STREAM=PASS");
}

int main(int argc, char **argv)
{
    uint32_t x = 2463534242U;
    for (size_t i = 0U; i < sizeof(pattern); ++i) {
        x ^= x << 13U; x ^= x >> 17U; x ^= x << 5U;
        pattern[i] = (uint8_t)x;
    }
    test_names();
    test_bounds();
    test_gate();
    test_files(1U, 2U, 0U, 0U, argc > 1 ? argv[1] : NULL);
    test_files(2U, 2U, 2048U, 0U, NULL);
    test_files(8U, 1U, 63U, 0U, NULL);
    test_files(1U, 2U, 0U, 0x81U, NULL);
    test_reading();
    test_special();
    test_rmdir_rename_stream();
    test_faults(1U);
    test_faults(4U);
    puts("FAT32_WRITE_TEST=PASS");
    return 0;
}
