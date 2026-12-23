/* Benchmark tool (not part of the engine). One measurement per process so
 * peak memory (ru_maxrss) belongs to that measurement alone.
 *   tokbench train1 CORPUS VOCAB OUT
 *   tokbench train2 CORPUS VOCAB FLAGS OUT
 *   tokbench encode TOK FILE THREADS */
#define _POSIX_C_SOURCE 200809L
#include "niyah/tokenizer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static long rss_mb(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_maxrss / 1024L; }
static uint8_t *slurp(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb"); uint8_t *b; long s;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); s = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc((size_t)s + 1U); *n = fread(b, 1U, (size_t)s, f); fclose(f); return b;
}

int main(int argc, char **argv)
{
    size_t n = 0U;
    if (argc >= 5 && strcmp(argv[1], "train1") == 0) {
        uint8_t *c = slurp(argv[2], &n); NiyahTokenizerTrainConfig cfg; NiyahTokenizer *t = NULL; double t0 = now(), dt;
        long base = rss_mb();
        cfg.target_vocab_size = (uint32_t)atol(argv[3]); cfg.min_pair_frequency = 2U;
        if (niyah_tokenizer_train(c, n, &cfg, &t) != NIYAH_OK) { puts("train1 failed"); return 1; }
        dt = now() - t0;
        printf("TRAIN v1 bytes=%zu vocab=%zu seconds=%.1f peak_rss_mb=%ld corpus_in_ram_mb=%ld\n", n, niyah_tokenizer_vocab_size(t), dt, rss_mb(), base);
        return niyah_tokenizer_save(t, argv[4]) == NIYAH_OK ? 0 : 1;
    }
    if (argc >= 6 && strcmp(argv[1], "train2") == 0) {
        /* Streams the file in 16 MiB blocks: the corpus is never fully in RAM. */
        FILE *f = fopen(argv[2], "rb"); uint8_t *blk = malloc(16U << 20); size_t got; NiyahChunkCounter *cc = NULL;
        NiyahTokenizerV2Config cfg; NiyahTokenizer *t = NULL; double t0 = now(), t1, dt; size_t total = 0U;
        cfg.target_vocab_size = (uint32_t)atol(argv[3]); cfg.min_pair_frequency = 2U; cfg.flags = (uint32_t)atol(argv[4]);
        niyah_chunk_counter_create(cfg.flags, &cc);
        while ((got = fread(blk, 1U, 16U << 20, f)) > 0U) { niyah_chunk_counter_feed(cc, blk, got); total += got; }
        fclose(f);
        t1 = now();
        printf("COUNT v2 bytes=%zu unique_chunks=%zu chunk_bytes=%zu count_seconds=%.1f\n", total, niyah_chunk_counter_unique(cc), niyah_chunk_counter_bytes(cc), t1 - t0);
        if (niyah_tokenizer_train_v2(cc, &cfg, &t) != NIYAH_OK) { puts("train2 failed"); return 1; }
        dt = now() - t0;
        printf("TRAIN v2 flags=%u bytes=%zu vocab=%zu seconds=%.1f peak_rss_mb=%ld\n", cfg.flags, total, niyah_tokenizer_vocab_size(t), dt, rss_mb());
        return niyah_tokenizer_save(t, argv[5]) == NIYAH_OK ? 0 : 1;
    }
    if (argc >= 5 && strcmp(argv[1], "encode") == 0) {
        NiyahTokenizer *t = NULL; uint8_t *in = slurp(argv[3], &n); uint32_t *tok = NULL; size_t cnt = 0U; double t0, dt; int k; double best = 1e30;
        if (niyah_tokenizer_load(argv[2], &t) != NIYAH_OK) { puts("load failed"); return 1; }
        for (k = 0; k < 3; ++k) {
            t0 = now();
            if (niyah_tokenizer_encode_alloc(t, in, n, (unsigned)atoi(argv[4]), &tok, &cnt) != NIYAH_OK) { puts("encode failed"); return 1; }
            dt = now() - t0; if (dt < best) best = dt;
            free(tok);
        }
        printf("ENCODE v%u file=%s threads=%s bytes=%zu tokens=%zu tokens_per_kb=%.1f bytes_per_token=%.3f mb_per_s=%.2f\n",
               niyah_tokenizer_version(t), argv[3], argv[4], n, cnt, (double)cnt * 1024.0 / (double)n, (double)n / (double)cnt, (double)n / best / 1e6);
        return 0;
    }
    fputs("usage: see source\n", stderr);
    return 2;
}
