/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* The encoder must give exactly the tokens that applying every merge in
 * order gives, on any input, and must stay fast on long input. Also checks
 * that a tokenizer file whose header lies about its size is refused. */
#define _POSIX_C_SOURCE 200809L
#include "niyah/tokenizer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failed;
#define CHECK(c, what) do { if (!(c)) { ++g_failed; fprintf(stderr, "FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static uint64_t g_rng = UINT64_C(0x9e3779b97f4a7c15);
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13U;
    g_rng ^= g_rng >> 7U;
    g_rng ^= g_rng << 17U;
    return (uint32_t)(g_rng >> 32U);
}

/* Reference: one full pass per merge, written independently of the library. */
static size_t reference_encode(const NiyahTokenizer *tok, const uint8_t *in, size_t n, uint32_t *out)
{
    size_t count = n;
    size_t m;
    for (m = 0U; m < n; ++m) out[m] = in[m];
    for (m = 0U; m < niyah_tokenizer_merge_count(tok); ++m) {
        uint32_t l, r, o;
        size_t rd = 0U, wr = 0U;
        (void)niyah_tokenizer_merge_at(tok, m, &l, &r, &o);
        while (rd < count) {
            if (rd + 1U < count && out[rd] == l && out[rd + 1U] == r) { out[wr++] = o; rd += 2U; }
            else out[wr++] = out[rd++];
        }
        count = wr;
    }
    return count;
}

static void compare(const NiyahTokenizer *tok, const uint8_t *in, size_t n, const char *what)
{
    uint32_t *want = malloc((n + 1U) * sizeof(uint32_t));
    uint32_t *got = malloc((n + 1U) * sizeof(uint32_t));
    size_t want_n, got_n = 0U;
    if (want == NULL || got == NULL) { CHECK(0, "allocation"); free(want); free(got); return; }
    want_n = reference_encode(tok, in, n, want);
    CHECK(niyah_tokenizer_encode(tok, in, n, got, n + 1U, &got_n) == NIYAH_OK, what);
    CHECK(got_n == want_n && memcmp(got, want, want_n * sizeof(uint32_t)) == 0, what);
    free(want);
    free(got);
}

static uint8_t *make_text(size_t n, unsigned alphabet, int arabic)
{
    static const char *const words[] = {
        "int ", "return ", "{\n", "}\n", "    ", "(void)", "; ", "for (", "i++", "==", "  ", "\n\n",
        "\xd9\x85\xd9\x86 ", "\xd9\x8a\xd9\x85\xd9\x84\xd9\x83 ", "\xd8\xa7\xd9\x84\xd8\xa8\xd8\xa6\xd8\xb1 ",
        "aaaa", "abab", "banana "
    };
    uint8_t *buf = malloc(n);
    size_t at = 0U;
    if (buf == NULL) return NULL;
    while (at < n) {
        if (rnd() % 4U == 0U) {
            buf[at++] = (uint8_t)('a' + rnd() % alphabet);
        } else {
            const unsigned limit = arabic ? 18U : 12U;
            const char *w = words[rnd() % limit];
            while (*w != '\0' && at < n) buf[at++] = (uint8_t)*w++;
        }
    }
    return buf;
}

static void check_equivalence(void)
{
    unsigned round;
    for (round = 0U; round < 40U; ++round) {
        const size_t corpus_n = 2000U + rnd() % 6000U;
        uint8_t *corpus = make_text(corpus_n, 1U + rnd() % 6U, (int)(round & 1U));
        NiyahTokenizerTrainConfig cfg;
        NiyahTokenizer *tok = NULL;
        unsigned k;
        cfg.target_vocab_size = 258U + 1U + rnd() % 400U;
        cfg.min_pair_frequency = 1U + rnd() % 3U;
        CHECK(corpus != NULL && niyah_tokenizer_train(corpus, corpus_n, &cfg, &tok) == NIYAH_OK, "train");
        if (tok == NULL) { free(corpus); continue; }
        compare(tok, corpus, corpus_n, "same tokens as the reference on the training text");
        for (k = 0U; k < 25U; ++k) {
            const size_t n = rnd() % 3000U;
            uint8_t *text = make_text(n == 0U ? 1U : n, 1U + rnd() % 26U, (int)(k & 1U));
            if (text != NULL) {
                size_t i;
                if (k % 5U == 0U) for (i = 0U; i < n; ++i) text[i] = (uint8_t)rnd(); /* raw bytes */
                if (k % 7U == 0U) memset(text, 'a', n);                            /* long runs */
                compare(tok, text, n, "same tokens as the reference on other text");
            }
            free(text);
        }
        niyah_tokenizer_destroy(tok);
        free(corpus);
    }
}

static void check_long_input(void)
{
    const size_t corpus_n = 400000U, long_n = 4U * 1024U * 1024U; /* about 1M tokens of code */
    uint8_t *corpus = make_text(corpus_n, 8U, 1);
    uint8_t *text = make_text(long_n, 8U, 1);
    NiyahTokenizerTrainConfig cfg = {4096U, 2U};
    NiyahTokenizer *tok = NULL;
    size_t count = 0U;
    struct timespec t0, t1;
    double seconds;
    CHECK(corpus != NULL && text != NULL, "allocation");
    CHECK(niyah_tokenizer_train(corpus, corpus_n, &cfg, &tok) == NIYAH_OK, "train 4096");
    if (tok != NULL && text != NULL) {
        clock_gettime(CLOCK_MONOTONIC, &t0);
        CHECK(niyah_tokenizer_encode(tok, text, long_n, NULL, 0U, &count) == NIYAH_OK, "encode long");
        clock_gettime(CLOCK_MONOTONIC, &t1);
        seconds = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
        printf("LONG_ENCODE bytes=%zu merges=%zu tokens=%zu seconds=%.3f\n",
               long_n, niyah_tokenizer_merge_count(tok), count, seconds);
        CHECK(count > 0U && count < long_n, "long input compresses");
        CHECK(seconds < 20.0, "4 MiB encodes in under 20 s");
        compare(tok, text, 200000U, "same tokens as the reference on a 200 KB slice");
    }
    niyah_tokenizer_destroy(tok);
    free(text);
    free(corpus);
}

static void check_lying_header(const char *dir)
{
    char path[1024];
    unsigned char header[32] = {'N','I','Y','A','H','T','O','K', 1,0,0,0, 0,0,0,0, 2,1,0,0};
    const uint32_t merges = 100000000U, vocab = merges + 258U;
    NiyahTokenizer *tok = (NiyahTokenizer *)1;
    FILE *f;
    int i;
    for (i = 0; i < 4; ++i) {
        header[20 + i] = (unsigned char)(vocab >> (8 * i));
        header[24 + i] = (unsigned char)(merges >> (8 * i));
    }
    snprintf(path, sizeof path, "%s/lying-header.tok", dir);
    f = fopen(path, "wb");
    CHECK(f != NULL && fwrite(header, 1U, sizeof header, f) == sizeof header, "write file");
    if (f != NULL) fclose(f);
    CHECK(niyah_tokenizer_load(path, &tok) == NIYAH_ERR_CORRUPT_DATA && tok == NULL,
          "a header claiming 100M merges in a 32-byte file is refused");
    remove(path);
}

int main(int argc, char **argv)
{
    check_equivalence();
    check_long_input();
    check_lying_header(argc > 1 ? argv[1] : ".");
    printf("NIYAH_TOKENIZER_RANKED_TEST=%s\n", g_failed == 0 ? "PASS" : "FAIL");
    return g_failed != 0;
}
