/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* Tokenizer v2 against a separate, deliberately simple reference built from
 * docs/TOKENIZER_V2.md: chunk rules, training, encoding, threads, streaming,
 * special tokens, file format and malformed files. */
#include "niyah/tokenizer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed;
static int g_checks;
#define CHECK(c, what) do { ++g_checks; if (!(c)) { ++g_failed; fprintf(stderr, "FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static uint64_t g_rng = UINT64_C(0x853c49e6748fea9b);
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13U;
    g_rng ^= g_rng >> 7U;
    g_rng ^= g_rng << 17U;
    return (uint32_t)(g_rng >> 32U);
}

/* ---------------- reference chunker ---------------- */

enum { R_L, R_D, R_S, R_N, R_P, R_X };

/* Decodes by trying each length and checking the result re-encodes to the
 * same bytes in the shortest form: a different method from the library. */
static size_t ref_decode(const uint8_t *s, size_t n, uint32_t *cp)
{
    size_t len;
    for (len = 1U; len <= 4U && len <= n; ++len) {
        uint32_t v;
        size_t i;
        int ok = 1;
        if (len == 1U) {
            if (s[0] < 0x80U) { *cp = s[0]; return 1U; }
            continue;
        }
        {
            static const uint8_t mask[5] = {0, 0, 0xE0U, 0xF0U, 0xF8U};
            static const uint8_t lead[5] = {0, 0, 0xC0U, 0xE0U, 0xF0U};
            if ((s[0] & mask[len]) != lead[len]) continue;
        }
        v = s[0] & (0x7FU >> len);
        for (i = 1U; i < len; ++i) {
            if ((s[i] & 0xC0U) != 0x80U) { ok = 0; break; }
            v = (v << 6U) | (s[i] & 0x3FU);
        }
        if (!ok) continue;
        if ((len == 2U && v < 0x80U) || (len == 3U && v < 0x800U) || (len == 4U && v < 0x10000U)) continue;
        if (v > 0x10FFFFU || (v >= 0xD800U && v <= 0xDFFFU)) continue;
        *cp = v;
        return len;
    }
    *cp = 0xFFFFFFFFU;
    return 1U;
}

typedef struct { uint32_t lo, hi; int cls; } Range;
static const Range k_ranges[] = {
    {0x09, 0x09, R_S}, {0x0A, 0x0A, R_N}, {0x0B, 0x0C, R_S}, {0x0D, 0x0D, R_N}, {0x20, 0x20, R_S},
    {0x21, 0x2F, R_P}, {0x30, 0x39, R_D}, {0x3A, 0x40, R_P}, {0x41, 0x5A, R_L}, {0x5B, 0x5E, R_P},
    {0x5F, 0x5F, R_L}, {0x60, 0x60, R_P}, {0x61, 0x7A, R_L}, {0x7B, 0x7E, R_P},
    {0xA0, 0xA0, R_S}, {0xA1, 0xBF, R_P}, {0xD7, 0xD7, R_P}, {0xF7, 0xF7, R_P},
    {0x60C, 0x60D, R_P}, {0x61B, 0x61B, R_P}, {0x61E, 0x61F, R_P}, {0x660, 0x669, R_D},
    {0x66A, 0x66D, R_P}, {0x6D4, 0x6D4, R_P}, {0x6F0, 0x6F9, R_D},
    {0x2000, 0x200B, R_S}, {0x200C, 0x200D, R_L}, {0x200E, 0x200F, R_X}, {0x2010, 0x2027, R_P},
    {0x2028, 0x2029, R_N}, {0x202A, 0x202E, R_X}, {0x202F, 0x205E, R_P}, {0x205F, 0x205F, R_S},
    {0x2060, 0x206F, R_X}, {0x3000, 0x3000, R_S}, {0x3001, 0x3003, R_P}, {0xFEFF, 0xFEFF, R_X},
    {0xFF01, 0xFF0F, R_P}, {0xFF10, 0xFF19, R_D}, {0xFF1A, 0xFF20, R_P}, {0xFF3B, 0xFF40, R_P},
    {0xFF5B, 0xFF65, R_P}
};

static int ref_class(uint32_t cp)
{
    size_t i;
    if (cp == 0xFFFFFFFFU || cp < 0x20U || (cp >= 0x7FU && cp <= 0x9FU)) {
        if (cp == 0x09 || cp == 0x0A || cp == 0x0B || cp == 0x0C || cp == 0x0D) { /* fall through */ }
        else return R_X;
    }
    for (i = 0U; i < sizeof k_ranges / sizeof k_ranges[0]; ++i) {
        if (cp >= k_ranges[i].lo && cp <= k_ranges[i].hi) return k_ranges[i].cls;
    }
    return R_L;
}

/* Returns the number of chunks; ends[] gets each chunk end. */
static size_t ref_chunks(const uint8_t *s, size_t n, int prefix, size_t *ends)
{
    uint32_t *cps = malloc((n + 1U) * sizeof(uint32_t));
    size_t *at = malloc((n + 2U) * sizeof(size_t));
    int *cls = malloc((n + 1U) * sizeof(int));
    size_t m = 0U, pos = 0U, k = 0U, count = 0U;
    while (pos < n) {
        size_t len = ref_decode(s + pos, n - pos, &cps[m]);
        at[m] = pos;
        cls[m] = ref_class(cps[m]);
        ++m;
        pos += len;
    }
    at[m] = n;
    while (k < m) {
        size_t e = k + 1U;
        const int c = cls[k];
        if (c == R_X) {
            e = k + 1U;
        } else if (c == R_D) {
            while (e < m && cls[e] == R_D && e - k < 3U) ++e;
        } else if (prefix && c == R_S && s[at[k]] == ' ' && k + 1U < m && cls[k + 1U] == R_L) {
            while (e < m && cls[e] == R_L && at[e + 1U] - at[k] <= 128U) ++e;
        } else {
            while (e < m && cls[e] == c && at[e + 1U] - at[k] <= 128U) ++e;
            if (prefix && c == R_S && e - k >= 2U && s[at[e] - 1U] == ' ' && e < m && cls[e] == R_L) --e;
        }
        ends[count++] = at[e];
        k = e;
    }
    free(cps);
    free(at);
    free(cls);
    return count;
}

/* ---------------- reference training and encoding ---------------- */

typedef struct { uint8_t *b; size_t n; uint64_t w; uint32_t *t; size_t tn; } RChunk;

static int cmp_chunk(const void *a, const void *b)
{
    const RChunk *x = a, *y = b;
    size_t m = x->n < y->n ? x->n : y->n;
    int c = memcmp(x->b, y->b, m);
    if (c != 0) return c;
    return x->n < y->n ? -1 : (x->n > y->n ? 1 : 0);
}

static size_t apply(uint32_t *t, size_t n, uint32_t l, uint32_t r, uint32_t o)
{
    size_t rd = 0U, wr = 0U;
    while (rd < n) {
        if (rd + 1U < n && t[rd] == l && t[rd + 1U] == r) { t[wr++] = o; rd += 2U; }
        else t[wr++] = t[rd++];
    }
    return wr;
}

/* merges[3k..3k+2] = left, right, output */
static size_t ref_train(const uint8_t *s, size_t n, int prefix, uint32_t target, uint64_t minf, uint32_t *merges)
{
    size_t *ends = malloc((n + 1U) * sizeof(size_t));
    size_t cn = ref_chunks(s, n, prefix, ends), i, u = 0U, mc = 0U;
    RChunk *ch = malloc((cn + 1U) * sizeof(RChunk));
    uint32_t vocab = 288U;
    size_t start = 0U;
    for (i = 0U; i < cn; ++i) {
        ch[i].b = (uint8_t *)(s + start);
        ch[i].n = ends[i] - start;
        ch[i].w = 1U;
        start = ends[i];
    }
    qsort(ch, cn, sizeof(RChunk), cmp_chunk);
    for (i = 0U; i < cn; ++i) {
        if (u > 0U && cmp_chunk(&ch[u - 1U], &ch[i]) == 0) { ch[u - 1U].w += 1U; continue; }
        ch[u++] = ch[i];
    }
    for (i = 0U; i < u; ++i) {
        size_t k;
        ch[i].t = malloc(ch[i].n * sizeof(uint32_t));
        for (k = 0U; k < ch[i].n; ++k) ch[i].t[k] = ch[i].b[k];
        ch[i].tn = ch[i].n;
    }
    while (vocab < target) {
        /* Count with a simple growing list (fine for test sizes). */
        uint64_t *keys = NULL, *cnts = NULL;
        size_t kn = 0U, kc = 0U, k, j;
        uint64_t best = 0U, bestc = 0U;
        for (i = 0U; i < u; ++i) {
            for (j = 0U; j + 1U < ch[i].tn; ++j) {
                const uint64_t key = ((uint64_t)ch[i].t[j] << 32U) | ch[i].t[j + 1U];
                for (k = 0U; k < kn && keys[k] != key; ++k) {}
                if (k == kn) {
                    if (kn == kc) {
                        kc = kc ? kc * 2U : 256U;
                        keys = realloc(keys, kc * sizeof(uint64_t));
                        cnts = realloc(cnts, kc * sizeof(uint64_t));
                    }
                    keys[kn] = key;
                    cnts[kn++] = 0U;
                }
                cnts[k] += ch[i].w;
            }
        }
        for (k = 0U; k < kn; ++k) {
            if (cnts[k] > bestc || (cnts[k] == bestc && cnts[k] != 0U && keys[k] < best)) { bestc = cnts[k]; best = keys[k]; }
        }
        free(keys);
        free(cnts);
        if (bestc == 0U || bestc < minf) break;
        for (i = 0U; i < u; ++i) ch[i].tn = apply(ch[i].t, ch[i].tn, (uint32_t)(best >> 32U), (uint32_t)best, vocab);
        merges[3U * mc] = (uint32_t)(best >> 32U);
        merges[3U * mc + 1U] = (uint32_t)best;
        merges[3U * mc + 2U] = vocab;
        ++mc;
        ++vocab;
    }
    for (i = 0U; i < u; ++i) free(ch[i].t);
    free(ch);
    free(ends);
    return mc;
}

static size_t ref_encode(const NiyahTokenizer *tok, const uint8_t *s, size_t n, int prefix, uint32_t *out)
{
    size_t *ends = malloc((n + 1U) * sizeof(size_t));
    size_t cn = ref_chunks(s, n, prefix, ends), i, start = 0U, total = 0U;
    for (i = 0U; i < cn; ++i) {
        size_t len = ends[i] - start, k, m;
        for (k = 0U; k < len; ++k) out[total + k] = s[start + k];
        for (m = 0U; m < niyah_tokenizer_merge_count(tok); ++m) {
            uint32_t l, r, o;
            (void)niyah_tokenizer_merge_at(tok, m, &l, &r, &o);
            len = apply(out + total, len, l, r, o);
        }
        total += len;
        start = ends[i];
    }
    free(ends);
    return total;
}

/* ---------------- inputs ---------------- */

static const char *const k_pieces[] = {
    "int ", "return ", "{\n", "}\n", "    ", "(void)", "; ", "for (i = 0; i < n; ++i)", "==", "->",
    "x", "_tmp", "0x1F", "12345", "3.14", "\t", "\r\n", "\n\n\n", "  ", "/* c */", "\"str\"",
    "\xd9\x85\xd9\x8e\xd8\xb1\xd9\x92\xd8\xad\xd9\x8e\xd8\xa8\xd9\x8b\xd8\xa7 ",          /* مَرْحَبًا */
    "\xd9\x85\xd9\x86 \xd9\x8a\xd9\x85\xd9\x84\xd9\x83 \xd8\xa7\xd9\x84\xd8\xa8\xd8\xa6\xd8\xb1 ",
    "\xd9\xa2\xd9\xa0\xd9\xa2\xd9\xa6",                                                  /* ٢٠٢٦ */
    "\xd8\x8c ", "\xd8\x9f", "\xd9\x80\xd9\x80", "\xe2\x80\x8c", "\xe2\x80\xae",          /* ، ؟ tatweel ZWNJ RLO */
    "\xc2\xa0", "\xe2\x80\xa8", "\xef\xbb\xbf", "\xe6\x97\xa5\xe6\x9c\xac", "\xf0\x9f\x98\x80",
    "\xff", "\xc3", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xc0\xaf", "\x01", "\x7f"
};

static uint8_t *make_input(size_t n, unsigned mode)
{
    uint8_t *b = malloc(n + 1U);
    size_t at = 0U;
    while (at < n) {
        if (mode == 1U) { b[at++] = (uint8_t)rnd(); continue; }
        if (mode == 2U) { b[at++] = (uint8_t)(rnd() % 3U == 0U ? ' ' : 'a'); continue; }
        {
            const char *p = k_pieces[rnd() % (sizeof k_pieces / sizeof k_pieces[0])];
            while (*p != '\0' && at < n) b[at++] = (uint8_t)*p++;
        }
    }
    return b;
}

/* ---------------- checks ---------------- */

static void expect_chunks(int prefix, const char *text, const char *const *want, size_t want_n, const char *what)
{
    const size_t n = strlen(text);
    size_t ends[64], count = 0U, i, start = 0U;
    int ok = niyah_tokenizer_v2_chunks(prefix ? NIYAH_TOKENIZER_V2_SPACE_PREFIX : 0U,
                                       (const uint8_t *)text, n, ends, 64U, &count) == NIYAH_OK && count == want_n;
    for (i = 0U; ok && i < count; ++i) {
        const size_t len = ends[i] - start;
        ok = len == strlen(want[i]) && memcmp(text + start, want[i], len) == 0;
        start = ends[i];
    }
    CHECK(ok, what);
}

static void check_rules(void)
{
    static const char *const a[] = {"int", " x", " ", "=", " ", "10", ";"};
    static const char *const b[] = {"123", "45"};
    static const char *const c[] = {"a", "\r\n\n", " ", " b"};
    static const char *const d[] = {"\xd9\x85\xd9\x8e\xd8\xb1\xd9\x92\xd8\xad\xd9\x8e\xd8\xa8\xd9\x8b\xd8\xa7",
                                    " \xd8\xa8\xd9\x90\xd9\x83\xd9\x8f\xd9\x85\xd9\x92"};
    static const char *const e[] = {"\xd9\xa2\xd9\xa0\xd9\xa2", "\xd9\xa6"};
    static const char *const f[] = {"a", "\xd8\x8c", " b"};
    static const char *const g[] = {"\xff", "\xfe", "a", "\xd9"};
    static const char *const h[] = {"x", "\xe2\x80\xae", "y"};
    static const char *const i[] = {"a", " ", "b"};
    static const char *const j[] = {"for", " ", "(", "i", " ", "+=", " ", "2", ")", " ", "{", "\n", "    ", "->"};
    static const char *const k[] = {"\xd9\x84\xd8\xa7\xe2\x80\x8c\xd9\x85"}; /* ZWNJ stays in the word */
    char longrun[301];
    size_t ends[8], count = 0U;
    expect_chunks(1, "int x = 10;", a, 7U, "code line, space prefix on");
    expect_chunks(1, "12345", b, 2U, "digits in groups of 3");
    expect_chunks(1, "a\r\n\n  b", c, 4U, "newline run; last space joins the word");
    expect_chunks(1, "\xd9\x85\xd9\x8e\xd8\xb1\xd9\x92\xd8\xad\xd9\x8e\xd8\xa8\xd9\x8b\xd8\xa7 \xd8\xa8\xd9\x90\xd9\x83\xd9\x8f\xd9\x85\xd9\x92",
                  d, 2U, "Arabic diacritics stay inside the word");
    expect_chunks(1, "\xd9\xa2\xd9\xa0\xd9\xa2\xd9\xa6", e, 2U, "Arabic-Indic digits group by 3");
    expect_chunks(1, "a\xd8\x8c b", f, 3U, "Arabic comma is punctuation");
    expect_chunks(1, "\xff\xfe" "a\xd9", g, 4U, "malformed and truncated bytes stand alone");
    expect_chunks(1, "x\xe2\x80\xaey", h, 3U, "bidi override stands alone");
    expect_chunks(0, "a b", i, 3U, "space prefix off");
    expect_chunks(1, "for (i += 2) {\n    ->", j, 14U, "operators and indentation");
    expect_chunks(1, "\xd9\x84\xd8\xa7\xe2\x80\x8c\xd9\x85", k, 1U, "zero-width non-joiner joins");
    memset(longrun, 'a', 300U);
    longrun[300] = '\0';
    CHECK(niyah_tokenizer_v2_chunks(0U, (const uint8_t *)longrun, 300U, ends, 8U, &count) == NIYAH_OK &&
          count == 3U && ends[0] == 128U && ends[1] == 256U && ends[2] == 300U, "runs cut at 128 bytes");
}

static void check_chunks_vs_reference(void)
{
    unsigned round;
    for (round = 0U; round < 400U; ++round) {
        const size_t n = 1U + rnd() % 2000U;
        uint8_t *in = make_input(n, round % 3U);
        const int prefix = (int)(round & 1U);
        size_t *want = malloc((n + 1U) * sizeof(size_t));
        size_t *got = malloc((n + 1U) * sizeof(size_t));
        size_t wn = ref_chunks(in, n, prefix, want), gn = 0U;
        CHECK(niyah_tokenizer_v2_chunks(prefix ? 1U : 0U, in, n, got, n + 1U, &gn) == NIYAH_OK, "chunks call");
        CHECK(gn == wn && memcmp(got, want, wn * sizeof(size_t)) == 0, "chunks match the reference");
        free(in);
        free(want);
        free(got);
    }
}

static NiyahTokenizer *train_stream(const uint8_t *in, size_t n, const NiyahTokenizerV2Config *cfg, size_t max_piece)
{
    NiyahChunkCounter *c = NULL;
    NiyahTokenizer *tok = NULL;
    size_t at = 0U;
    if (niyah_chunk_counter_create(cfg->flags, &c) != NIYAH_OK) return NULL;
    while (at < n) {
        size_t piece = 1U + rnd() % max_piece;
        if (piece > n - at) piece = n - at;
        if (niyah_chunk_counter_feed(c, in + at, piece) != NIYAH_OK) break;
        at += piece;
    }
    if (at == n && niyah_tokenizer_train_v2(c, cfg, &tok) != NIYAH_OK) tok = NULL;
    niyah_chunk_counter_destroy(c);
    return tok;
}

static int same_identity(const NiyahTokenizer *a, const NiyahTokenizer *b)
{
    uint8_t x[32], y[32];
    return a != NULL && b != NULL && niyah_tokenizer_identity_sha256(a, x) == NIYAH_OK &&
           niyah_tokenizer_identity_sha256(b, y) == NIYAH_OK && memcmp(x, y, 32U) == 0;
}

static void check_training_and_encoding(void)
{
    unsigned round;
    for (round = 0U; round < 60U; ++round) {
        const size_t n = 50U + rnd() % 5000U;
        uint8_t *in = make_input(n, round % 3U);
        NiyahTokenizerV2Config cfg;
        NiyahTokenizer *tok = NULL, *streamed;
        uint32_t *want;
        size_t wn, k;
        cfg.target_vocab_size = 288U + rnd() % 400U;
        cfg.min_pair_frequency = 1U + rnd() % 3U;
        cfg.flags = (round & 1U) ? NIYAH_TOKENIZER_V2_SPACE_PREFIX : 0U;
        want = malloc(((size_t)cfg.target_vocab_size + 1U) * 3U * sizeof(uint32_t));
        wn = ref_train(in, n, (int)(round & 1U), cfg.target_vocab_size, cfg.min_pair_frequency, want);
        CHECK(niyah_tokenizer_train_v2_bytes(in, n, &cfg, &tok) == NIYAH_OK && tok != NULL, "train v2");
        if (tok == NULL) { free(in); free(want); continue; }
        CHECK(niyah_tokenizer_version(tok) == 2U && niyah_tokenizer_base_vocab_size(tok) == 288U, "version 2, base 288");
        CHECK(niyah_tokenizer_merge_count(tok) == wn, "same number of merges as the reference");
        for (k = 0U; k < wn && k < niyah_tokenizer_merge_count(tok); ++k) {
            uint32_t l, r, o;
            (void)niyah_tokenizer_merge_at(tok, k, &l, &r, &o);
            CHECK(l == want[3U * k] && r == want[3U * k + 1U] && o == want[3U * k + 2U], "same merge as the reference");
        }
        streamed = train_stream(in, n, &cfg, 1U + rnd() % 300U);
        CHECK(same_identity(tok, streamed), "fed in random pieces gives the same tokenizer");
        niyah_tokenizer_destroy(streamed);

        for (k = 0U; k < 8U; ++k) {
            const size_t m = rnd() % 3000U;
            uint8_t *text = make_input(m == 0U ? 1U : m, (unsigned)(k % 3U));
            uint32_t *ref = malloc((m + 1U) * sizeof(uint32_t));
            uint32_t *got = malloc((m + 1U) * sizeof(uint32_t));
            uint32_t *par = NULL;
            uint8_t *back = malloc(m + 1U);
            size_t rn = ref_encode(tok, text, m, (int)(round & 1U), ref), gn = 0U, pn = 0U, bn = 0U, q;
            int special = 0;
            CHECK(niyah_tokenizer_encode(tok, text, m, got, m + 1U, &gn) == NIYAH_OK, "encode");
            CHECK(gn == rn && memcmp(got, ref, rn * sizeof(uint32_t)) == 0, "encode matches the reference");
            CHECK(niyah_tokenizer_encode_alloc(tok, text, m, 1U + rnd() % 12U, &par, &pn) == NIYAH_OK &&
                  pn == gn && (gn == 0U || memcmp(par, got, gn * sizeof(uint32_t)) == 0), "encode_alloc matches encode");
            for (q = 0U; q < gn; ++q) special |= niyah_tokenizer_is_special(tok, got[q]);
            CHECK(!special, "text never encodes to a special token");
            CHECK(niyah_tokenizer_decode(tok, got, gn, back, m + 1U, &bn) == NIYAH_OK && bn == m &&
                  memcmp(back, text, m) == 0, "decode gives back the exact bytes");
            free(text); free(ref); free(got); free(par); free(back);
        }
        niyah_tokenizer_destroy(tok);
        free(in);
        free(want);
    }
}

static void check_threads(void)
{
    const size_t n = 6U * 1024U * 1024U;
    uint8_t *in = make_input(n, 0U);
    NiyahTokenizerV2Config cfg = {2048U, 2U, NIYAH_TOKENIZER_V2_SPACE_PREFIX};
    NiyahTokenizer *tok = NULL;
    uint32_t *one = NULL;
    size_t one_n = 0U;
    unsigned t;
    CHECK(niyah_tokenizer_train_v2_bytes(in, 2U * 1024U * 1024U, &cfg, &tok) == NIYAH_OK, "train for threads");
    CHECK(tok != NULL && niyah_tokenizer_encode_alloc(tok, in, n, 1U, &one, &one_n) == NIYAH_OK, "encode 1 thread");
    for (t = 2U; t <= 12U && tok != NULL; ++t) {
        uint32_t *many = NULL;
        size_t many_n = 0U;
        CHECK(niyah_tokenizer_encode_alloc(tok, in, n, t, &many, &many_n) == NIYAH_OK && many_n == one_n &&
              memcmp(many, one, one_n * sizeof(uint32_t)) == 0, "same tokens for every thread count");
        free(many);
    }
    free(one);
    niyah_tokenizer_destroy(tok);
    free(in);
}

static void check_specials_and_files(const char *dir)
{
    static const uint8_t text[] = "int main(void) { return 0; }\n\xd9\x85\xd9\x86 \xd9\x8a\xd9\x85\xd9\x84\xd9\x83\n";
    NiyahTokenizerV2Config cfg = {400U, 1U, NIYAH_TOKENIZER_V2_SPACE_PREFIX};
    NiyahTokenizer *tok = NULL, *back = NULL, *bad = NULL;
    char path[1024];
    uint32_t mixed[4];
    uint8_t out[8];
    size_t out_n = 0U;
    FILE *f;
    unsigned char buf[65536];
    size_t size;

    CHECK(niyah_tokenizer_train_v2_bytes(text, sizeof text - 1U, &cfg, &tok) == NIYAH_OK, "train small");
    if (tok == NULL) return;
    CHECK(niyah_tokenizer_is_special(tok, NIYAH_TOKEN_TOOL_CALL_BEGIN) && niyah_tokenizer_is_special(tok, 287U) &&
          !niyah_tokenizer_is_special(tok, 288U) && !niyah_tokenizer_is_special(tok, 'a'), "special id range 256..287");
    mixed[0] = NIYAH_TOKEN_TOOL_CALL_BEGIN;
    mixed[1] = 'o';
    mixed[2] = 'k';
    mixed[3] = NIYAH_TOKEN_TOOL_CALL_END;
    CHECK(niyah_tokenizer_decode(tok, mixed, 4U, out, sizeof out, &out_n) == NIYAH_OK && out_n == 2U &&
          out[0] == 'o' && out[1] == 'k', "special tokens decode to no bytes");

    snprintf(path, sizeof path, "%s/v2-roundtrip.tok", dir);
    CHECK(niyah_tokenizer_save(tok, path) == NIYAH_OK, "save v2");
    CHECK(niyah_tokenizer_load(path, &back) == NIYAH_OK && same_identity(tok, back) &&
          niyah_tokenizer_version(back) == 2U, "load v2 gives the same tokenizer");
    niyah_tokenizer_destroy(back);

    f = fopen(path, "rb");
    size = f != NULL ? fread(buf, 1U, sizeof buf, f) : 0U;
    if (f != NULL) fclose(f);
    CHECK(size > 52U, "read saved file");
    {
        /* Each corruption is checked before the checksum, or caught by it. */
        static const struct { size_t at; unsigned char value; const char *what; } k_bad[] = {
            {12U, 2U, "unknown flag bit"},
            {28U, 9U, "unknown rules number"},
            {16U, 3U, "wrong base vocabulary"},
            {32U, 0x01U, "merge using a special id (left = 257)"}
        };
        size_t b;
        for (b = 0U; b < sizeof k_bad / sizeof k_bad[0]; ++b) {
            unsigned char copy[65536];
            memcpy(copy, buf, size);
            copy[k_bad[b].at] = k_bad[b].value;
            if (k_bad[b].at == 32U) copy[33] = 0x01U; /* left = 0x0101 = 257 */
            f = fopen(path, "wb");
            if (f != NULL) { fwrite(copy, 1U, size, f); fclose(f); }
            bad = (NiyahTokenizer *)1;
            CHECK(niyah_tokenizer_load(path, &bad) == NIYAH_ERR_CORRUPT_DATA && bad == NULL, k_bad[b].what);
        }
    }
    remove(path);
    niyah_tokenizer_destroy(tok);
}

static void check_v1_still_v1(void)
{
    static const uint8_t corpus[] = "banana banana bandana banana";
    NiyahTokenizerTrainConfig cfg = {270U, 2U};
    NiyahTokenizer *tok = NULL;
    CHECK(niyah_tokenizer_train(corpus, sizeof corpus - 1U, &cfg, &tok) == NIYAH_OK &&
          niyah_tokenizer_version(tok) == 1U && niyah_tokenizer_base_vocab_size(tok) == 258U &&
          !niyah_tokenizer_is_special(tok, 258U) && niyah_tokenizer_is_special(tok, NIYAH_TOKEN_EOS),
          "v1 tokenizers stay version 1 with base 258");
    niyah_tokenizer_destroy(tok);
}

int main(int argc, char **argv)
{
    check_rules();
    check_chunks_vs_reference();
    check_training_and_encoding();
    check_threads();
    check_specials_and_files(argc > 1 ? argv[1] : ".");
    check_v1_still_v1();
    printf("NIYAH_TOKENIZER_V2_TEST=%s checks=%d failed=%d\n", g_failed == 0 ? "PASS" : "FAIL", g_checks, g_failed);
    return g_failed != 0;
}
