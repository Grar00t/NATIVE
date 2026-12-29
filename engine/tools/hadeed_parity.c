/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* hadeed-parity: checks that Hadeed's `ai` command generates the same token
 * ids as Niyah's own generator, up to the stop point.
 *
 * For each line of the fixture (hadeed/tests/ai_parity.tsv):
 *   prompt <TAB> stop <TAB> tokens <TAB> space-separated ids
 * it runs niyah_generate_ex (greedy, 64 tokens, EOS 257) on the checkpoint,
 * and Hadeed's llm.c with ai_guard.h on the exported GGUF, in the same loop
 * as ai_answer() in hadeed/desktop/main.c. Both must give the fixture's ids,
 * stop and count. It also prints the lowest entropy Niyah's entropy rule
 * would have seen at any step, since Hadeed does not port that rule.
 *
 * Build (from the repo root):
 *   gcc -O2 -std=c11 -Wall -Wextra -Werror -Ihadeed/desktop -Iengine/include \
 *       hadeed/desktop/llm.c engine/tools/hadeed_parity.c \
 *       build/engine-omp/libniyah.a -lm -fopenmp -o build/hadeed-parity
 * Run:
 *   build/hadeed-parity TOK CKPT GGUF hadeed/tests/ai_parity.tsv
 *   build/hadeed-parity --write TOK CKPT GGUF FILE.tsv < prompts.txt  (makes a fixture)
 */
#include "llm.h"
#include "ai_guard.h"
#include "niyah/niyah.h"
#include "niyah/tokenizer.h"
#include "niyah/checkpoint.h"
#include "niyah/decode.h"
#include "niyah/generate.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NEW 64U
#define EOS_ID 257U
#define BOS_ID 256U

/* Niyah's reasons, written with the names Hadeed's stop line uses. */
static const char *niyah_stop(const NiyahGenerationResult *res, const NiyahGenerationStopReport *rep)
{
    if (res->stopped_on_eos) return "EOS";
    switch (rep->reason) {
    case NIYAH_STOP_TOKEN_BUDGET: return "MAX_TOKENS";
    case NIYAH_STOP_SINGLE_TOKEN_LOOP: return "SINGLE_TOKEN_LOOP";
    case NIYAH_STOP_MULTI_TOKEN_LOOP: return "MULTI_TOKEN_LOOP";
    case NIYAH_STOP_ENTROPY_FLOOR: return "ENTROPY_FLOOR";
    case NIYAH_STOP_NONE: return res->generated_tokens >= MAX_NEW ? "MAX_TOKENS" : "NONE";
    default: return "OTHER";
    }
}

/* Same formula as niyah_generation_entropy: nats, softmax of raw logits. */
static double entropy_nats(const float *s, size_t n)
{
    double max = s[0], sum = 0.0, w = 0.0;
    for (size_t i = 1; i < n; ++i) if (s[i] > max) max = s[i];
    for (size_t i = 0; i < n; ++i) {
        const double e = exp((double)s[i] - max);
        sum += e;
        w += e * ((double)s[i] - max);
    }
    return log(sum) - w / sum;
}

struct run {
    char stop[32];
    unsigned count;
    unsigned ids[MAX_NEW];
};

static void format_ids(char *out, size_t size, const unsigned *ids, unsigned n)
{
    size_t u = 0;
    out[0] = '\0';
    for (unsigned i = 0; i < n && u < size; ++i)
        u += (size_t)snprintf(out + u, size - u, i ? " %u" : "%u", ids[i]);
}

int main(int argc, char **argv)
{
    int write = argc > 1 && !strcmp(argv[1], "--write");
    char **a = argv + write;
    if (argc - write != 5) {
        fprintf(stderr, "usage: hadeed-parity [--write] TOK CKPT GGUF FIXTURE.tsv\n");
        return 2;
    }
    NiyahTokenizer *tok = 0;
    if (niyah_tokenizer_load(a[1], &tok) != NIYAH_OK) { fprintf(stderr, "cannot load %s\n", a[1]); return 1; }
    NiyahModel model;
    memset(&model, 0, sizeof model);
    if (niyah_checkpoint_load_model_with_tokenizer(a[2], tok, &model) != NIYAH_OK) {
        fprintf(stderr, "cannot load %s\n", a[2]);
        return 1;
    }
    NiyahKVCache cache;
    memset(&cache, 0, sizeof cache);
    size_t wf = 0;
    if (niyah_kv_cache_create(&cache, &model.config) != NIYAH_OK ||
        niyah_generation_workspace_floats(&model.config, &wf) != NIYAH_OK) return 1;
    float *ws = malloc(wf * sizeof *ws);

    FILE *f = fopen(a[3], "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", a[3]); return 1; }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *file = aligned_alloc(32, ((size_t)n + 31) / 32 * 32);
    if (!ws || !file || fread(file, 1, (size_t)n, f) != (size_t)n) return 1;
    fclose(f);
    const size_t work_size = 32u << 20;
    void *work = aligned_alloc(16, work_size);
    struct llm *m = 0;
    const char *wrong = llm_open(&m, file, (size_t)n, work, work_size);
    if (wrong) { fprintf(stderr, "llm_open: %s\n", wrong); return 1; }

    FILE *in = write ? stdin : fopen(a[4], "r");
    FILE *out = write ? fopen(a[4], "w") : 0;
    if (!in || (write && !out)) { fprintf(stderr, "cannot open %s\n", a[4]); return 1; }
    static char line[8192];
    int checked = 0, failed = 0;
    while (fgets(line, sizeof line, in)) {
        size_t L = strlen(line);
        while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = '\0';
        if (!L || line[0] == '#') continue;
        char *prompt = line, *want_stop = 0, *want_count = 0, *want_ids = 0;
        if (!write) {
            want_stop = strchr(prompt, '\t');
            if (want_stop) *want_stop++ = '\0';
            want_count = want_stop ? strchr(want_stop, '\t') : 0;
            if (want_count) *want_count++ = '\0';
            want_ids = want_count ? strchr(want_count, '\t') : 0;
            if (want_ids) *want_ids++ = '\0';
            if (!want_ids) { fprintf(stderr, "bad fixture line: %s\n", prompt); return 1; }
        }

        /* Niyah */
        uint32_t nt[600];
        size_t nn = 0;
        nt[0] = BOS_ID;
        if (niyah_tokenizer_encode(tok, (const uint8_t *)prompt, strlen(prompt), nt + 1, 599, &nn) != NIYAH_OK)
            return 1;
        ++nn;
        NiyahGenerationConfig gc;
        memset(&gc, 0, sizeof gc);
        gc.max_new_tokens = MAX_NEW;
        gc.eos_token = EOS_ID;
        gc.stop_on_eos = 1;
        gc.sampler.temperature = 0.0f;
        uint32_t outids[MAX_NEW];
        NiyahGenerationResult res;
        NiyahGenerationStopReport rep;
        memset(&res, 0, sizeof res);
        memset(&rep, 0, sizeof rep);
        niyah_kv_cache_reset(&cache);
        if (niyah_generate_ex(&model, &cache, nt, nn, &gc, outids, MAX_NEW, &res, ws, wf, &rep) != NIYAH_OK) {
            fprintf(stderr, "niyah_generate_ex failed\n");
            return 1;
        }
        struct run ny;
        snprintf(ny.stop, sizeof ny.stop, "%s", niyah_stop(&res, &rep));
        ny.count = (unsigned)res.generated_tokens;
        for (unsigned i = 0; i < ny.count; ++i) ny.ids[i] = outids[i];

        /* Hadeed: the loop of ai_answer() */
        static int tokens[256];
        static char text[MAX_NEW * 64];
        static size_t ends[MAX_NEW];
        struct run hd;
        const int count = llm_prompt(m, prompt, tokens, 256);
        llm_reset(m);
        const float *s = 0;
        for (int i = 0; i < count; ++i) s = llm_eval(m, tokens[i]);
        struct ai_guard g;
        ai_guard_init(&g, MAX_NEW);
        uint64_t seed = 1;
        size_t used = 0;
        unsigned gen = 0;
        double lowest = 1e9;
        while (g.stop == AI_STOP_NONE) {
            if (!s) { g.stop = AI_STOP_CONTEXT_FULL; break; }
            const double e = entropy_nats(s, 16384);
            if (e < lowest) lowest = e;
            const int t = llm_pick(m, s, 0U, &seed);
            if (llm_is_end(m, t)) { hd.ids[gen] = (unsigned)t; ends[gen++] = used; g.stop = AI_STOP_EOS; break; }
            char piece[64];
            const size_t len = llm_piece(m, t, piece, sizeof piece);
            for (size_t b = 0; b < len && used < sizeof text; ++b) text[used++] = piece[b];
            hd.ids[gen] = (unsigned)t;
            ends[gen++] = used;
            if (ai_guard_token(&g, t) != AI_STOP_NONE) break;
            s = llm_eval(m, t);
        }
        snprintf(hd.stop, sizeof hd.stop, "%s", ai_stop_name(g.stop));
        hd.count = gen;
        int dots = 0;
        const size_t shown = ai_shown(&g, text, ends, gen, &dots);

        static char ny_ids[MAX_NEW * 8], hd_ids[MAX_NEW * 8];
        format_ids(ny_ids, sizeof ny_ids, ny.ids, ny.count);
        format_ids(hd_ids, sizeof hd_ids, hd.ids, hd.count);
        ++checked;
        if (write) {
            fprintf(out, "%s\t%s\t%u\t%s\n", prompt, ny.stop, ny.count, ny_ids);
            printf("%s\t%s\t%u\n", prompt, ny.stop, ny.count);
            continue;
        }
        const int niyah_ok = !strcmp(ny.stop, want_stop) && ny.count == (unsigned)atoi(want_count) &&
                             !strcmp(ny_ids, want_ids);
        const int hadeed_ok = !strcmp(hd.stop, want_stop) && hd.count == (unsigned)atoi(want_count) &&
                              !strcmp(hd_ids, want_ids);
        printf("%s %s stop=%s tokens=%u niyah=%s hadeed=%s lowest_entropy=%.4f nats\n  shown: %.*s%s\n",
               niyah_ok && hadeed_ok ? "PASS" : "FAIL", prompt, want_stop, (unsigned)atoi(want_count),
               niyah_ok ? "same" : "DIFFERENT", hadeed_ok ? "same" : "DIFFERENT", lowest, (int)shown, text,
               dots ? "..." : "");
        if (!niyah_ok) printf("  niyah : %s %u %s\n", ny.stop, ny.count, ny_ids);
        if (!hadeed_ok) printf("  hadeed: %s %u %s\n", hd.stop, hd.count, hd_ids);
        if (!(niyah_ok && hadeed_ok)) ++failed;
    }
    printf("hadeed-parity: %d prompts, %d failed\n", checked, failed);
    return failed != 0 || checked == 0;
}
