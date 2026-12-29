/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * The model engine against a tiny model made here, and against thousands of
 * damaged copies of it. Built with the address and undefined behaviour
 * sanitizers. */
#include "../desktop/llm.h"

#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    if (ok) return;
    ++failures;
    printf("FAIL %s\n", what);
}

struct out { size_t size; unsigned char bytes[24U << 20]; };

static void raw(struct out *o, const void *p, size_t n) { memcpy(o->bytes + o->size, p, n); o->size += n; }
static void u32(struct out *o, uint32_t v) { raw(o, &v, 4); }
static void u64(struct out *o, uint64_t v) { raw(o, &v, 8); }
static void str(struct out *o, const char *s) { u64(o, strlen(s)); raw(o, s, strlen(s)); }
static void number(struct out *o, const char *key, uint32_t v) { str(o, key); u32(o, 4); u32(o, v); }
static void text(struct out *o, const char *key, const char *v) { str(o, key); u32(o, 8); str(o, v); }

enum { WIDTH = 8, HIDDEN = 16, HEADS = 2, VOCAB = 8, TENSORS = 12 };

static const char *const words[VOCAB] = {"<unk>", "<s>", "</s>", "\xe2\x96\x81", "a", "b", "\xe2\x96\x81" "a", "ab"};

static void vocabulary(struct out *o, uint32_t count)
{
    str(o, "tokenizer.ggml.tokens");
    u32(o, 9);
    u32(o, 8);
    u64(o, count);
    for (uint32_t i = 0; i < count; ++i) str(o, i < VOCAB ? words[i] : "x");
}

static uint32_t vocab = VOCAB; /* words of the next model; those past the list are all "x" */

/* twice > 0 repeats the vocabulary with that many words after the scores. */
static void model(struct out *o, uint32_t twice)
{
    static const struct { const char *name; uint32_t cols, rows; } tensor[TENSORS] = {
        {"token_embd.weight", WIDTH, VOCAB}, {"output_norm.weight", WIDTH, 1}, {"output.weight", WIDTH, VOCAB},
        {"blk.0.attn_norm.weight", WIDTH, 1}, {"blk.0.attn_q.weight", WIDTH, WIDTH},
        {"blk.0.attn_k.weight", WIDTH, WIDTH}, {"blk.0.attn_v.weight", WIDTH, WIDTH},
        {"blk.0.attn_output.weight", WIDTH, WIDTH}, {"blk.0.ffn_norm.weight", WIDTH, 1},
        {"blk.0.ffn_gate.weight", WIDTH, HIDDEN}, {"blk.0.ffn_down.weight", HIDDEN, WIDTH},
        {"blk.0.ffn_up.weight", WIDTH, HIDDEN}};
    o->size = 0;
    u32(o, 0x46554747U);
    u32(o, 3);
    u64(o, TENSORS);
    u64(o, twice ? 12 : 11);
    text(o, "general.architecture", "llama");
    number(o, "llama.block_count", 1);
    number(o, "llama.embedding_length", WIDTH);
    number(o, "llama.feed_forward_length", HIDDEN);
    number(o, "llama.attention.head_count", HEADS);
    number(o, "llama.context_length", 32);
    text(o, "tokenizer.ggml.model", "llama");
    vocabulary(o, vocab);
    str(o, "tokenizer.ggml.scores");
    u32(o, 9);
    u32(o, 6);
    u64(o, vocab);
    for (uint32_t i = 0; i < vocab; ++i) {
        const float score = -(float)i;
        raw(o, &score, 4);
    }
    str(o, "tokenizer.ggml.token_type");
    u32(o, 9);
    u32(o, 5);
    u64(o, vocab);
    for (uint32_t i = 0; i < vocab; ++i) u32(o, i < 3 ? 3U : 1U);
    if (twice) vocabulary(o, twice);
    number(o, "general.alignment", 32);
    uint64_t offset = 0;
    for (int i = 0; i < TENSORS; ++i) {
        str(o, tensor[i].name);
        u32(o, 2);
        u64(o, tensor[i].cols);
        const uint32_t rows = i == 0 || i == 2 ? (twice ? twice : vocab) : tensor[i].rows;
        u64(o, rows);
        u32(o, 0);
        u64(o, offset);
        offset += (uint64_t)tensor[i].cols * rows * 4U;
    }
    while (o->size % 32) o->bytes[o->size++] = 0;
    for (uint64_t i = 0; i < offset / 4; ++i) {
        const float w = (float)((int)(i * 37U % 19U) - 9) / 10.0f;
        raw(o, &w, 4);
    }
}

#define WORK (1U << 20)

/* Opens a copy of exactly size bytes, so that any read past it is caught, and
 * runs it. Non-zero when it opened. */
static int run(const unsigned char *bytes, size_t size, void *work, int *first)
{
    unsigned char *const copy = malloc(size ? size : 1);
    if (!copy) abort();
    memcpy(copy, bytes, size);
    struct llm *m;
    const int opened = llm_open(&m, copy, size, work, WORK) == NULL;
    if (opened) {
        int tokens[64];
        uint64_t seed = 1;
        const int n = llm_prompt(m, "a ab b", tokens, 64);
        const float *scores = NULL;
        for (int i = 0; i < n; ++i) scores = llm_eval(m, tokens[i]);
        for (int i = 0; i < 4 && scores; ++i) {
            const int t = llm_pick(m, scores, 80, &seed);
            char piece[16];
            (void)llm_piece(m, t, piece, sizeof piece);
            scores = llm_eval(m, t);
        }
        if (first && n > 0) {
            llm_reset(m);
            const float *s = NULL;
            for (int i = 0; i < n; ++i) s = llm_eval(m, tokens[i]);
            *first = llm_pick(m, s, 0, &seed);
        }
    }
    free(copy);
    return opened;
}

static uint32_t g_parallel_calls = 0U;

static void fake_parallel_4(void *user, uint64_t count, uint32_t max_workers,
                            llm_range_fn fn, void *fn_ctx)
{
    (void)user;
    uint32_t w = max_workers < 4U ? max_workers : 4U;
    if (w == 0U) w = 1U;
    ++g_parallel_calls;
    /* Run workers in reverse order to prove row-slice independence. */
    for (uint32_t k = w; k > 0U; --k) {
        const uint32_t wid = k - 1U;
        const uint64_t begin = (count * (uint64_t)wid) / (uint64_t)w;
        const uint64_t end = (count * (uint64_t)(wid + 1U)) / (uint64_t)w;
        if (begin < end) fn(fn_ctx, begin, end, wid);
    }
}

int main(void)
{
    static struct out good, bad;
    void *const work = aligned_alloc(16, WORK);
    if (!work) return 1;

    model(&good, 0);
    int a = -1, b = -2;
    check(run(good.bytes, good.size, work, &a), "the tiny model opens");
    check(run(good.bytes, good.size, work, &b) && a == b, "the same prompt gives the same token");

    /* Bit-exact logits parity between 1-worker and 4-worker parallel matmul. */
    {
        struct llm *m1 = NULL, *m4 = NULL;
        float ref[VOCAB];
        llm_set_parallel(NULL, NULL);
        check(llm_open(&m1, good.bytes, good.size, work, WORK) == NULL, "serial model opens");
        const float *s1 = m1 ? llm_eval(m1, 4) : NULL;
        check(s1 != NULL, "serial eval succeeds");
        if (s1) memcpy(ref, s1, sizeof ref);

        g_parallel_calls = 0U;
        llm_set_parallel(fake_parallel_4, NULL);
        check(llm_open(&m4, good.bytes, good.size, work, WORK) == NULL, "parallel model opens");
        const float *s4 = m4 ? llm_eval(m4, 4) : NULL;
        check(s4 != NULL && g_parallel_calls > 0U, "parallel matmul hook ran");
        check(s4 != NULL && memcmp(ref, s4, sizeof ref) == 0, "parallel logits match serial bit-exact");
        llm_set_parallel(NULL, NULL);
    }

    /* 200000 equal words: their table is built in time that grows with the
     * count, not with its square. */
    static struct out many;
    static _Alignas(16) unsigned char room[32U << 20];
    vocab = 200000U;
    model(&many, 0);
    vocab = VOCAB;
    struct llm *same = NULL;
    const clock_t begun = clock();
    const char *const why = llm_open(&same, many.bytes, many.size, room, sizeof room);
    printf("llm-test: 200000 equal words: %s, %ld ms\n", why ? why : "opened",
           (long)((clock() - begun) * 1000 / CLOCKS_PER_SEC));
    check(!why && clock() - begun < 3 * CLOCKS_PER_SEC, "equal words open quickly");

    struct llm *m = NULL;
    check(llm_open(&m, good.bytes, good.size, work, WORK) == NULL, "opens in place");
    if (m) {
        int tokens[64];
        const int n = llm_prompt(m, "ab", tokens, 64);
        check(n == 3 && tokens[0] == 1 && tokens[1] == 6 && tokens[2] == 5, "SentencePiece joins by score");
        check(llm_prompt(m, "ab", tokens, 1) == -1, "a prompt that does not fit is refused");
        check(llm_eval(m, -1) == NULL && llm_eval(m, VOCAB) == NULL, "a token out of range is refused");
        llm_reset(m);
        for (int i = 0; i < 32; ++i) check(llm_eval(m, 4) != NULL, "the context fills");
        check(llm_eval(m, 4) == NULL, "a full context is refused");
    }
    check(llm_open(&m, good.bytes, good.size, work, 512) != NULL, "too little memory is refused");

    model(&bad, VOCAB * 4);
    check(!run(bad.bytes, bad.size, work, NULL), "a second, longer vocabulary is refused");

    for (size_t n = 0; n < good.size; n += n < 1024 ? 1 : 97)
        check(!run(good.bytes, n, work, NULL), "a cut file is refused");

    unsigned opened = 0;
    uint32_t seed = 12345;
    for (int i = 0; i < 40000; ++i) {
        memcpy(bad.bytes, good.bytes, good.size);
        const int changes = 1 + i % 4;
        for (int c = 0; c < changes; ++c) {
            seed = seed * 1103515245U + 12345U;
            const size_t at = (seed >> 8) % (i % 2 ? 900U : (uint32_t)good.size);
            seed = seed * 1103515245U + 12345U;
            bad.bytes[at] = i % 3 ? (unsigned char)(seed >> 16) : 0xff;
        }
        opened += (unsigned)run(bad.bytes, good.size, work, NULL);
    }
    free(work);
    printf("llm-test: %d failures, %u of 40000 damaged models still opened\n", failures, opened);
    return failures != 0;
}
