/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* Training must give exactly the merges, in the same order, that recounting
 * every pair after every merge gives, and must be fast on a larger corpus. */
#define _POSIX_C_SOURCE 200809L
#include "niyah/tokenizer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failed;
#define CHECK(c, what) do { if (!(c)) { ++g_failed; fprintf(stderr, "FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static uint64_t g_rng = UINT64_C(0x2545f4914f6cdd1d);
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13U;
    g_rng ^= g_rng >> 7U;
    g_rng ^= g_rng << 17U;
    return (uint32_t)(g_rng >> 32U);
}

static int cmp_u64(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

/* Reference, written independently of the library: recount after each merge,
 * highest count wins, ties to the smallest (left << 32 | right). Returns the
 * number of merges and fills out[3 * k] with left, right, output. */
static size_t reference_train(const uint8_t *in, size_t n, uint32_t target, uint32_t min_freq, uint32_t *out)
{
    uint32_t *t = malloc(n * sizeof(uint32_t));
    uint64_t *pairs = malloc(n * sizeof(uint64_t));
    size_t count = n, merges = 0U, i;
    uint32_t vocab = 258U;
    for (i = 0U; i < n; ++i) t[i] = in[i];
    while (vocab < target && count > 1U) {
        size_t run = 0U, best_f = 0U;
        uint64_t best = 0U;
        uint32_t l, r;
        size_t rd = 0U, wr = 0U;
        for (i = 0U; i + 1U < count; ++i) pairs[i] = ((uint64_t)t[i] << 32U) | t[i + 1U];
        qsort(pairs, count - 1U, sizeof(uint64_t), cmp_u64);
        while (run < count - 1U) {
            size_t end = run + 1U;
            while (end < count - 1U && pairs[end] == pairs[run]) ++end;
            if (end - run > best_f) { best_f = end - run; best = pairs[run]; }
            run = end;
        }
        if (best_f < min_freq) break;
        l = (uint32_t)(best >> 32U);
        r = (uint32_t)best;
        while (rd < count) {
            if (rd + 1U < count && t[rd] == l && t[rd + 1U] == r) { t[wr++] = vocab; rd += 2U; }
            else t[wr++] = t[rd++];
        }
        count = wr;
        out[3U * merges] = l;
        out[3U * merges + 1U] = r;
        out[3U * merges + 2U] = vocab;
        ++merges;
        ++vocab;
    }
    free(t);
    free(pairs);
    return merges;
}

static uint8_t *make_text(size_t n, unsigned mode)
{
    static const char *const words[] = {
        "int ", "return ", "{\n", "}\n", "    ", "(void)", "; ", "for (", "i++", "==",
        "\xd9\x85\xd9\x86 ", "\xd9\x8a\xd9\x85\xd9\x84\xd9\x83 ", "\xd8\xa7\xd9\x84\xd8\xa8\xd8\xa6\xd8\xb1 ",
        "aaaa", "abab", "banana ", "\n\n", "  "
    };
    uint8_t *buf = malloc(n);
    size_t at = 0U;
    if (buf == NULL) return NULL;
    while (at < n) {
        if (mode == 1U) { buf[at++] = (uint8_t)rnd(); continue; }           /* raw bytes */
        if (mode == 2U) { buf[at++] = (uint8_t)('a' + rnd() % 2U); continue; } /* tiny alphabet, many ties */
        if (mode == 3U) { buf[at++] = 'a'; continue; }                        /* one long run */
        if (rnd() % 4U == 0U) buf[at++] = (uint8_t)('a' + rnd() % 5U);
        else { const char *w = words[rnd() % 18U]; while (*w != '\0' && at < n) buf[at++] = (uint8_t)*w++; }
    }
    return buf;
}

static void check_same_merges(void)
{
    unsigned round;
    for (round = 0U; round < 120U; ++round) {
        const size_t n = 1U + rnd() % 6000U;
        uint8_t *text = make_text(n, round % 4U);
        NiyahTokenizerTrainConfig cfg;
        NiyahTokenizer *tok = NULL;
        uint32_t *want;
        size_t want_n, k;
        cfg.target_vocab_size = 258U + rnd() % 600U;
        cfg.min_pair_frequency = 1U + rnd() % 4U;
        want = malloc((size_t)cfg.target_vocab_size * 3U * sizeof(uint32_t) + 3U * sizeof(uint32_t));
        if (text == NULL || want == NULL) { CHECK(0, "allocation"); free(text); free(want); continue; }
        want_n = reference_train(text, n, cfg.target_vocab_size, cfg.min_pair_frequency, want);
        CHECK(niyah_tokenizer_train(text, n, &cfg, &tok) == NIYAH_OK, "train");
        if (tok != NULL) {
            CHECK(niyah_tokenizer_merge_count(tok) == want_n, "same number of merges");
            for (k = 0U; k < want_n && k < niyah_tokenizer_merge_count(tok); ++k) {
                uint32_t l, r, o;
                CHECK(niyah_tokenizer_merge_at(tok, k, &l, &r, &o) == NIYAH_OK, "merge_at");
                CHECK(l == want[3U * k] && r == want[3U * k + 1U] && o == want[3U * k + 2U],
                      "same merge at the same position");
            }
        }
        niyah_tokenizer_destroy(tok);
        free(want);
        free(text);
    }
}

/* The speed limit only means something in an optimized build without
 * sanitizers; an ASan/UBSan debug build is several times slower. */
#if defined(__SANITIZE_ADDRESS__) || !defined(__OPTIMIZE__)
#define NIYAH_TEST_TIME_LIMIT 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
#define NIYAH_TEST_TIME_LIMIT 0
#endif
#endif
#ifndef NIYAH_TEST_TIME_LIMIT
#define NIYAH_TEST_TIME_LIMIT 1
#endif

static void check_speed(void)
{
    const size_t n = 8U * 1024U * 1024U;
    uint8_t *text = make_text(n, 0U);
    NiyahTokenizerTrainConfig cfg = {8192U, 2U};
    NiyahTokenizer *tok = NULL;
    struct timespec t0, t1;
    double seconds;
    CHECK(text != NULL, "allocation");
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(text != NULL && niyah_tokenizer_train(text, n, &cfg, &tok) == NIYAH_OK, "train 8 MiB");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    seconds = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("TRAIN bytes=%zu target_vocab=%u merges=%zu seconds=%.3f\n",
           n, cfg.target_vocab_size, niyah_tokenizer_merge_count(tok), seconds);
#if NIYAH_TEST_TIME_LIMIT
    CHECK(seconds < 60.0, "8 MiB to an 8192 vocabulary in under 60 s");
#else
    printf("TRAIN time limit skipped (unoptimized or sanitized build)\n");
#endif
    niyah_tokenizer_destroy(tok);
    free(text);
}

int main(void)
{
    check_same_merges();
    check_speed();
    printf("NIYAH_TOKENIZER_TRAIN_TEST=%s\n", g_failed == 0 ? "PASS" : "FAIL");
    return g_failed != 0;
}
