/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 * Freestanding streaming 60-layer Gemma 4 31B (G4Q1) engine. See g4_engine.h. */
#include "g4_engine.h"

#define G4_QMAX        16384U
#define G4_KVMAX       4096U
#define G4_RMS_EPS     1e-6f
#define G4_EMB_SCALE   73.32121111929359f /* sqrt(5376) */
#define G4_LOGIT_CAP   30.0
#define G4_GELU_C      0.7978845608028654
#define G4_GELU_A      0.044715

struct g4_scratch {
    float x[G4_MAX_BATCH * G4_HIDDEN_DIM];
    float hbuf[G4_MAX_BATCH * G4_HIDDEN_DIM];
    float tbuf[G4_MAX_BATCH * G4_HIDDEN_DIM];
    float q[G4_MAX_BATCH * G4_QMAX];
    float k[G4_MAX_BATCH * G4_KVMAX];
    float v[G4_MAX_BATCH * G4_KVMAX];
    float att[G4_MAX_BATCH * G4_QMAX];
    float g[G4_MAX_BATCH * G4_FFN_DIM];
    float u[G4_MAX_BATCH * G4_FFN_DIM];
    float logits[G4_VOCAB_SIZE];
    float cos_s[G4_MAX_SEQ * 128U];
    float sin_s[G4_MAX_SEQ * 128U];
    float cos_f[G4_MAX_SEQ * 256U];
    float sin_f[G4_MAX_SEQ * 256U];
    float norm_f32[G4_HIDDEN_DIM];
    uint16_t norm_bf16[G4_HIDDEN_DIM];
    float scores[G4_MAX_SEQ];
    uint8_t sec_bounce[4096];
};

static inline uint64_t align64(uint64_t v)
{
    return (v + 63UL) & ~63UL;
}

static void mem_copy_bytes(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n >= 8U) {
        uint64_t v;
        __builtin_memcpy(&v, s, 8U);
        __builtin_memcpy(d, &v, 8U);
        d += 8U;
        s += 8U;
        n -= 8U;
    }
    while (n--) *d++ = *s++;
}

static void mem_zero_bytes(void *dst, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n--) *d++ = 0U;
}

/* ---- Freestanding x87 / SSE2 math primitives (zero libm) ---- */

static inline float fs_sqrtf(float x)
{
    float out;
    __asm__ volatile ("sqrtss %1, %0" : "=x"(out) : "x"(x));
    return out;
}

static double x87_pow2(double x)
{
    double out;
    __asm__ volatile (
        "fldl %1\n\t"
        "fld %%st(0)\n\t"
        "frndint\n\t"
        "fxch\n\t"
        "fsub %%st(1), %%st(0)\n\t"
        "f2xm1\n\t"
        "fld1\n\t"
        "faddp\n\t"
        "fscale\n\t"
        "fstp %%st(1)\n\t"
        "fstpl %0\n\t"
        : "=m"(out)
        : "m"(x)
        : "st", "st(1)"
    );
    return out;
}

static double x87_exp(double x)
{
    double out;
    __asm__ volatile (
        "fldl2e\n\t"
        "fmull %1\n\t"
        "fld %%st(0)\n\t"
        "frndint\n\t"
        "fxch\n\t"
        "fsub %%st(1), %%st(0)\n\t"
        "f2xm1\n\t"
        "fld1\n\t"
        "faddp\n\t"
        "fscale\n\t"
        "fstp %%st(1)\n\t"
        "fstpl %0\n\t"
        : "=m"(out)
        : "m"(x)
        : "st", "st(1)"
    );
    return out;
}

static double x87_log2(double x)
{
    double out;
    __asm__ volatile (
        "fld1\n\t"
        "fldl %1\n\t"
        "fyl2x\n\t"
        "fstpl %0\n\t"
        : "=m"(out)
        : "m"(x)
        : "st", "st(1)"
    );
    return out;
}

static void x87_sincos(double x, double *s, double *c)
{
    double sv, cv;
    __asm__ volatile (
        "fldl %2\n\t"
        "fsincos\n\t"
        "fstpl %1\n\t"
        "fstpl %0\n\t"
        : "=m"(sv), "=m"(cv)
        : "m"(x)
        : "st", "st(1)"
    );
    *s = sv;
    *c = cv;
}

static double fs_tanh(double x)
{
    if (x > 20.0) return 1.0;
    if (x < -20.0) return -1.0;
    const double e = x87_exp(2.0 * x);
    return (e - 1.0) / (e + 1.0);
}

static float bf16_to_f32_flush(uint16_t b)
{
    uint32_t u = (uint32_t)b << 16;
    if ((u & 0x7F800000U) == 0U) u = 0U; /* flush -0.0 and subnormals to +0.0 */
    union { uint32_t u; float f; } v;
    v.u = u;
    return v.f;
}

static float fp16_to_f32(uint16_t h)
{
    const uint32_t sign = ((uint32_t)h & 0x8000U) << 16;
    const uint32_t exp = ((uint32_t)h >> 10) & 31U;
    const uint32_t frac = (uint32_t)h & 1023U;
    union { uint32_t u; float f; } v;
    if (exp == 0U) {
        if (frac == 0U) {
            v.u = sign;
        } else {
            v.f = (float)frac * (1.0f / 16777216.0f);
            v.u |= sign;
        }
    } else if (exp == 31U) {
        v.u = sign | 0x7f800000U | (frac << 13);
    } else {
        v.u = sign | ((exp + 112U) << 23) | (frac << 13);
    }
    return v.f;
}

static uint32_t f32_to_bits(float f)
{
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

/* ---- Arbitrary byte-offset disk reader over 512-byte sectors ---- */

static int read_exact(struct g4_engine_state *st, uint64_t byte_off,
                      void *dst, size_t len)
{
    uint8_t *out = (uint8_t *)dst;
    struct g4_scratch *sc = (struct g4_scratch *)st->scratch;
    if (len == 0U) return 0;
    if (byte_off > st->hdr.file_bytes || len > st->hdr.file_bytes - byte_off)
        return -1;

    /* Unaligned head (< 512 B) */
    uint64_t off_in_sec = byte_off & 511UL;
    if (off_in_sec != 0UL) {
        const uint64_t lba = byte_off >> 9;
        const size_t take = (512U - (size_t)off_in_sec < len) ? (512U - (size_t)off_in_sec) : len;
        if (st->cfg.read_sectors(st->cfg.read_user, lba, 1U, sc->sec_bounce) != 0)
            return -2;
        mem_copy_bytes(out, sc->sec_bounce + off_in_sec, take);
        out += take;
        byte_off += take;
        len -= take;
        st->bytes_read += 512UL;
    }

    /* Aligned bulk sectors (chunked to avoid uint32_t sector count truncation) */
    while (len >= 512U) {
        const uint64_t avail_sec = (uint64_t)(len >> 9);
        const uint32_t nsec = (avail_sec > 65536UL) ? 65536U : (uint32_t)avail_sec;
        const uint64_t lba = byte_off >> 9;
        if (st->cfg.read_sectors(st->cfg.read_user, lba, nsec, out) != 0)
            return -2;
        const size_t bulk = (size_t)nsec << 9;
        out += bulk;
        byte_off += bulk;
        len -= bulk;
        st->bytes_read += bulk;
    }

    /* Trailing partial sector (< 512 B) */
    if (len > 0U) {
        const uint64_t lba = byte_off >> 9;
        if (st->cfg.read_sectors(st->cfg.read_user, lba, 1U, sc->sec_bounce) != 0)
            return -2;
        mem_copy_bytes(out, sc->sec_bounce, len);
        st->bytes_read += 512UL;
    }
    return 0;
}

/* Stream a Q4_G64 matrix [rows x cols] from disk through the 4 MiB slab,
 * multiplying against B batched input rows x[0..B-1][0..cols-1] into
 * y[0..B-1][0..rows-1]. Disk I/O runs once per slab on BSP; GEMV runs
 * across q4_bridge's SMP worker pool for each token in the batch. */
static int stream_q4_matmul(struct g4_engine_state *st, uint64_t disk_off,
                            const float *x, float *y,
                            uint32_t n_tokens, uint32_t rows, uint32_t cols)
{
    const uint64_t row_bytes = (uint64_t)(cols / G4Q1_GROUP_SIZE) * G4Q1_BLOCK_BYTES;
    const uint32_t max_slab_rows = (uint32_t)(G4_SLAB_BYTES / row_bytes);
    if (max_slab_rows == 0U) return -3;

    uint32_t r0 = 0U;
    while (r0 < rows) {
        const uint32_t batch_rows = (rows - r0 > max_slab_rows) ? max_slab_rows : (rows - r0);
        const size_t span = (size_t)batch_rows * (size_t)row_bytes;
        if (read_exact(st, disk_off + (uint64_t)r0 * row_bytes, st->slab, span) != 0)
            return -4;

        for (uint32_t t = 0U; t < n_tokens; ++t) {
            if (q4_g64_gemv(st->slab, span,
                            x + (size_t)t * cols,
                            y + (size_t)t * rows + r0,
                            batch_rows, cols) != 0)
                return -5;
        }
        r0 += batch_rows;
    }
    return 0;
}

static int load_norm_bf16(struct g4_engine_state *st, uint64_t disk_off,
                          float *dst, uint32_t n)
{
    struct g4_scratch *sc = (struct g4_scratch *)st->scratch;
    if (read_exact(st, disk_off, sc->norm_bf16, (size_t)n * 2U) != 0)
        return -1;
    for (uint32_t i = 0U; i < n; ++i)
        dst[i] = bf16_to_f32_flush(sc->norm_bf16[i]);
    return 0;
}

static void rmsnorm_rows(const float *src, float *dst, const float *w,
                         uint32_t dim, uint32_t n_rows)
{
    for (uint32_t r = 0U; r < n_rows; ++r) {
        const float *s = src + (size_t)r * dim;
        float *d = dst + (size_t)r * dim;
        float sum = 0.0f;
        for (uint32_t i = 0U; i < dim; ++i) sum += s[i] * s[i];
        const float inv = 1.0f / fs_sqrtf(sum / (float)dim + G4_RMS_EPS);
        if (w) {
            for (uint32_t i = 0U; i < dim; ++i) d[i] = s[i] * inv * w[i];
        } else {
            for (uint32_t i = 0U; i < dim; ++i) d[i] = s[i] * inv;
        }
    }
}

static void init_rope_tables(struct g4_scratch *sc)
{
    /* Sliding: head_dim=256, 128 pairs, theta=10000.0 */
    const double log2_1e4 = x87_log2(10000.0);
    double inv_s[128];
    for (uint32_t j = 0U; j < 128U; ++j) {
        inv_s[j] = x87_pow2(-log2_1e4 * (double)(2U * j) / 256.0);
    }
    for (uint32_t p = 0U; p < G4_MAX_SEQ; ++p) {
        for (uint32_t j = 0U; j < 128U; ++j) {
            double sv, cv;
            x87_sincos((double)p * inv_s[j], &sv, &cv);
            sc->cos_s[p * 128U + j] = (float)cv;
            sc->sin_s[p * 128U + j] = (float)sv;
        }
    }

    /* Full: head_dim=512, 256 pairs, proportional theta=1e6 for j<64, identity for j>=64 */
    const double log2_1e6 = x87_log2(1000000.0);
    double inv_f[64];
    for (uint32_t j = 0U; j < 64U; ++j) {
        inv_f[j] = x87_pow2(-log2_1e6 * (double)(2U * j) / 512.0);
    }
    for (uint32_t p = 0U; p < G4_MAX_SEQ; ++p) {
        for (uint32_t j = 0U; j < 64U; ++j) {
            double sv, cv;
            x87_sincos((double)p * inv_f[j], &sv, &cv);
            sc->cos_f[p * 256U + j] = (float)cv;
            sc->sin_f[p * 256U + j] = (float)sv;
        }
        for (uint32_t j = 64U; j < 256U; ++j) {
            sc->cos_f[p * 256U + j] = 1.0f;
            sc->sin_f[p * 256U + j] = 0.0f;
        }
    }
}

static void rope_apply(float *buf, const float *cos_tab, const float *sin_tab,
                       uint32_t pos_base, uint32_t n_tokens,
                       uint32_t n_heads, uint32_t hd)
{
    const uint32_t half = hd >> 1;
    for (uint32_t t = 0U; t < n_tokens; ++t) {
        const uint32_t p = pos_base + t;
        const float *ct = cos_tab + (size_t)p * half;
        const float *st = sin_tab + (size_t)p * half;
        for (uint32_t h = 0U; h < n_heads; ++h) {
            float *v = buf + ((size_t)t * n_heads + h) * hd;
            for (uint32_t j = 0U; j < half; ++j) {
                const float x0 = v[j];
                const float x1 = v[j + half];
                const float c = ct[j];
                const float s = st[j];
                v[j] = x0 * c - x1 * s;
                v[j + half] = x1 * c + x0 * s;
            }
        }
    }
}

static void run_attention(struct g4_scratch *sc,
                          const float *kv_k, const float *kv_v,
                          uint32_t pos_base, uint32_t n_tokens,
                          uint32_t hd, uint32_t n_kv)
{
    const uint32_t g_shift = (n_kv == 16U) ? 1U : 3U; /* 32/16=2 or 32/4=8 */
    const uint32_t kv_stride = n_kv * hd;
    const uint32_t q_stride = G4_N_HEADS * hd;

    for (uint32_t t = 0U; t < n_tokens; ++t) {
        const uint32_t abs_t = pos_base + t;
        for (uint32_t h = 0U; h < G4_N_HEADS; ++h) {
            const float *qh = sc->q + (size_t)t * q_stride + (size_t)h * hd;
            const uint32_t kvh = h >> g_shift;
            float max_s = -1e30f;

            for (uint32_t s = 0U; s <= abs_t; ++s) {
                const float *kh = kv_k + (size_t)s * kv_stride + (size_t)kvh * hd;
                float dot = 0.0f;
                for (uint32_t i = 0U; i < hd; ++i) dot += qh[i] * kh[i];
                sc->scores[s] = dot;
                if (dot > max_s) max_s = dot;
            }

            float sum_e = 0.0f;
            for (uint32_t s = 0U; s <= abs_t; ++s) {
                const float e = (float)x87_exp((double)(sc->scores[s] - max_s));
                sc->scores[s] = e;
                sum_e += e;
            }
            const float inv_e = 1.0f / sum_e;

            float *ah = sc->att + (size_t)t * q_stride + (size_t)h * hd;
            for (uint32_t i = 0U; i < hd; ++i) ah[i] = 0.0f;
            for (uint32_t s = 0U; s <= abs_t; ++s) {
                const float p = sc->scores[s] * inv_e;
                const float *vh = kv_v + (size_t)s * kv_stride + (size_t)kvh * hd;
                for (uint32_t i = 0U; i < hd; ++i) ah[i] += p * vh[i];
            }
        }
    }
}

static void run_geglu(float *g, const float *u, uint32_t n)
{
    for (uint32_t i = 0U; i < n; ++i) {
        const double x = (double)g[i];
        const double inner = G4_GELU_C * (x + G4_GELU_A * x * x * x);
        const float gelu = (float)(0.5 * x * (1.0 + fs_tanh(inner)));
        g[i] = gelu * u[i];
    }
}

static int dequant_embed_row(struct g4_engine_state *st, uint32_t token_id, float *dst)
{
    const uint64_t groups = G4_HIDDEN_DIM / G4Q1_GROUP_SIZE;
    const uint64_t row_bytes = groups * G4Q1_BLOCK_BYTES;
    if (token_id >= G4_VOCAB_SIZE) return -1;
    if (read_exact(st, st->hdr.embed_offset + (uint64_t)token_id * row_bytes,
                   st->slab, (size_t)row_bytes) != 0)
        return -2;

    for (uint64_t g = 0UL; g < groups; ++g) {
        const uint8_t *blk = st->slab + g * G4Q1_BLOCK_BYTES;
        const uint16_t s16 = (uint16_t)((uint16_t)blk[0] | ((uint16_t)blk[1] << 8));
        const uint16_t l16 = (uint16_t)((uint16_t)blk[2] | ((uint16_t)blk[3] << 8));
        const float scale = fp16_to_f32(s16);
        const float lo = fp16_to_f32(l16);
        float *out = dst + g * G4Q1_GROUP_SIZE;
        for (uint32_t k = 0U; k < 32U; ++k) {
            const uint8_t packed = blk[4U + k];
            out[2U * k] = (lo + scale * (float)(packed & 0x0fU)) * G4_EMB_SCALE;
            out[2U * k + 1U] = (lo + scale * (float)(packed >> 4)) * G4_EMB_SCALE;
        }
    }
    return 0;
}

/* ---- Public API ---- */

static uint64_t rd64_le(const uint8_t *p)
{
    return (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

const char *g4_probe_header(g4_sector_read_fn read_sectors, void *read_user,
                            uint64_t disk_bytes, struct g4q1_header *out_hdr)
{
    static uint8_t hdr_buf[4096];
    if (!read_sectors || !out_hdr) return "null argument";
    if (disk_bytes < 4096UL) return "disk smaller than G4Q1 header";
    if (read_sectors(read_user, 0UL, 8U, hdr_buf) != 0) return "header sector read failed";

    const uint64_t file_bytes = rd64_le(hdr_buf + 48);
    if (file_bytes == 0UL || file_bytes > disk_bytes) return "G4Q1 file_bytes exceeds disk";

    const char *err = g4q1_parse_header(hdr_buf, sizeof(hdr_buf), file_bytes, out_hdr);
    if (err) return err;
    if (out_hdr->hidden_dim != G4_HIDDEN_DIM) return "unexpected hidden_dim";
    return NULL;
}

int g4_engine_init(struct g4_engine_state *st, const struct g4_engine_cfg *cfg)
{
    if (!st || !cfg || !cfg->read_sectors || !cfg->arena) return -1;
    if (cfg->arena_bytes < G4_ARENA_BYTES) return -2;

    mem_zero_bytes(st, sizeof(*st));
    st->cfg = *cfg;
    if (g4_probe_header(cfg->read_sectors, cfg->read_user, cfg->disk_bytes, &st->hdr) != NULL)
        return -3;

    st->n_layers = (cfg->max_layers > 0U && cfg->max_layers < st->hdr.n_layers)
                       ? cfg->max_layers
                       : st->hdr.n_layers;

    /* Partition caller arena:
     *   [0 .. 4 MiB)        : 4 MiB streaming weight slab
     *   [4 .. 64 MiB)       : 60 MiB KV-cache (1 MiB per layer)
     *   [64 .. 72 MiB)      : struct g4_scratch (~7.7 MiB) */
    uint8_t *base = (uint8_t *)cfg->arena;
    st->slab = base;
    st->kv_base = base + G4_SLAB_BYTES;
    st->scratch = base + G4_SLAB_BYTES + (size_t)G4Q1_MAX_LAYERS * G4_KV_LAYER_BYTES;

    if (G4_SLAB_BYTES + (size_t)G4Q1_MAX_LAYERS * G4_KV_LAYER_BYTES + sizeof(struct g4_scratch) >
        cfg->arena_bytes)
        return -4;

    init_rope_tables((struct g4_scratch *)st->scratch);
    st->pos = 0U;
    st->bytes_read = 0UL;
    return 0;
}

int g4_engine_step(struct g4_engine_state *st,
                   const uint32_t *tokens, uint32_t n_tokens,
                   uint32_t *out_next_token, uint32_t *out_max_logit_bits)
{
    struct g4_scratch *sc;
    if (!st || !tokens || !out_next_token) return -1;
    if (!st->scratch || !st->slab || !st->kv_base || !st->cfg.read_sectors) return -1;
    if (n_tokens == 0U || n_tokens > G4_MAX_BATCH) return -2;
    if (st->pos + n_tokens > G4_MAX_SEQ) return -3;
    for (uint32_t t = 0U; t < n_tokens; ++t) {
        if (tokens[t] >= G4_VOCAB_SIZE) return -4;
    }
    sc = (struct g4_scratch *)st->scratch;

    /* 1. Embedding lookup for each token in the batch */
    for (uint32_t t = 0U; t < n_tokens; ++t) {
        if (dequant_embed_row(st, tokens[t], sc->x + (size_t)t * G4_HIDDEN_DIM) != 0)
            return -4;
    }

    /* 2. Stream through all layers (each layer read ONCE for the whole batch) */
    for (uint32_t l = 0U; l < st->n_layers; ++l) {
        const uint64_t lbase = st->hdr.layers[l].offset;
        const uint64_t lflags = st->hdr.layers[l].flags;
        const int is_full = (lflags & 1UL) != 0UL;
        const int has_v = (lflags & 2UL) != 0UL;

        const uint32_t hd = is_full ? 512U : 256U;
        const uint32_t n_kv = is_full ? 4U : 16U;
        const uint32_t q_rows = G4_N_HEADS * hd;
        const uint32_t kv_rows = n_kv * hd;
        const uint64_t d_row_b = (uint64_t)(G4_HIDDEN_DIM / G4Q1_GROUP_SIZE) * G4Q1_BLOCK_BYTES;

        uint64_t cur = lbase;

        /* input_layernorm */
        if (load_norm_bf16(st, cur, sc->norm_f32, G4_HIDDEN_DIM) != 0) return -10;
        cur += align64(G4_HIDDEN_DIM * 2UL);
        rmsnorm_rows(sc->x, sc->hbuf, sc->norm_f32, G4_HIDDEN_DIM, n_tokens);

        /* q_proj */
        if (stream_q4_matmul(st, cur, sc->hbuf, sc->q, n_tokens, q_rows, G4_HIDDEN_DIM) != 0)
            return -11;
        cur += align64((uint64_t)q_rows * d_row_b);

        /* k_proj */
        if (stream_q4_matmul(st, cur, sc->hbuf, sc->k, n_tokens, kv_rows, G4_HIDDEN_DIM) != 0)
            return -12;
        cur += align64((uint64_t)kv_rows * d_row_b);

        /* v_proj (or branch raw k_proj output before k_norm/RoPE when k==v) */
        if (has_v) {
            if (stream_q4_matmul(st, cur, sc->hbuf, sc->v, n_tokens, kv_rows, G4_HIDDEN_DIM) != 0)
                return -13;
            cur += align64((uint64_t)kv_rows * d_row_b);
        } else {
            mem_copy_bytes(sc->v, sc->k, (size_t)n_tokens * kv_rows * sizeof(float));
        }

        /* q_norm, k_norm, weightless v_norm */
        if (load_norm_bf16(st, cur, sc->norm_f32, hd) != 0) return -14;
        cur += align64((uint64_t)hd * 2UL);
        rmsnorm_rows(sc->q, sc->q, sc->norm_f32, hd, n_tokens * G4_N_HEADS);

        if (load_norm_bf16(st, cur, sc->norm_f32, hd) != 0) return -15;
        cur += align64((uint64_t)hd * 2UL);
        rmsnorm_rows(sc->k, sc->k, sc->norm_f32, hd, n_tokens * n_kv);

        rmsnorm_rows(sc->v, sc->v, NULL, hd, n_tokens * n_kv);

        /* RoPE on Q and K */
        if (is_full) {
            rope_apply(sc->q, sc->cos_f, sc->sin_f, st->pos, n_tokens, G4_N_HEADS, hd);
            rope_apply(sc->k, sc->cos_f, sc->sin_f, st->pos, n_tokens, n_kv, hd);
        } else {
            rope_apply(sc->q, sc->cos_s, sc->sin_s, st->pos, n_tokens, G4_N_HEADS, hd);
            rope_apply(sc->k, sc->cos_s, sc->sin_s, st->pos, n_tokens, n_kv, hd);
        }

        /* Store K and V into this layer's 1 MiB KV-cache slot */
        float *kv_k = (float *)(st->kv_base + (size_t)l * G4_KV_LAYER_BYTES);
        float *kv_v = (float *)(st->kv_base + (size_t)l * G4_KV_LAYER_BYTES + G4_KV_LAYER_BYTES / 2U);
        mem_copy_bytes(kv_k + (size_t)st->pos * kv_rows, sc->k,
                       (size_t)n_tokens * kv_rows * sizeof(float));
        mem_copy_bytes(kv_v + (size_t)st->pos * kv_rows, sc->v,
                       (size_t)n_tokens * kv_rows * sizeof(float));

        /* Multi-head GQA attention */
        run_attention(sc, kv_k, kv_v, st->pos, n_tokens, hd, n_kv);

        /* o_proj */
        if (stream_q4_matmul(st, cur, sc->att, sc->tbuf, n_tokens, G4_HIDDEN_DIM, q_rows) != 0)
            return -16;
        cur += align64((uint64_t)G4_HIDDEN_DIM * (uint64_t)(q_rows / G4Q1_GROUP_SIZE) * G4Q1_BLOCK_BYTES);

        /* post_attention_layernorm + residual add */
        if (load_norm_bf16(st, cur, sc->norm_f32, G4_HIDDEN_DIM) != 0) return -17;
        cur += align64(G4_HIDDEN_DIM * 2UL);
        rmsnorm_rows(sc->tbuf, sc->tbuf, sc->norm_f32, G4_HIDDEN_DIM, n_tokens);
        for (uint32_t i = 0U; i < n_tokens * G4_HIDDEN_DIM; ++i)
            sc->x[i] += sc->tbuf[i];

        /* pre_feedforward_layernorm */
        if (load_norm_bf16(st, cur, sc->norm_f32, G4_HIDDEN_DIM) != 0) return -18;
        cur += align64(G4_HIDDEN_DIM * 2UL);
        rmsnorm_rows(sc->x, sc->hbuf, sc->norm_f32, G4_HIDDEN_DIM, n_tokens);

        /* gate_proj, up_proj, GeGLU */
        if (stream_q4_matmul(st, cur, sc->hbuf, sc->g, n_tokens, G4_FFN_DIM, G4_HIDDEN_DIM) != 0)
            return -19;
        cur += align64((uint64_t)G4_FFN_DIM * d_row_b);

        if (stream_q4_matmul(st, cur, sc->hbuf, sc->u, n_tokens, G4_FFN_DIM, G4_HIDDEN_DIM) != 0)
            return -20;
        cur += align64((uint64_t)G4_FFN_DIM * d_row_b);

        run_geglu(sc->g, sc->u, n_tokens * G4_FFN_DIM);

        /* down_proj */
        if (stream_q4_matmul(st, cur, sc->g, sc->tbuf, n_tokens, G4_HIDDEN_DIM, G4_FFN_DIM) != 0)
            return -21;
        cur += align64((uint64_t)G4_HIDDEN_DIM * (uint64_t)(G4_FFN_DIM / G4Q1_GROUP_SIZE) * G4Q1_BLOCK_BYTES);

        /* post_feedforward_layernorm + residual add */
        if (load_norm_bf16(st, cur, sc->norm_f32, G4_HIDDEN_DIM) != 0) return -22;
        cur += align64(G4_HIDDEN_DIM * 2UL);
        rmsnorm_rows(sc->tbuf, sc->tbuf, sc->norm_f32, G4_HIDDEN_DIM, n_tokens);
        for (uint32_t i = 0U; i < n_tokens * G4_HIDDEN_DIM; ++i)
            sc->x[i] += sc->tbuf[i];

        /* layer_scalar */
        uint16_t scalar_bf16 = 0U;
        if (read_exact(st, cur, &scalar_bf16, 2U) != 0) return -23;
        const float ls = bf16_to_f32_flush(scalar_bf16);
        for (uint32_t i = 0U; i < n_tokens * G4_HIDDEN_DIM; ++i)
            sc->x[i] *= ls;

        if (st->cfg.progress)
            st->cfg.progress(st->cfg.progress_user, st->pos, l, st->n_layers);
    }

    st->pos += n_tokens;

    /* 3. Final norm + tied LM head on the LAST token in the batch */
    const float *last_x = sc->x + (size_t)(n_tokens - 1U) * G4_HIDDEN_DIM;
    if (load_norm_bf16(st, st->hdr.final_norm_offset, sc->norm_f32, G4_HIDDEN_DIM) != 0)
        return -30;
    rmsnorm_rows(last_x, sc->hbuf, sc->norm_f32, G4_HIDDEN_DIM, 1U);

    if (stream_q4_matmul(st, st->hdr.embed_offset, sc->hbuf, sc->logits,
                         1U, G4_VOCAB_SIZE, G4_HIDDEN_DIM) != 0)
        return -31;

    uint32_t best_id = 0U;
    float best_val = sc->logits[0];
    for (uint32_t i = 1U; i < G4_VOCAB_SIZE; ++i) {
        if (sc->logits[i] > best_val) {
            best_val = sc->logits[i];
            best_id = i;
        }
    }
    const float capped = (float)(G4_LOGIT_CAP * fs_tanh((double)best_val / G4_LOGIT_CAP));
    *out_next_token = best_id;
    if (out_max_logit_bits) *out_max_logit_bits = f32_to_bits(capped);
    return 0;
}
