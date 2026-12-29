/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE. See llm.h. */
#include "llm.h"

/* ---- arithmetic without libm */

static float root(float x) { return __builtin_sqrtf(x); }

static float exponential(float x)
{
    if (x < -87.0f) return 0.0f;
    if (x > 88.0f) x = 88.0f;
    const float k = x * 1.4426950408889634f; /* x / ln 2 */
    int whole = (int)k;
    if ((float)whole > k) --whole;
    const float r = (k - (float)whole) * 0.6931471805599453f;
    const float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.1666666667f + r * (0.0416666667f +
                    r * (0.0083333333f + r * (0.0013888889f + r * 0.0001984127f))))));
    const union { uint32_t u; float f; } two = {(uint32_t)(whole + 127) << 23};
    return p * two.f;
}

static float logarithm(float x) /* x > 0 */
{
    union { float f; uint32_t u; } v = {x};
    int e = (int)(v.u >> 23) - 127;
    v.u = (v.u & 0x007fffffU) | 0x3f800000U;
    if (v.f > 1.41421356f) { v.f *= 0.5f; ++e; }
    const float s = (v.f - 1.0f) / (v.f + 1.0f), s2 = s * s;
    return 2.0f * s * (1.0f + s2 * (0.3333333333f + s2 * (0.2f + s2 * (0.1428571429f + s2 * 0.1111111111f)))) +
           (float)e * 0.6931471805599453f;
}

/* Sine and cosine of an angle of any size a position can give. */
static void turn(double angle, float *sine, float *cosine)
{
    const double half_pi = 1.5707963267948966;
    const long long q = (long long)(angle / half_pi + (angle < 0 ? -0.5 : 0.5));
    const float r = (float)(angle - (double)q * half_pi), r2 = r * r;
    const float s = r * (1.0f + r2 * (-0.1666666664f + r2 * (0.0083333315f + r2 * (-0.000198409f + r2 * 0.0000027526f))));
    const float c = 1.0f + r2 * (-0.5f + r2 * (0.0416666642f + r2 * (-0.001388839f + r2 * 0.000024760f)));
    switch (q & 3) {
    case 0: *sine = s; *cosine = c; break;
    case 1: *sine = c; *cosine = -s; break;
    case 2: *sine = -s; *cosine = -c; break;
    default: *sine = -c; *cosine = s; break;
    }
}

typedef float four __attribute__((vector_size(16)));

static float dot(const float *a, const float *b, int n)
{
    four s0 = {0}, s1 = {0}, x, y;
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        __builtin_memcpy(&x, a + i, 16); __builtin_memcpy(&y, b + i, 16); s0 += x * y;
        __builtin_memcpy(&x, a + i + 4, 16); __builtin_memcpy(&y, b + i + 4, 16); s1 += x * y;
    }
    s0 += s1;
    float sum = s0[0] + s0[1] + s0[2] + s0[3];
    for (; i < n; ++i) sum += a[i] * b[i];
    return sum;
}

/* ---- tensors */

enum { T_F32 = 0, T_F16 = 1, T_Q4_0 = 2, T_Q5_0 = 6, T_Q8_0 = 8, T_Q4_K = 12, T_Q6_K = 14 };

struct tensor { const unsigned char *data; uint64_t cols, rows; uint32_t type; };

/* Values in a block and its bytes; 0 for a format that is not read. */
static unsigned block_of(uint32_t type, size_t *bytes)
{
    switch (type) {
    case T_F32: *bytes = 4; return 1;
    case T_F16: *bytes = 2; return 1;
    case T_Q4_0: *bytes = 18; return 32;
    case T_Q5_0: *bytes = 22; return 32;
    case T_Q8_0: *bytes = 34; return 32;
    case T_Q4_K: *bytes = 144; return 256;
    case T_Q6_K: *bytes = 210; return 256;
    default: *bytes = 0; return 0;
    }
}

static float half(const unsigned char *p)
{
    const uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8;
    const uint32_t sign = (h & 0x8000U) << 16, exp = (h >> 10) & 31U, frac = h & 1023U;
    union { uint32_t u; float f; } v;
    if (!exp) {
        v.f = (float)frac * (1.0f / 16777216.0f);
        v.u |= sign;
    } else {
        v.u = sign | (exp == 31U ? 0x7f800000U : (exp + 112U) << 23) | frac << 13;
    }
    return v.f;
}

/* One row of a matrix, as floats. */
static void row_of(const struct tensor *t, uint64_t row, float *restrict out)
{
    size_t bytes;
    const unsigned per = block_of(t->type, &bytes);
    const uint64_t blocks = t->cols / per;
    const unsigned char *b = t->data + row * blocks * bytes;
    if (t->type == T_F32) {
        __builtin_memcpy(out, b, (size_t)t->cols * 4U);
        return;
    }
    for (uint64_t n = 0; n < blocks; ++n, b += bytes, out += per) {
        switch (t->type) {
        case T_F16:
            *out = half(b);
            break;
        case T_Q4_0: {
            const float d = half(b);
            for (int i = 0; i < 16; ++i) {
                out[i] = d * (float)((b[2 + i] & 15) - 8);
                out[i + 16] = d * (float)((b[2 + i] >> 4) - 8);
            }
            break;
        }
        case T_Q5_0: {
            const float d = half(b);
            const uint32_t high = (uint32_t)b[2] | (uint32_t)b[3] << 8 | (uint32_t)b[4] << 16 | (uint32_t)b[5] << 24;
            for (int i = 0; i < 16; ++i) {
                out[i] = d * (float)(int)((b[6 + i] & 15U) | ((high >> i & 1U) << 4)) - d * 16.0f;
                out[i + 16] = d * (float)(int)((uint32_t)(b[6 + i] >> 4) | ((high >> (i + 16) & 1U) << 4)) - d * 16.0f;
            }
            break;
        }
        case T_Q8_0: {
            const float d = half(b);
            const signed char *const q = (const signed char *)(b + 2);
            for (int i = 0; i < 32; ++i) out[i] = d * (float)q[i];
            break;
        }
        case T_Q4_K: {
            const float d = half(b), low = half(b + 2);
            const unsigned char *const sc = b + 4, *q = b + 16;
            float *y = out;
            for (int group = 0; group < 8; group += 2, q += 32, y += 64) {
                for (int side = 0; side < 2; ++side) {
                    const int j = group + side;
                    const unsigned s = j < 4 ? sc[j] & 63U : (sc[j + 4] & 15U) | (unsigned)(sc[j - 4] >> 6) << 4;
                    const unsigned m = j < 4 ? sc[j + 4] & 63U : (unsigned)(sc[j + 4] >> 4) | (unsigned)(sc[j] >> 6) << 4;
                    const float scale = d * (float)s, least = low * (float)m;
                    for (int i = 0; i < 32; ++i)
                        y[side * 32 + i] = scale * (float)(side ? q[i] >> 4 : q[i] & 15) - least;
                }
            }
            break;
        }
        default: { /* T_Q6_K */
            const unsigned char *lo = b, *hi = b + 128;
            const signed char *sc = (const signed char *)(b + 192);
            const float d = half(b + 208);
            float *y = out;
            for (int part = 0; part < 2; ++part, lo += 64, hi += 32, sc += 8, y += 128) {
                for (int i = 0; i < 32; ++i) {
                    const int s = i / 16;
                    const int q1 = ((lo[i] & 15) | ((hi[i] & 3) << 4)) - 32;
                    const int q2 = ((lo[i + 32] & 15) | ((hi[i] >> 2 & 3) << 4)) - 32;
                    const int q3 = ((lo[i] >> 4) | ((hi[i] >> 4 & 3) << 4)) - 32;
                    const int q4 = ((lo[i + 32] >> 4) | ((hi[i] >> 6 & 3) << 4)) - 32;
                    y[i] = d * (float)sc[s] * (float)q1;
                    y[i + 32] = d * (float)sc[s + 2] * (float)q2;
                    y[i + 64] = d * (float)sc[s + 4] * (float)q3;
                    y[i + 96] = d * (float)sc[s + 6] * (float)q4;
                }
            }
            break;
        }
        }
    }
}

/* ---- the model */

#define LAYERS_MAX 64
#define WIDTH_MAX 4096
#define VOCAB_MAX 200000
#define WORD_MAX 256
#define LLM_WORKERS_MAX 16U

struct layer { struct tensor attn_norm, q, k, v, o, ffn_norm, gate, down, up; };
struct text { const char *s; uint32_t n; };
struct slot { uint32_t id; }; /* index + 1; 0 is empty */

struct llm {
    int layers, width, hidden, heads, kv_heads, head_width, rope_width, context, vocabulary;
    int position, byte_pairs, chunk_rules, add_bos, bos, eos, end_of_turn, frame_start;
    float epsilon, rope_base;
    struct tensor embedding, norm, output;
    struct layer layer[LAYERS_MAX];
    struct text *token, *merge;
    const unsigned char *score, *kind; /* 4 bytes each, in the file */
    struct slot *token_slot, *merge_slot;
    uint32_t token_mask, merge_mask, merges;
    uint32_t row_stride, row_slots;
    float *keys, *values; /* layers x context x (kv_heads * head_width) */
    float *x, *normed, *q, *attended, *mixed, *gated, *lifted, *row, *scores, *weight;
};

static llm_parallel_fn g_llm_parallel;
static void *g_llm_parallel_user;

void llm_set_parallel(llm_parallel_fn fn, void *user)
{
    g_llm_parallel = fn;
    g_llm_parallel_user = user;
}

/* ---- reading the file */

struct reader { const unsigned char *file; size_t size, at; int bad; };

static const unsigned char *take(struct reader *r, uint64_t n)
{
    if (r->bad || n > r->size - r->at) { r->bad = 1; return 0; }
    const unsigned char *const p = r->file + r->at;
    r->at += (size_t)n;
    return p;
}

static uint64_t number(struct reader *r, unsigned bytes)
{
    const unsigned char *const p = take(r, bytes);
    uint64_t v = 0;
    for (unsigned i = 0; p && i < bytes; ++i) v |= (uint64_t)p[i] << (8U * i);
    return v;
}

static struct text string(struct reader *r)
{
    const uint64_t n = number(r, 8);
    const unsigned char *const p = take(r, n);
    return (struct text){(const char *)p, p && n <= 0xffffffU ? (uint32_t)n : 0};
}

static int is(struct text t, const char *word)
{
    uint32_t i = 0;
    for (; i < t.n; ++i)
        if (!word[i] || word[i] != t.s[i]) return 0;
    return !word[i];
}

/* The bytes of a value of a scalar type; 0 for strings and arrays. */
static unsigned scalar(uint32_t type)
{
    static const unsigned char bytes[13] = {1, 1, 2, 2, 4, 4, 4, 1, 0, 0, 8, 8, 8};
    return type < 13 ? bytes[type] : 0;
}

/* ---- memory */

struct arena { unsigned char *at; size_t left; };

static void *give(struct arena *a, uint64_t bytes)
{
    if (bytes > a->left) return 0;
    const size_t n = ((size_t)bytes + 15U) & ~(size_t)15U;
    if (n > a->left) return 0;
    unsigned char *const p = a->at;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
    a->at += n;
    a->left -= n;
    return p;
}

/* ---- tables of strings */

static uint32_t hash(const char *a, uint32_t an, const char *b, uint32_t bn)
{
    uint32_t h = 2166136261U;
    for (uint32_t i = 0; i < an; ++i) h = (h ^ (unsigned char)a[i]) * 16777619U;
    for (uint32_t i = 0; i < bn; ++i) h = (h ^ (unsigned char)b[i]) * 16777619U;
    return h;
}

/* Whether t is a followed by b. */
static int joins(struct text t, const char *a, uint32_t an, const char *b, uint32_t bn)
{
    if (t.n != an + bn) return 0;
    for (uint32_t i = 0; i < an; ++i) if (t.s[i] != a[i]) return 0;
    for (uint32_t i = 0; i < bn; ++i) if (t.s[an + i] != b[i]) return 0;
    return 1;
}

/* The first of equal strings is the one find() returns: the rest are left out,
 * or a file of nothing but equal strings would take the square of its size. */
static void enter(const struct text *all, struct slot *slot, uint32_t mask, uint32_t id)
{
    const struct text t = all[id];
    uint32_t h = hash(t.s, t.n, 0, 0) & mask;
    for (; slot[h].id; h = (h + 1U) & mask)
        if (joins(all[slot[h].id - 1U], t.s, t.n, 0, 0)) return;
    slot[h].id = id + 1U;
}

static int find(const struct text *all, const struct slot *slot, uint32_t mask,
                const char *a, uint32_t an, const char *b, uint32_t bn)
{
    uint32_t h = hash(a, an, b, bn) & mask;
    for (; slot[h].id; h = (h + 1U) & mask)
        if (joins(all[slot[h].id - 1U], a, an, b, bn)) return (int)slot[h].id - 1;
    return -1;
}

static int token_of(const struct llm *m, const char *s, uint32_t n)
{
    return find(m->token, m->token_slot, m->token_mask, s, n, 0, 0);
}

static uint32_t table_mask(uint32_t entries)
{
    uint32_t n = 8;
    while (n < entries * 2U) n *= 2U;
    return n - 1U;
}

/* ---- opening */

struct found { struct text name; uint64_t cols, rows, offset; uint32_t type; };

static int named(struct text name, int layer, const char *what)
{
    char want[64];
    int n = 0;
    if (layer >= 0) {
        for (const char *p = "blk."; *p; ++p) want[n++] = *p;
        if (layer >= 10) want[n++] = (char)('0' + layer / 10);
        want[n++] = (char)('0' + layer % 10);
        want[n++] = '.';
    }
    while (*what && n < 56) want[n++] = *what++;
    for (const char *p = ".weight"; *p; ++p) want[n++] = *p;
    want[n] = '\0';
    return is(name, want);
}

static int place(struct tensor *t, const struct found *f, const unsigned char *data, uint64_t room,
                 uint64_t cols, uint64_t rows)
{
    size_t bytes;
    const unsigned per = block_of(f->type, &bytes);
    if (!per || f->cols != cols || f->rows != rows || cols % per) return 0;
    const uint64_t length = cols / per * bytes * rows; /* both are bounded above */
    if (f->offset > room || length > room - f->offset) return 0;
    *t = (struct tensor){data + f->offset, cols, rows, f->type};
    return 1;
}

const char *llm_open(struct llm **out, const void *file, size_t size, void *work, size_t work_size)
{
    struct arena a = {work, work_size};
    struct reader r = {file, size, 0, 0};
    *out = 0;
    if (number(&r, 4) != 0x46554747U) return "not a GGUF file";
    const uint64_t version = number(&r, 4), tensors = number(&r, 8), keys = number(&r, 8);
    if (version < 2 || version > 3) return "this GGUF version is not read";
    if (tensors > 2048 || keys > 4096) return "the file is damaged";
    struct llm *const m = give(&a, sizeof *m);
    if (!m) return "not enough memory";
    m->rope_base = 10000.0f;
    m->epsilon = 1e-5f;
    m->add_bos = -1;
    m->bos = m->eos = m->end_of_turn = m->frame_start = -1;

    uint64_t layers = 0, width = 0, hidden = 0, heads = 0, kv_heads = 0, rope = 0, context = 0;
    uint64_t alignment = 32, tokens = 0, merges = 0, bos = 1, eos = 2;
    size_t tokens_at = 0, merges_at = 0;
    struct text architecture = {0, 0}, tokenizer = {0, 0}, pre = {0, 0};
    for (uint64_t k = 0; k < keys && !r.bad; ++k) {
        const struct text key = string(&r);
        const uint32_t type = (uint32_t)number(&r, 4);
        if (type == 8) {
            const struct text value = string(&r);
            if (is(key, "general.architecture")) architecture = value;
            else if (is(key, "tokenizer.ggml.model")) tokenizer = value;
            else if (is(key, "tokenizer.ggml.pre")) pre = value;
        } else if (type == 9) {
            const uint32_t each = (uint32_t)number(&r, 4);
            const uint64_t n = number(&r, 8);
            if (n > 1000000) return "the file is damaged";
            if (is(key, "tokenizer.ggml.tokens") && each == 8) {
                /* The scores and types were sized by the first one. */
                if (tokens_at) return "the file is damaged";
                tokens = n;
                tokens_at = r.at;
            }
            if (is(key, "tokenizer.ggml.merges") && each == 8) { merges = n; merges_at = r.at; }
            if (each == 8) {
                for (uint64_t i = 0; i < n && !r.bad; ++i) (void)string(&r);
            } else if (scalar(each)) {
                const unsigned char *const p = take(&r, n * scalar(each));
                if (scalar(each) == 4 && n == tokens) {
                    if (is(key, "tokenizer.ggml.scores")) m->score = p;
                    if (is(key, "tokenizer.ggml.token_type")) m->kind = p;
                }
            } else {
                return "the file is damaged";
            }
        } else {
            const unsigned bytes = scalar(type);
            if (!bytes) return "the file is damaged";
            const uint64_t v = number(&r, bytes);
            const union { uint32_t u; float f; } real = {(uint32_t)v};
            if (is(key, "llama.block_count")) layers = v;
            else if (is(key, "llama.embedding_length")) width = v;
            else if (is(key, "llama.feed_forward_length")) hidden = v;
            else if (is(key, "llama.attention.head_count")) heads = v;
            else if (is(key, "llama.attention.head_count_kv")) kv_heads = v;
            else if (is(key, "llama.rope.dimension_count")) rope = v;
            else if (is(key, "llama.context_length")) context = v;
            else if (is(key, "llama.rope.freq_base") && type == 6) m->rope_base = real.f;
            else if (is(key, "llama.attention.layer_norm_rms_epsilon") && type == 6) m->epsilon = real.f;
            else if (is(key, "general.alignment")) alignment = v;
            else if (is(key, "tokenizer.ggml.bos_token_id")) bos = v;
            else if (is(key, "tokenizer.ggml.eos_token_id")) eos = v;
            else if (is(key, "tokenizer.ggml.add_bos_token")) m->add_bos = v != 0;
        }
    }
    if (r.bad) return "the file is cut short";
    if (!is(architecture, "llama")) return "only the llama architecture is run";
    if (!kv_heads) kv_heads = heads;
    if (!layers || layers > LAYERS_MAX || !width || width > WIDTH_MAX || !hidden || hidden > 4 * WIDTH_MAX ||
        !heads || heads > width || width % heads || kv_heads > heads || heads % kv_heads || !context ||
        !tokens || tokens > VOCAB_MAX || merges > 2 * VOCAB_MAX || !alignment || alignment > 4096 ||
        !(m->rope_base > 1.0f && m->rope_base < 1e9f) || !(m->epsilon > 0.0f && m->epsilon < 1.0f))
        return "the model's sizes are not supported";
    if (!rope) rope = width / heads;
    if (rope > width / heads || rope % 2) return "the model's sizes are not supported";
    m->layers = (int)layers;
    m->width = (int)width;
    m->hidden = (int)hidden;
    m->heads = (int)heads;
    m->kv_heads = (int)kv_heads;
    m->head_width = (int)(width / heads);
    m->rope_width = (int)rope;
    m->context = context > LLM_CONTEXT_MAX ? LLM_CONTEXT_MAX : (int)context;
    m->vocabulary = (int)tokens;
    m->byte_pairs = is(tokenizer, "gpt2");
    m->chunk_rules = m->byte_pairs && is(pre, "niyah-v2");
    if (!m->byte_pairs && !is(tokenizer, "llama")) return "this tokenizer is not supported";
    if (!m->byte_pairs && (!m->score || !m->kind)) return "the tokenizer is incomplete";
    if (m->add_bos < 0) m->add_bos = !m->byte_pairs;
    m->bos = bos < tokens ? (int)bos : -1;
    m->eos = eos < tokens ? (int)eos : -1;

    /* The tensor table, then the data at the next aligned offset. */
    struct found *const all = give(&a, tensors * sizeof *all);
    if (!all) return "not enough memory";
    for (uint64_t i = 0; i < tensors; ++i) {
        all[i].name = string(&r);
        const uint32_t dims = (uint32_t)number(&r, 4);
        if (dims < 1 || dims > 4) return "a tensor has a shape that is not supported";
        all[i].cols = number(&r, 8);
        all[i].rows = dims > 1 ? number(&r, 8) : 1;
        for (uint32_t d = 2; d < dims; ++d)
            if (number(&r, 8) != 1) return "a tensor has a shape that is not supported";
        all[i].type = (uint32_t)number(&r, 4);
        all[i].offset = number(&r, 8);
    }
    const uint64_t start = (r.at + alignment - 1) / alignment * alignment;
    if (r.bad || start > size) return "the file is cut short";
    const unsigned char *const data = (const unsigned char *)file + start;
    const uint64_t room = size - start;

    const uint64_t kv_width = (width / heads) * kv_heads, w = width, h = hidden, v = tokens;
    for (uint64_t i = 0; i < tensors; ++i) {
        const struct found *const f = &all[i];
        int ok = 1;
        if (named(f->name, -1, "token_embd")) ok = place(&m->embedding, f, data, room, w, v);
        else if (named(f->name, -1, "output_norm")) ok = place(&m->norm, f, data, room, w, 1);
        else if (named(f->name, -1, "output")) ok = place(&m->output, f, data, room, w, v);
        for (int l = 0; ok && l < m->layers; ++l) {
            struct layer *const y = &m->layer[l];
            if (named(f->name, l, "attn_norm")) ok = place(&y->attn_norm, f, data, room, w, 1);
            else if (named(f->name, l, "attn_q")) ok = place(&y->q, f, data, room, w, w);
            else if (named(f->name, l, "attn_k")) ok = place(&y->k, f, data, room, w, kv_width);
            else if (named(f->name, l, "attn_v")) ok = place(&y->v, f, data, room, w, kv_width);
            else if (named(f->name, l, "attn_output")) ok = place(&y->o, f, data, room, w, w);
            else if (named(f->name, l, "ffn_norm")) ok = place(&y->ffn_norm, f, data, room, w, 1);
            else if (named(f->name, l, "ffn_gate")) ok = place(&y->gate, f, data, room, w, h);
            else if (named(f->name, l, "ffn_down")) ok = place(&y->down, f, data, room, h, w);
            else if (named(f->name, l, "ffn_up")) ok = place(&y->up, f, data, room, w, h);
        }
        if (!ok) return "a tensor is damaged or of a format that is not read";
    }
    if (!m->output.data) m->output = m->embedding;
    if (!m->embedding.data || !m->norm.data) return "a tensor is missing";
    for (int l = 0; l < m->layers; ++l) {
        const struct layer *const y = &m->layer[l];
        if (!y->attn_norm.data || !y->q.data || !y->k.data || !y->v.data || !y->o.data ||
            !y->ffn_norm.data || !y->gate.data || !y->down.data || !y->up.data)
            return "a tensor is missing";
    }

    /* The vocabulary and, for byte pairs, the merges in their order. */
    m->token_mask = table_mask((uint32_t)tokens);
    m->token = give(&a, tokens * sizeof *m->token);
    m->token_slot = give(&a, (uint64_t)(m->token_mask + 1U) * sizeof *m->token_slot);
    if (!m->token || !m->token_slot) return "not enough memory";
    struct reader t = {file, size, tokens_at, 0};
    for (uint32_t i = 0; i < tokens; ++i) {
        m->token[i] = string(&t);
        enter(m->token, m->token_slot, m->token_mask, i);
    }
    if (merges) {
        m->merges = (uint32_t)merges;
        m->merge_mask = table_mask(m->merges);
        m->merge = give(&a, merges * sizeof *m->merge);
        m->merge_slot = give(&a, (uint64_t)(m->merge_mask + 1U) * sizeof *m->merge_slot);
        if (!m->merge || !m->merge_slot) return "not enough memory";
        struct reader g = {file, size, merges_at, 0};
        for (uint32_t i = 0; i < m->merges; ++i) {
            m->merge[i] = string(&g);
            enter(m->merge, m->merge_slot, m->merge_mask, i);
        }
    }
    m->end_of_turn = token_of(m, "<|im_end|>", 10);
    m->frame_start = token_of(m, "<|im_start|>", 12);

    /* Working memory; the context shrinks to what is left. */
    const uint64_t longest = w > h ? w : h;
    float **const vector[] = {&m->x, &m->normed, &m->q, &m->attended, &m->mixed};
    for (unsigned i = 0; i < sizeof vector / sizeof *vector; ++i)
        if (!(*vector[i] = give(&a, w * 4))) return "not enough memory";
    m->gated = give(&a, h * 4);
    m->lifted = give(&a, h * 4);
    m->scores = give(&a, tokens * 4);
    m->weight = give(&a, LLM_CONTEXT_MAX * 4);
    if (!m->gated || !m->lifted || !m->scores || !m->weight) return "not enough memory";
    /* Reserve per-worker row scratch slots when arena has headroom beyond KV cache. */
    const uint64_t per_position = (uint64_t)m->layers * kv_width * 4 * 2;
    const uint64_t min_kv = 16ULL * per_position + 64ULL;
    uint32_t row_slots = 1U;
    if (a.left > min_kv + longest * 4ULL) {
        const uint64_t spare = a.left - min_kv;
        uint64_t extra = (spare / 8ULL) / (longest * 4ULL);
        if (extra > LLM_WORKERS_MAX - 1U) extra = LLM_WORKERS_MAX - 1U;
        row_slots = 1U + (uint32_t)extra;
    }
    m->row_stride = (uint32_t)longest;
    m->row_slots = row_slots;
    m->row = give(&a, (uint64_t)row_slots * longest * 4ULL);
    if (!m->row) return "not enough memory";
    if ((uint64_t)m->context * per_position + 64 > a.left)
        m->context = (int)((a.left > 64 ? a.left - 64 : 0) / per_position);
    if (m->context < 16) return "not enough memory";
    m->keys = give(&a, (uint64_t)m->context * per_position / 2);
    m->values = give(&a, (uint64_t)m->context * per_position / 2);
    if (!m->keys || !m->values) return "not enough memory";
    *out = m;
    return 0;
}

/* ---- running */

static void normalize(const struct llm *m, const float *x, const struct tensor *scale, float *out)
{
    const float r = 1.0f / root(dot(x, x, m->width) / (float)m->width + m->epsilon);
    row_of(scale, 0, m->row);
    for (int i = 0; i < m->width; ++i) out[i] = x[i] * r * m->row[i];
}

struct multiply_job {
    const struct llm *m;
    const struct tensor *w;
    const float *x;
    float *out;
};

static void multiply_range(void *vctx, uint64_t begin, uint64_t end, uint32_t worker_id)
{
    const struct multiply_job *const j = (const struct multiply_job *)vctx;
    const uint32_t slot = worker_id < j->m->row_slots ? worker_id : 0U;
    float *const row = j->m->row + (size_t)slot * (size_t)j->m->row_stride;
    for (uint64_t i = begin; i < end; ++i) {
        row_of(j->w, i, row);
        j->out[i] = dot(row, j->x, (int)j->w->cols);
    }
}

static void multiply(const struct llm *m, const struct tensor *w, const float *x, float *out)
{
    if (g_llm_parallel && m->row_slots > 1U && w->rows >= 2U) {
        struct multiply_job job = {m, w, x, out};
        g_llm_parallel(g_llm_parallel_user, w->rows, m->row_slots, multiply_range, &job);
        return;
    }
    for (uint64_t i = 0; i < w->rows; ++i) {
        row_of(w, i, m->row);
        out[i] = dot(m->row, x, (int)w->cols);
    }
}

static void rotate(const struct llm *m, float *v, int position)
{
    const float step = -2.0f * logarithm(m->rope_base) / (float)m->rope_width;
    for (int i = 0; i + 1 < m->rope_width; i += 2) {
        float s, c;
        turn((double)position * (double)exponential(step * (float)(i / 2)), &s, &c);
        const float a = v[i], b = v[i + 1];
        v[i] = a * c - b * s;
        v[i + 1] = a * s + b * c;
    }
}

const float *llm_eval(struct llm *m, int token)
{
    if (token < 0 || token >= m->vocabulary || m->position >= m->context) return 0;
    const int w = m->width, hw = m->head_width, p = m->position, kv = m->kv_heads * hw;
    row_of(&m->embedding, (uint64_t)token, m->x);
    for (int l = 0; l < m->layers; ++l) {
        const struct layer *const y = &m->layer[l];
        float *const keys = m->keys + (size_t)l * (size_t)m->context * (size_t)kv;
        float *const values = m->values + (size_t)l * (size_t)m->context * (size_t)kv;
        normalize(m, m->x, &y->attn_norm, m->normed);
        multiply(m, &y->q, m->normed, m->q);
        multiply(m, &y->k, m->normed, keys + (size_t)p * (size_t)kv);
        multiply(m, &y->v, m->normed, values + (size_t)p * (size_t)kv);
        for (int h = 0; h < m->kv_heads; ++h) rotate(m, keys + (size_t)p * (size_t)kv + h * hw, p);
        for (int h = 0; h < m->heads; ++h) {
            float *const query = m->q + h * hw;
            const int at = h / (m->heads / m->kv_heads) * hw;
            rotate(m, query, p);
            float most = -1e30f, sum = 0.0f;
            for (int t = 0; t <= p; ++t) {
                m->weight[t] = dot(query, keys + (size_t)t * (size_t)kv + at, hw) / root((float)hw);
                if (m->weight[t] > most) most = m->weight[t];
            }
            for (int t = 0; t <= p; ++t) sum += m->weight[t] = exponential(m->weight[t] - most);
            float *const to = m->attended + h * hw;
            for (int i = 0; i < hw; ++i) to[i] = 0.0f;
            for (int t = 0; t <= p; ++t) {
                const float share = m->weight[t] / sum;
                const float *const from = values + (size_t)t * (size_t)kv + at;
                for (int i = 0; i < hw; ++i) to[i] += share * from[i];
            }
        }
        multiply(m, &y->o, m->attended, m->mixed);
        for (int i = 0; i < w; ++i) m->x[i] += m->mixed[i];
        normalize(m, m->x, &y->ffn_norm, m->normed);
        multiply(m, &y->gate, m->normed, m->gated);
        multiply(m, &y->up, m->normed, m->lifted);
        for (int i = 0; i < m->hidden; ++i)
            m->lifted[i] *= m->gated[i] / (1.0f + exponential(-m->gated[i]));
        multiply(m, &y->down, m->lifted, m->mixed);
        for (int i = 0; i < w; ++i) m->x[i] += m->mixed[i];
    }
    normalize(m, m->x, &m->norm, m->normed);
    multiply(m, &m->output, m->normed, m->scores);
    ++m->position;
    return m->scores;
}

void llm_reset(struct llm *m) { m->position = 0; }
int llm_context(const struct llm *m) { return m->context; }
int llm_vocabulary(const struct llm *m) { return m->vocabulary; }
int llm_is_end(const struct llm *m, int token) { return token == m->eos || token == m->end_of_turn; }

int llm_pick(struct llm *m, const float *scores, unsigned percent, uint64_t *seed)
{
    const float temperature = (float)percent / 100.0f;
    int best = 0;
    for (int i = 1; i < m->vocabulary; ++i)
        if (scores[i] > scores[best]) best = i;
    if (!percent) return best;
    /* Among those within reach of the best one; the rest cannot be told from
     * never. */
    const float top = scores[best];
    float sum = 0.0f;
    for (int i = 0; i < m->vocabulary; ++i)
        if (top - scores[i] < 8.0f * temperature) sum += exponential((scores[i] - top) / temperature);
    *seed ^= *seed << 13;
    *seed ^= *seed >> 7;
    *seed ^= *seed << 17;
    float left = sum * (float)(*seed >> 40) * (1.0f / 16777216.0f);
    for (int i = 0; i < m->vocabulary; ++i) {
        if (!(top - scores[i] < 8.0f * temperature)) continue;
        left -= exponential((scores[i] - top) / temperature);
        if (left <= 0.0f) return i;
    }
    return best;
}

/* ---- words */

static uint32_t word32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* GPT-2 writes every byte as a printable character. */
static unsigned code_of_byte(unsigned b)
{
    if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || b >= 174) return b;
    unsigned n = 0;
    for (unsigned c = 0; c < b; ++c)
        if (!((c >= 33 && c <= 126) || (c >= 161 && c <= 172) || c >= 174)) ++n;
    return 256 + n;
}

static int byte_of_code(unsigned code)
{
    for (unsigned b = 0; b < 256; ++b)
        if (code_of_byte(b) == code) return (int)b;
    return -1;
}

static int add(int *tokens, int capacity, int used, int token)
{
    if (used < 0 || used >= capacity || token < 0) return used < 0 || used >= capacity ? -1 : used;
    tokens[used] = token;
    return used + 1;
}

struct symbol { uint16_t at, length; };

/* SentencePiece as llama.cpp does it: from single characters, always joining
 * the neighbours whose joined token scores highest. */
static int pieces(struct llm *m, const char *s, int *tokens, int capacity, int used)
{
    static const char space[] = "\xe2\x96\x81";
    char text[3 * 4 * WORD_MAX + 4];
    struct symbol part[4 * WORD_MAX + 4];
    int n = 0, parts = 0;
    for (int i = -1; i < 0 || s[i]; ++i) {
        const char c = i < 0 ? ' ' : s[i];
        if (n + 4 > (int)sizeof text || parts >= (int)(sizeof part / sizeof *part)) return -1;
        if (i >= 0 && ((unsigned char)c & 0xc0) == 0x80 && parts) {
            text[n++] = c;
            ++part[parts - 1].length;
            continue;
        }
        const int at = n;
        if (c == ' ') { text[n++] = space[0]; text[n++] = space[1]; text[n++] = space[2]; }
        else text[n++] = c;
        part[parts++] = (struct symbol){(uint16_t)at, (uint16_t)(n - at)};
    }
    for (;;) {
        int best = -1;
        float score = 0.0f;
        for (int i = 0; i + 1 < parts; ++i) {
            const int t = token_of(m, text + part[i].at, (uint32_t)part[i].length + part[i + 1].length);
            if (t < 0) continue;
            const union { uint32_t u; float f; } v = {word32(m->score + 4 * (size_t)t)};
            if (best < 0 || v.f > score) { best = i; score = v.f; }
        }
        if (best < 0) break;
        part[best].length = (uint16_t)(part[best].length + part[best + 1].length);
        for (int i = best + 1; i + 1 < parts; ++i) part[i] = part[i + 1];
        --parts;
    }
    for (int i = 0; i < parts && used >= 0; ++i) {
        const int t = token_of(m, text + part[i].at, part[i].length);
        if (t >= 0) {
            used = add(tokens, capacity, used, t);
            continue;
        }
        for (int k = 0; k < part[i].length && used >= 0; ++k) {
            static const char hex[] = "0123456789ABCDEF";
            const unsigned char b = (unsigned char)text[part[i].at + k];
            const char byte[6] = {'<', '0', 'x', hex[b >> 4], hex[b & 15], '>'};
            used = add(tokens, capacity, used, token_of(m, byte, 6));
        }
    }
    return used;
}

/* One word of at most WORD_MAX bytes, joined by the merges in their order. */
static int pairs(struct llm *m, const char *s, int length, int *tokens, int capacity, int used)
{
    char text[2 * WORD_MAX];
    struct symbol part[WORD_MAX];
    int n = 0, parts = 0;
    for (int i = 0; i < length && i < WORD_MAX; ++i) {
        const unsigned c = code_of_byte((unsigned char)s[i]);
        const int at = n;
        if (c < 128) text[n++] = (char)c;
        else { text[n++] = (char)(0xc0 | c >> 6); text[n++] = (char)(0x80 | (c & 63)); }
        part[parts++] = (struct symbol){(uint16_t)at, (uint16_t)(n - at)};
    }
    while (parts > 1 && m->merges) {
        int best = -1;
        uint32_t rank = ~0U;
        for (int i = 0; i + 1 < parts; ++i) {
            char joined[2 * 2 * WORD_MAX];
            int k = 0;
            for (int c = 0; c < part[i].length; ++c) joined[k++] = text[part[i].at + c];
            joined[k++] = ' ';
            for (int c = 0; c < part[i + 1].length; ++c) joined[k++] = text[part[i + 1].at + c];
            const int at = find(m->merge, m->merge_slot, m->merge_mask, joined, (uint32_t)k, 0, 0);
            if (at >= 0 && (uint32_t)at < rank) { rank = (uint32_t)at; best = i; }
        }
        if (best < 0) break;
        part[best].length = (uint16_t)(part[best].length + part[best + 1].length);
        for (int i = best + 1; i + 1 < parts; ++i) part[i] = part[i + 1];
        --parts;
    }
    for (int i = 0; i < parts && used >= 0; ++i)
        used = add(tokens, capacity, used, token_of(m, text + part[i].at, part[i].length));
    return used;
}

/* Letters (with every byte above ASCII), digits, space, or other. */
static int class_of(unsigned char c)
{
    if ((c | 32) >= 'a' && (c | 32) <= 'z') return 0;
    if (c >= 128) return 0;
    if (c >= '0' && c <= '9') return 1;
    return c == ' ' || c == '\n' || c == '\t' || c == '\r' ? 2 : 3;
}

/* Cuts text into words as GPT-2 does, digits one by one. */
static int words(struct llm *m, const char *s, int *tokens, int capacity, int used)
{
    for (int i = 0; s[i] && used >= 0;) {
        int n = 0;
        if (s[i] == '\'') {
            const char a = s[i + 1], b = a ? s[i + 2] : 0;
            if (a == 's' || a == 't' || a == 'm' || a == 'd') n = 2;
            else if ((a == 'r' && b == 'e') || (a == 'v' && b == 'e') || (a == 'l' && b == 'l')) n = 3;
        }
        if (!n) {
            const int lead = s[i] == ' ' && s[i + 1] && class_of((unsigned char)s[i + 1]) != 2;
            const int kind = class_of((unsigned char)s[i + lead]);
            n = lead + 1;
            while (kind != 1 && n < WORD_MAX && s[i + n] && class_of((unsigned char)s[i + n]) == kind) ++n;
            /* The last space of a run leads the word after it. */
            if (kind == 2 && n > 1 && s[i + n] && s[i + n - 1] == ' ') --n;
        }
        used = pairs(m, s + i, n, tokens, capacity, used);
        i += n;
    }
    return used;
}


/* ---- Niyah v2 chunk rules (engine/docs/TOKENIZER_V2.md, rules number 1):
 * text is cut into chunks before merging and a merge never crosses one. */

enum { C_LETTER, C_DIGIT, C_SPACE, C_NEWLINE, C_PUNCT, C_SINGLE };
#define CHUNK_MAX 128
#define NOT_A_CHAR 0xffffffffU

/* One character from s; its length (1..4). Anything malformed, overlong, a
 * surrogate or above U+10FFFF is one byte that is not a character. */
static int character(const unsigned char *s, uint32_t *code)
{
    const unsigned b = s[0];
    int length;
    unsigned low = 0x80, high = 0xbf;
    uint32_t c;
    if (b < 0x80) { *code = b; return 1; }
    if (b >= 0xc2 && b <= 0xdf) { length = 2; c = b & 0x1f; }
    else if (b >= 0xe0 && b <= 0xef) { length = 3; c = b & 0x0f; if (b == 0xe0) low = 0xa0; if (b == 0xed) high = 0x9f; }
    else if (b >= 0xf0 && b <= 0xf4) { length = 4; c = b & 0x07; if (b == 0xf0) low = 0x90; if (b == 0xf4) high = 0x8f; }
    else { *code = NOT_A_CHAR; return 1; }
    for (int i = 1; i < length; ++i) {
        const unsigned x = s[i]; /* the terminating zero fails this test */
        if (i == 1 ? (x < low || x > high) : (x < 0x80 || x > 0xbf)) { *code = NOT_A_CHAR; return 1; }
        c = c << 6 | (x & 0x3f);
    }
    *code = c;
    return length;
}

static int kind_of(uint32_t c)
{
    if (c == NOT_A_CHAR) return C_SINGLE;
    if (c < 0x80) {
        if (c == '\n' || c == '\r') return C_NEWLINE;
        if (c == ' ' || c == '\t' || c == 0x0b || c == 0x0c) return C_SPACE;
        if (c >= '0' && c <= '9') return C_DIGIT;
        if ((c | 32) >= 'a' && (c | 32) <= 'z') return C_LETTER;
        if (c == '_') return C_LETTER;
        return c >= 0x21 && c <= 0x7e ? C_PUNCT : C_SINGLE;
    }
    if (c <= 0x9f) return C_SINGLE;
    if (c == 0xa0) return C_SPACE;
    if (c <= 0xbf || c == 0xd7 || c == 0xf7) return C_PUNCT;
    if ((c >= 0x660 && c <= 0x669) || (c >= 0x6f0 && c <= 0x6f9)) return C_DIGIT;
    if (c == 0x60c || c == 0x60d || c == 0x61b || c == 0x61e || c == 0x61f ||
        (c >= 0x66a && c <= 0x66d) || c == 0x6d4) return C_PUNCT;
    if (c >= 0x2000 && c <= 0x206f) {
        if (c <= 0x200b || c == 0x205f) return C_SPACE;
        if (c == 0x200c || c == 0x200d) return C_LETTER;
        if (c == 0x2028 || c == 0x2029) return C_NEWLINE;
        if (c == 0x200e || c == 0x200f || (c >= 0x202a && c <= 0x202e) || c >= 0x2060) return C_SINGLE;
        return C_PUNCT;
    }
    if (c == 0x3000) return C_SPACE;
    if (c >= 0x3001 && c <= 0x3003) return C_PUNCT;
    if (c == 0xfeff) return C_SINGLE;
    if (c >= 0xff10 && c <= 0xff19) return C_DIGIT;
    if ((c >= 0xff01 && c <= 0xff0f) || (c >= 0xff1a && c <= 0xff20) ||
        (c >= 0xff3b && c <= 0xff40) || (c >= 0xff5b && c <= 0xff65)) return C_PUNCT;
    return C_LETTER;
}

/* Where a run of `kind` starting at s[from] ends: at another kind, after
 * `most` characters, or before it would pass `bytes` bytes from s[from]. */
static int run_end(const char *s, int from, int kind, int bytes, int most)
{
    int at = from, count = 0;
    while (s[at] && count < most) {
        uint32_t c;
        const int n = character((const unsigned char *)s + at, &c);
        if (kind_of(c) != kind || at + n - from > bytes) break;
        at += n;
        ++count;
    }
    return at;
}

static int next_is_letter(const char *s)
{
    uint32_t c;
    return *s && (character((const unsigned char *)s, &c), kind_of(c) == C_LETTER);
}

/* Length of the chunk at s (s is not empty). A space before a letter leads it. */
static int chunk_length(const char *s)
{
    uint32_t c;
    const int n = character((const unsigned char *)s, &c);
    const int kind = kind_of(c);
    if (kind == C_SINGLE) return n;
    if (kind == C_DIGIT) return run_end(s, 0, C_DIGIT, CHUNK_MAX, 3);
    if (kind == C_SPACE) {
        if (s[0] == ' ' && next_is_letter(s + 1)) return run_end(s, 1, C_LETTER, CHUNK_MAX - 1, 1 << 30);
        const int end = run_end(s, 0, C_SPACE, CHUNK_MAX, 1 << 30);
        if (end > 1 && s[end - 1] == ' ' && next_is_letter(s + end)) return end - 1;
        return end;
    }
    return run_end(s, 0, kind, CHUNK_MAX, 1 << 30);
}

static int chunks(struct llm *m, const char *s, int *tokens, int capacity, int used)
{
    for (int i = 0; s[i] && used >= 0;) {
        const int n = chunk_length(s + i);
        used = pairs(m, s + i, n, tokens, capacity, used);
        i += n;
    }
    return used;
}

int llm_prompt(struct llm *m, const char *text, int *tokens, int capacity)
{
    int length = 0;
    while (text[length]) if (++length >= WORD_MAX * 3) return -1;
    int used = 0;
    if (m->add_bos && m->bos >= 0) used = add(tokens, capacity, used, m->bos);
    if (!m->byte_pairs) return pieces(m, text, tokens, capacity, used);
    if (m->chunk_rules) return chunks(m, text, tokens, capacity, used);
    if (m->frame_start < 0 || m->end_of_turn < 0) return words(m, text, tokens, capacity, used);
    /* A chat model expects the ChatML frame. */
    used = add(tokens, capacity, used, m->frame_start);
    used = words(m, "user\n", tokens, capacity, used);
    used = words(m, text, tokens, capacity, used);
    used = add(tokens, capacity, used, m->end_of_turn);
    used = words(m, "\n", tokens, capacity, used);
    used = add(tokens, capacity, used, m->frame_start);
    return words(m, "assistant\n", tokens, capacity, used);
}

size_t llm_piece(const struct llm *m, int token, char *out, size_t capacity)
{
    if (token < 0 || token >= m->vocabulary) return 0;
    const struct text t = m->token[token];
    const uint32_t kind = m->kind ? word32(m->kind + 4 * (size_t)token) : 1;
    size_t n = 0;
    if (kind == 2 || kind == 3) return 0; /* unknown and control tokens say nothing */
    if (!m->byte_pairs && kind == 6 && t.n == 6) {
        const int hi = t.s[3] <= '9' ? t.s[3] - '0' : t.s[3] - 'A' + 10;
        const int lo = t.s[4] <= '9' ? t.s[4] - '0' : t.s[4] - 'A' + 10;
        if (capacity) out[n++] = (char)(hi << 4 | lo);
        return n;
    }
    for (uint32_t i = 0; i < t.n && n < capacity; ++i) {
        const unsigned char c = (unsigned char)t.s[i];
        if (!m->byte_pairs) {
            if (c == 0xe2 && i + 2 < t.n && (unsigned char)t.s[i + 1] == 0x96 && (unsigned char)t.s[i + 2] == 0x81) {
                out[n++] = ' ';
                i += 2;
            } else {
                out[n++] = (char)c;
            }
            continue;
        }
        unsigned code = c;
        if (c >= 0xc0 && i + 1 < t.n) code = (c & 31U) << 6 | ((unsigned char)t.s[++i] & 63U);
        const int b = byte_of_code(code);
        if (b >= 0) out[n++] = (char)b;
    }
    return n;
}
