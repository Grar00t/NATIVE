/* Host verification harness for freestanding g4_engine.{h,c}.
 * Supports:
 *   1) Zero-download unit check (default, runs in <0.1s under ASan+UBSan).
 *   2) Full 60-layer parity run against a real G4Q1 file (--q4 FILE --vocab G4V).
 * Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#define _POSIX_C_SOURCE 200809L
#include "g4_engine.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct fd_disk {
    int fd;
    uint64_t size;
};

static int fd_read_sectors(void *user, uint64_t lba, uint32_t sectors, void *buf)
{
    const struct fd_disk *d = (const struct fd_disk *)user;
    const uint64_t off = lba * 512ULL;
    size_t want = (size_t)sectors * 512U;
    uint8_t *dst = (uint8_t *)buf;
    if (off >= d->size) return -1;
    if (want > d->size - off) {
        size_t avail = (size_t)(d->size - off);
        memset(dst + avail, 0, want - avail);
        want = avail;
    }
    while (want > 0U) {
        ssize_t n = pread(d->fd, dst, want, (off_t)(d->size - (d->size - off) + (size_t)(dst - (uint8_t *)buf)));
        if (n <= 0) return -2;
        dst += (size_t)n;
        want -= (size_t)n;
    }
    return 0;
}

struct pth_arg {
    q4_range_fn fn;
    void *fn_ctx;
    uint64_t begin;
    uint64_t end;
    uint32_t wid;
};

static void *pth_entry(void *p)
{
    const struct pth_arg *a = (const struct pth_arg *)p;
    if (a->begin < a->end) a->fn(a->fn_ctx, a->begin, a->end, a->wid);
    return NULL;
}

static void host_parallel_dispatch(void *user, uint64_t count, uint32_t max_workers,
                                   q4_range_fn fn, void *fn_ctx)
{
    (void)user;
    uint32_t active = max_workers;
    if (active > 16U) active = 16U;
    if (count < active) active = (uint32_t)count;
    if (active <= 1U) {
        fn(fn_ctx, 0ULL, count, 0U);
        return;
    }
    pthread_t tids[16];
    struct pth_arg args[16];
    for (uint32_t w = 1U; w < active; ++w) {
        args[w].fn = fn;
        args[w].fn_ctx = fn_ctx;
        args[w].begin = (count * w) / active;
        args[w].end = (count * (w + 1U)) / active;
        args[w].wid = w;
        pthread_create(&tids[w], NULL, pth_entry, &args[w]);
    }
    fn(fn_ctx, 0ULL, count / active, 0U);
    for (uint32_t w = 1U; w < active; ++w) {
        pthread_join(tids[w], NULL);
    }
}

static void print_vocab_token(const uint8_t *vbuf, size_t vsz, uint32_t id)
{
    if (!vbuf || vsz < 16U) return;
    uint32_t magic, count;
    memcpy(&magic, vbuf, 4);
    memcpy(&count, vbuf + 8, 4);
    if (magic != 0x31563447U || id >= count) return;
    const size_t table_off = 16U + (size_t)id * 8U;
    if (table_off + 8U > vsz) return;
    uint32_t off, len;
    memcpy(&off, vbuf + table_off, 4);
    memcpy(&len, vbuf + table_off + 4, 4);
    const size_t str_base = 16U + (size_t)count * 8U;
    if (str_base + off + len > vsz) return;
    fwrite(vbuf + str_base + off, 1, len, stdout);
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void on_progress(void *user, uint32_t pos, uint32_t layer, uint32_t n_layers)
{
    (void)user;
    if (layer == 0U || layer == 29U || layer + 1U == n_layers) {
        fprintf(stderr, "  [pos=%u layer %u/%u]\n", pos, layer + 1U, n_layers);
    }
}

struct mock_disk {
    uint8_t hdr[4096];
    int fail_io;
};

static void mock_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void mock_wr64(uint8_t *p, uint64_t v)
{
    mock_wr32(p, (uint32_t)(v & 0xffffffffUL));
    mock_wr32(p + 4, (uint32_t)(v >> 32));
}

static int mock_read_sectors(void *user, uint64_t lba, uint32_t sectors, void *buf)
{
    const struct mock_disk *m = (const struct mock_disk *)user;
    if (m->fail_io) return -1;
    if (lba == 0ULL && sectors == 8U) {
        memcpy(buf, m->hdr, 4096U);
        return 0;
    }
    memset(buf, 0, (size_t)sectors * 512U);
    return 0;
}

static void build_valid_mock_hdr(uint8_t hdr[4096], uint32_t hidden_dim, uint64_t file_bytes)
{
    memset(hdr, 0, 4096U);
    mock_wr32(hdr + 0, G4Q1_MAGIC_U32);
    mock_wr32(hdr + 4, G4Q1_VERSION);
    mock_wr32(hdr + 8, 4096U);
    mock_wr32(hdr + 12, G4Q1_GROUP_SIZE);
    mock_wr32(hdr + 16, 1U); /* 1 layer */
    mock_wr32(hdr + 20, hidden_dim);
    mock_wr64(hdr + 24, 16384ULL);          /* embed_offset */
    mock_wr64(hdr + 32, file_bytes - 16384ULL); /* embed_bytes */
    mock_wr64(hdr + 40, 12288ULL);          /* final_norm_offset */
    mock_wr64(hdr + 48, file_bytes);        /* file_bytes */
    /* layer[0]: offset=4096, size=8192, flags=2 (sliding) */
    mock_wr64(hdr + 56, 4096ULL);
    mock_wr64(hdr + 64, 8192ULL);
    mock_wr64(hdr + 72, 2ULL);
}

static int run_unit_checks(void)
{
    struct g4q1_header hdr;
    struct mock_disk m;
    const uint64_t fbytes = 65536ULL;

    /* 1. Null and undersized disk controls */
    if (g4_probe_header(NULL, NULL, 4096ULL, &hdr) == NULL) return 1;
    build_valid_mock_hdr(m.hdr, G4_HIDDEN_DIM, fbytes);
    m.fail_io = 0;
    if (g4_probe_header(mock_read_sectors, &m, 2048ULL, &hdr) == NULL) return 2;

    /* 2. Exact-size, oversized raw-partition, and saturated UINT64_MAX disk acceptance */
    if (g4_probe_header(mock_read_sectors, &m, fbytes, &hdr) != NULL) return 3;
    if (hdr.n_layers != 1U || hdr.hidden_dim != G4_HIDDEN_DIM || hdr.file_bytes != fbytes) return 4;
    if (g4_probe_header(mock_read_sectors, &m, fbytes + 1048576ULL, &hdr) != NULL) return 5;
    if (g4_probe_header(mock_read_sectors, &m, UINT64_MAX, &hdr) != NULL) return 14;

    /* 3. Negative controls: file_bytes > disk, bad magic, wrong hidden_dim, I/O error */
    if (g4_probe_header(mock_read_sectors, &m, fbytes - 512ULL, &hdr) == NULL) return 6;
    m.hdr[0] = 'X';
    if (g4_probe_header(mock_read_sectors, &m, fbytes, &hdr) == NULL) return 7;
    build_valid_mock_hdr(m.hdr, 4096U, fbytes);
    if (g4_probe_header(mock_read_sectors, &m, fbytes, &hdr) == NULL) return 8;
    build_valid_mock_hdr(m.hdr, G4_HIDDEN_DIM, fbytes);
    m.fail_io = 1;
    if (g4_probe_header(mock_read_sectors, &m, fbytes, &hdr) == NULL) return 9;
    m.fail_io = 0;

    /* 4. g4_engine_init arena size bound & g4_engine_step input/token bounds */
    struct g4_engine_state eng;
    struct g4_engine_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.read_sectors = mock_read_sectors;
    cfg.read_user = &m;
    cfg.disk_bytes = fbytes;
    cfg.arena = m.hdr;
    cfg.arena_bytes = G4_ARENA_BYTES - 1U;
    if (g4_engine_init(&eng, &cfg) == 0) return 10;

    uint32_t tok = 0U, out_tok = 0U;
    memset(&eng, 0, sizeof(eng));
    if (g4_engine_step(&eng, NULL, 1U, &out_tok, NULL) == 0) return 15;
    if (g4_engine_step(&eng, &tok, 1U, NULL, NULL) == 0) return 16;
    if (g4_engine_step(&eng, &tok, 0U, &out_tok, NULL) == 0) return 11;
    if (g4_engine_step(&eng, &tok, G4_MAX_BATCH + 1U, &out_tok, NULL) == 0) return 12;
    eng.pos = G4_MAX_SEQ;
    if (g4_engine_step(&eng, &tok, 1U, &out_tok, NULL) == 0) return 13;
    /* Uninitialized state (NULL arena pointers) rejected with zero UB */
    eng.pos = 0U;
    if (g4_engine_step(&eng, &tok, 1U, &out_tok, NULL) == 0) return 17;
    /* Non-NULL pointers but out-of-range token_id >= G4_VOCAB_SIZE rejected */
    eng.scratch = m.hdr;
    eng.slab = m.hdr;
    eng.kv_base = m.hdr;
    eng.cfg.read_sectors = mock_read_sectors;
    tok = G4_VOCAB_SIZE;
    if (g4_engine_step(&eng, &tok, 1U, &out_tok, NULL) == 0) return 18;

    printf("g4_engine_host_test: unit checks PASS (cases=18 G4_ARENA_BYTES=%u)\n",
           (unsigned)G4_ARENA_BYTES);
    return 0;
}

int main(int argc, char **argv)
{
    const char *q4_path = NULL;
    const char *vocab_path = NULL;
    uint32_t layers = 60U;
    uint32_t gen_tokens = 2U;
    uint32_t threads = 6U;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--q4") == 0 && i + 1 < argc) q4_path = argv[++i];
        else if (strcmp(argv[i], "--vocab") == 0 && i + 1 < argc) vocab_path = argv[++i];
        else if (strcmp(argv[i], "--layers") == 0 && i + 1 < argc) layers = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--gen") == 0 && i + 1 < argc) gen_tokens = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) threads = (uint32_t)atoi(argv[++i]);
    }

    if (!q4_path) return run_unit_checks();

    int fd = open(q4_path, O_RDONLY);
    if (fd < 0) { perror("open q4"); return 2; }
    struct stat st;
    if (fstat(fd, &st) != 0) { perror("fstat"); close(fd); return 2; }

    uint8_t *vbuf = NULL;
    size_t vsz = 0;
    if (vocab_path) {
        int vfd = open(vocab_path, O_RDONLY);
        if (vfd >= 0) {
            struct stat vst;
            if (fstat(vfd, &vst) == 0 && vst.st_size > 0) {
                vsz = (size_t)vst.st_size;
                vbuf = (uint8_t *)malloc(vsz);
                if (vbuf && read(vfd, vbuf, vsz) != (ssize_t)vsz) {
                    free(vbuf);
                    vbuf = NULL;
                }
            }
            close(vfd);
        }
    }

    void *arena = aligned_alloc(4096, G4_ARENA_BYTES);
    if (!arena) { fprintf(stderr, "oom arena\n"); return 3; }

    int use_avx2 = (__builtin_cpu_supports("avx2") &&
                    __builtin_cpu_supports("fma") &&
                    __builtin_cpu_supports("f16c")) ? 1 : 0;
    q4_bridge_set_avx2(use_avx2);
    q4_bridge_set_parallel(host_parallel_dispatch, NULL, threads);

    struct fd_disk disk = { fd, (uint64_t)st.st_size };
    struct g4_engine_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.read_sectors = fd_read_sectors;
    cfg.read_user = &disk;
    cfg.disk_bytes = disk.size;
    cfg.arena = arena;
    cfg.arena_bytes = G4_ARENA_BYTES;
    cfg.max_layers = layers;
    cfg.progress = on_progress;

    struct g4_engine_state eng;
    int rc = g4_engine_init(&eng, &cfg);
    if (rc != 0) {
        fprintf(stderr, "g4_engine_init failed rc=%d\n", rc);
        return 4;
    }
    fprintf(stderr, "G4_HOST_INIT layers=%u avx2=%d threads=%u file_bytes=%llu\n",
            eng.n_layers, use_avx2, threads, (unsigned long long)eng.hdr.file_bytes);

    /* Fixed Arabic prompt: "عاصمة السعودية هي" */
    const uint32_t prompt[5] = { 2U, 236941U, 191780U, 128096U, 15008U };
    uint32_t next_tok = 0U, max_bits = 0U;
    double t0 = now_sec();
    rc = g4_engine_step(&eng, prompt, 5U, &next_tok, &max_bits);
    double t1 = now_sec();
    if (rc != 0) { fprintf(stderr, "prefill step failed rc=%d\n", rc); return 5; }
    union { uint32_t u; float f; } lg;
    lg.u = max_bits;
    fprintf(stderr, "TOK[0]=%u logit=%.4f elapsed=%.2fs read=%.2fGB\n",
            next_tok, lg.f, t1 - t0, (double)eng.bytes_read / 1e9);
    printf("OUT: ");
    print_vocab_token(vbuf, vsz, next_tok);
    fflush(stdout);

    for (uint32_t g = 1U; g < gen_tokens; ++g) {
        uint32_t in_tok = next_tok;
        double ts = now_sec();
        rc = g4_engine_step(&eng, &in_tok, 1U, &next_tok, &max_bits);
        double te = now_sec();
        if (rc != 0) { fprintf(stderr, "decode step %u failed rc=%d\n", g, rc); return 6; }
        lg.u = max_bits;
        fprintf(stderr, "TOK[%u]=%u logit=%.4f elapsed=%.2fs\n", g, next_tok, lg.f, te - ts);
        print_vocab_token(vbuf, vsz, next_tok);
        fflush(stdout);
    }
    printf("\n");

    free(vbuf);
    free(arena);
    close(fd);
    return 0;
}
