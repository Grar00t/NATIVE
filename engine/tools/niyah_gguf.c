/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* niyah-gguf: writes a Niyah checkpoint and its v2 tokenizer as a GGUF file
 * of the "llama" architecture, so Hadeed's `ai` command can run it.
 *
 *   niyah-gguf --tokenizer TOK --checkpoint CKPT --out FILE.gguf [--f16]
 *
 * Niyah's layers are already the llama layout (RMSNorm, interleaved RoPE with
 * base 10000, SwiGLU, grouped-query attention, rows = outputs), so weights are
 * copied as they are. The tokenizer becomes a byte-pair ("gpt2") vocabulary:
 * token strings are the bytes each id decodes to, in GPT-2's printable byte
 * coding, and the merges keep Niyah's order. Ids 256..287 (special) become
 * control tokens. Two ids that decode to the same bytes cannot be told apart
 * in that format: the tool refuses such a tokenizer rather than write a file
 * that encodes differently. Segment embeddings are refused for the same
 * reason (llama has none). */
#include "niyah/checkpoint.h"
#include "niyah/niyah.h"
#include "niyah/tokenizer.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ALIGN 32U

static FILE *out_file;
static uint64_t written;

static void put(const void *p, size_t n)
{
    if (fwrite(p, 1, n, out_file) != n) { perror("write"); exit(1); }
    written += n;
}
static void put_u32(uint32_t v) { put(&v, 4); }
static void put_u64(uint64_t v) { put(&v, 8); }
static void put_str(const char *s, size_t n) { put_u64(n); put(s, n); }
static void put_key(const char *k, uint32_t type) { put_str(k, strlen(k)); put_u32(type); }
static void kv_u32(const char *k, uint32_t v) { put_key(k, 4); put_u32(v); }
static void kv_f32(const char *k, float v) { put_key(k, 6); put(&v, 4); }
static void kv_bool(const char *k, int v) { unsigned char b = (unsigned char)(v != 0); put_key(k, 7); put(&b, 1); }
static void kv_str(const char *k, const char *v) { put_key(k, 8); put_str(v, strlen(v)); }

/* GPT-2 writes every byte as a printable character. */
static unsigned code_of_byte(unsigned b)
{
    if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || b >= 174) return b;
    unsigned n = 0;
    for (unsigned c = 0; c < b; ++c)
        if (!((c >= 33 && c <= 126) || (c >= 161 && c <= 172) || c >= 174)) ++n;
    return 256 + n;
}

/* The GPT-2 coding of bytes, as UTF-8. Returns its length. */
static size_t gpt2_text(const unsigned char *b, size_t n, char *out)
{
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        const unsigned c = code_of_byte(b[i]);
        if (c < 128) out[k++] = (char)c;
        else { out[k++] = (char)(0xc0 | c >> 6); out[k++] = (char)(0x80 | (c & 63)); }
    }
    return k;
}

struct tok_entry { unsigned char *bytes; size_t n; };

static const char *const special_names[32] = {
    "<|bos|>", "<|eos|>", "<|pad|>", "<|tool_call|>", "<|/tool_call|>", "<|tool_result|>",
    "<|/tool_result|>", "<|file|>", "<|/file|>", "<|path|>", "<|/path|>", "<|system|>",
    "<|/system|>", "<|user|>", "<|/user|>", "<|assistant|>", "<|/assistant|>",
};

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int cmp_entry(const void *a, const void *b)
{
    const struct tok_entry *x = *(const struct tok_entry *const *)a, *y = *(const struct tok_entry *const *)b;
    if (x->n != y->n) return x->n < y->n ? -1 : 1;
    return memcmp(x->bytes, y->bytes, x->n);
}

static void tensor_info(const char *name, uint64_t cols, uint64_t rows, uint32_t type, uint64_t *offset)
{
    put_str(name, strlen(name));
    put_u32(rows > 1 ? 2U : 1U);
    put_u64(cols);
    if (rows > 1) put_u64(rows);
    put_u32(type);
    put_u64(*offset);
    const uint64_t bytes = cols * rows * (type == 1 ? 2U : 4U);
    *offset += (bytes + ALIGN - 1) / ALIGN * ALIGN;
}

static uint16_t to_half(float f)
{
    _Float16 h = (_Float16)f;
    uint16_t u;
    memcpy(&u, &h, 2);
    return u;
}

static void tensor_data(const float *w, uint64_t count, int f16)
{
    if (f16) for (uint64_t i = 0; i < count; ++i) { const uint16_t h = to_half(w[i]); put(&h, 2); }
    else put(w, count * 4);
    static const unsigned char zero[ALIGN];
    const uint64_t pad = (ALIGN - written % ALIGN) % ALIGN;
    put(zero, pad);
}

int main(int argc, char **argv)
{
    const char *tok_path = 0, *ckpt_path = 0, *out_path = 0;
    int f16 = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--tokenizer") && i + 1 < argc) tok_path = argv[++i];
        else if (!strcmp(argv[i], "--checkpoint") && i + 1 < argc) ckpt_path = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp(argv[i], "--f16")) f16 = 1;
        else { fprintf(stderr, "usage: %s --tokenizer TOK --checkpoint CKPT --out FILE.gguf [--f16]\n", argv[0]); return 2; }
    }
    if (!tok_path || !ckpt_path || !out_path) { fprintf(stderr, "missing --tokenizer, --checkpoint or --out\n"); return 2; }

    /* The tokenizer file: 32-byte header, 12 bytes per merge, 8-byte footer.
     * Read here for the merge order; Niyah's loader checks it too. */
    FILE *tf = fopen(tok_path, "rb");
    if (!tf) { perror(tok_path); return 1; }
    fseek(tf, 0, SEEK_END);
    const long tsize = ftell(tf);
    fseek(tf, 0, SEEK_SET);
    unsigned char *tb = malloc((size_t)tsize);
    if (!tb || fread(tb, 1, (size_t)tsize, tf) != (size_t)tsize) { fprintf(stderr, "cannot read %s\n", tok_path); return 1; }
    fclose(tf);
    if (tsize < 36 || memcmp(tb, "NIYAHTOK", 8) || rd32(tb + 8) != 2 || rd32(tb + 16) != 288) {
        fprintf(stderr, "%s is not a Niyah v2 tokenizer\n", tok_path); return 1;
    }
    const uint32_t vocab = rd32(tb + 20), nmerges = rd32(tb + 24);
    if ((uint64_t)32 + (uint64_t)nmerges * 12 + 8 != (uint64_t)tsize || vocab != 288 + nmerges) {
        fprintf(stderr, "unexpected tokenizer layout\n"); return 1;
    }

    NiyahTokenizer *tok = 0;
    if (niyah_tokenizer_load(tok_path, &tok) != NIYAH_OK) { fprintf(stderr, "Niyah refused the tokenizer\n"); return 1; }
    NiyahModel model;
    memset(&model, 0, sizeof model);
    if (niyah_checkpoint_load_model_with_tokenizer(ckpt_path, tok, &model) != NIYAH_OK) {
        fprintf(stderr, "Niyah refused the checkpoint (or it does not belong to this tokenizer)\n"); return 1;
    }
    const NiyahModelConfig *c = &model.config;
    if (c->vocab_size != vocab) { fprintf(stderr, "checkpoint vocabulary %u != tokenizer %u\n", c->vocab_size, vocab); return 1; }
    if (c->n_segments) { fprintf(stderr, "segment embeddings have no llama equivalent\n"); return 1; }

    /* Every id's bytes: 0..255 are bytes, 256..287 special, then merges. */
    struct tok_entry *e = calloc(vocab, sizeof *e);
    if (!e) return 1;
    for (uint32_t i = 0; i < 256; ++i) { e[i].bytes = malloc(1); e[i].bytes[0] = (unsigned char)i; e[i].n = 1; }
    for (uint32_t m = 0; m < nmerges; ++m) {
        const unsigned char *p = tb + 32 + 12 * (size_t)m;
        const uint32_t l = rd32(p), r = rd32(p + 4), id = rd32(p + 8);
        if (id != 288 + m || l >= id || r >= id || (l >= 256 && l < 288) || (r >= 256 && r < 288)) {
            fprintf(stderr, "merge %u is not in the expected form\n", m); return 1;
        }
        e[id].n = e[l].n + e[r].n;
        e[id].bytes = malloc(e[id].n);
        memcpy(e[id].bytes, e[l].bytes, e[l].n);
        memcpy(e[id].bytes + e[l].n, e[r].bytes, e[r].n);
    }
    { /* refuse two ids with the same bytes */
        struct tok_entry **sorted = malloc((size_t)nmerges * sizeof *sorted);
        for (uint32_t m = 0; m < nmerges; ++m) sorted[m] = &e[288 + m];
        qsort(sorted, nmerges, sizeof *sorted, cmp_entry);
        uint32_t dups = 0;
        for (uint32_t m = 1; m < nmerges; ++m)
            if (!cmp_entry(&sorted[m - 1], &sorted[m])) ++dups;
        free(sorted);
        if (dups) { fprintf(stderr, "%u merged tokens share their bytes with another; GGUF byte-pairs cannot hold that\n", dups); return 1; }
    }

    NiyahModelLayout *L = &model.layout;
    const uint32_t layers = c->n_layers, dim = c->embedding_dim, ffn = c->ffn_hidden_dim;
    const uint32_t kv_dim = (uint32_t)L->kv_dim;
    const uint32_t ntensors = 2U + (c->tie_word_embeddings ? 0U : 1U) + 9U * layers;

    out_file = fopen(out_path, "wb");
    if (!out_file) { perror(out_path); return 1; }
    put("GGUF", 4);
    put_u32(3);
    put_u64(ntensors);
    put_u64(20);
    kv_str("general.architecture", "llama");
    kv_str("general.name", "niyah");
    kv_u32("general.alignment", ALIGN);
    kv_u32("llama.block_count", layers);
    kv_u32("llama.embedding_length", dim);
    kv_u32("llama.feed_forward_length", ffn);
    kv_u32("llama.attention.head_count", c->n_heads);
    kv_u32("llama.attention.head_count_kv", c->n_kv_heads);
    kv_u32("llama.rope.dimension_count", (uint32_t)L->head_dim);
    kv_u32("llama.context_length", c->context_length);
    kv_f32("llama.rope.freq_base", 10000.0f);
    kv_f32("llama.attention.layer_norm_rms_epsilon", c->rms_norm_eps);
    kv_str("tokenizer.ggml.model", "gpt2");
    kv_str("tokenizer.ggml.pre", "niyah-v2"); /* Hadeed applies the v2 chunk rules */
    kv_u32("tokenizer.ggml.bos_token_id", 256);
    kv_u32("tokenizer.ggml.eos_token_id", 257);
    kv_bool("tokenizer.ggml.add_bos_token", 1);

    char *buf = malloc(4096);
    put_key("tokenizer.ggml.tokens", 9); put_u32(8); put_u64(vocab);
    for (uint32_t i = 0; i < vocab; ++i) {
        if (i >= 256 && i < 288) {
            char name[24];
            const char *s = special_names[i - 256];
            if (!s) { snprintf(name, sizeof name, "<|reserved_%u|>", i - 256); s = name; }
            put_str(s, strlen(s));
            continue;
        }
        if (e[i].n > 1300) { fprintf(stderr, "token %u too long\n", i); return 1; }
        put_str(buf, gpt2_text(e[i].bytes, e[i].n, buf));
    }
    put_key("tokenizer.ggml.token_type", 9); put_u32(5); put_u64(vocab);
    for (uint32_t i = 0; i < vocab; ++i) put_u32(i >= 256 && i < 288 ? 3U : 1U); /* control : normal */
    put_key("tokenizer.ggml.merges", 9); put_u32(8); put_u64(nmerges);
    for (uint32_t m = 0; m < nmerges; ++m) {
        const unsigned char *p = tb + 32 + 12 * (size_t)m;
        const uint32_t l = rd32(p), r = rd32(p + 4);
        size_t k = gpt2_text(e[l].bytes, e[l].n, buf);
        buf[k++] = ' ';
        k += gpt2_text(e[r].bytes, e[r].n, buf + k);
        put_str(buf, k);
    }

    /* Tensor table, then data from the next aligned offset. */
    uint64_t off = 0;
    const uint32_t type = f16 ? 1U : 0U;
    tensor_info("token_embd.weight", dim, vocab, type, &off);
    tensor_info("output_norm.weight", dim, 1, 0, &off);
    if (!c->tie_word_embeddings) tensor_info("output.weight", dim, vocab, type, &off);
    char name[64];
    for (uint32_t l = 0; l < layers; ++l) {
#define T(what, cols, rows, ty) do { snprintf(name, sizeof name, "blk.%u." what ".weight", l); tensor_info(name, cols, rows, ty, &off); } while (0)
        T("attn_norm", dim, 1, 0);
        T("attn_q", dim, dim, type);
        T("attn_k", dim, kv_dim, type);
        T("attn_v", dim, kv_dim, type);
        T("attn_output", dim, dim, type);
        T("ffn_norm", dim, 1, 0);
        T("ffn_gate", dim, ffn, type);
        T("ffn_up", dim, ffn, type);
        T("ffn_down", ffn, dim, type);
#undef T
    }
    { static const unsigned char zero[ALIGN]; put(zero, (ALIGN - written % ALIGN) % ALIGN); }

    const float *W = model.weights;
    tensor_data(W + L->token_embedding, (uint64_t)vocab * dim, f16);
    tensor_data(W + L->final_norm, dim, 0);
    if (!c->tie_word_embeddings) tensor_data(W + L->lm_head, (uint64_t)vocab * dim, f16);
    for (uint32_t l = 0; l < layers; ++l) {
        NiyahLayerLayout y;
        if (niyah_model_layer_layout(c, L, l, &y) != NIYAH_OK) { fprintf(stderr, "layer %u layout\n", l); return 1; }
        tensor_data(W + y.attn_norm, dim, 0);
        tensor_data(W + y.wq, (uint64_t)dim * dim, f16);
        tensor_data(W + y.wk, (uint64_t)kv_dim * dim, f16);
        tensor_data(W + y.wv, (uint64_t)kv_dim * dim, f16);
        tensor_data(W + y.wo, (uint64_t)dim * dim, f16);
        tensor_data(W + y.ffn_norm, dim, 0);
        tensor_data(W + y.w_gate, (uint64_t)ffn * dim, f16);
        tensor_data(W + y.w_up, (uint64_t)ffn * dim, f16);
        tensor_data(W + y.w_down, (uint64_t)dim * ffn, f16);
    }
    if (fclose(out_file)) { perror(out_path); return 1; }
    printf("wrote %s: %u layers, width %u, ffn %u, heads %u/%u, vocab %u, %u merges, %s, %llu bytes\n",
           out_path, layers, dim, ffn, c->n_heads, c->n_kv_heads, vocab, nmerges, f16 ? "F16" : "F32",
           (unsigned long long)written);
    niyah_model_destroy(&model);
    return 0;
}
