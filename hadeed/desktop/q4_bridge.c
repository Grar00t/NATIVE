/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. See q4_bridge.h. */
#include "q4_bridge.h"

static q4_parallel_fn g_q4_parallel_fn;
static void *g_q4_parallel_user;
static uint32_t g_q4_parallel_max = 1U;
static int g_q4_use_avx2 = 0;

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64_le(const uint8_t *p)
{
    return (uint64_t)rd32_le(p) | ((uint64_t)rd32_le(p + 4) << 32);
}

static void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void wr64_le(uint8_t *p, uint64_t v)
{
    wr32_le(p, (uint32_t)(v & 0xffffffffUL));
    wr32_le(p + 4, (uint32_t)(v >> 32));
}

static float fp16_to_f32_scalar(uint16_t h)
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

const char *g4q1_parse_header(const void *buf, size_t buf_size,
                              uint64_t total_file_bytes,
                              struct g4q1_header *out)
{
    const uint8_t *const p = (const uint8_t *)buf;
    uint32_t magic, version, hdr_bytes, group_size, n_layers, hidden_dim;
    uint64_t embed_off, embed_bytes, final_norm_off, file_bytes;
    uint64_t min_hdr, prev_end;
    uint32_t i;

    if (!buf || !out) return "null argument";
    if (buf_size < G4Q1_FIXED_HEADER_BYTES) return "header truncated";

    magic = rd32_le(p + 0);
    if (magic != G4Q1_MAGIC_U32) return "bad G4Q1 magic";

    version = rd32_le(p + 4);
    if (version != G4Q1_VERSION) return "unsupported G4Q1 version";

    hdr_bytes = rd32_le(p + 8);
    group_size = rd32_le(p + 12);
    n_layers = rd32_le(p + 16);
    hidden_dim = rd32_le(p + 20);
    embed_off = rd64_le(p + 24);
    embed_bytes = rd64_le(p + 32);
    final_norm_off = rd64_le(p + 40);
    file_bytes = rd64_le(p + 48);

    if (group_size != G4Q1_GROUP_SIZE) return "unsupported group_size";
    if (n_layers == 0U || n_layers > G4Q1_MAX_LAYERS) return "invalid layer count";
    if (hidden_dim == 0U || (hidden_dim % G4Q1_GROUP_SIZE) != 0U) return "invalid hidden_dim";

    min_hdr = (uint64_t)G4Q1_FIXED_HEADER_BYTES + (uint64_t)n_layers * G4Q1_LAYER_RECORD_BYTES;
    if ((uint64_t)hdr_bytes < min_hdr) return "header_bytes too small";
    if (buf_size < min_hdr) return "header buffer missing layer table";
    if (file_bytes == 0UL || file_bytes != total_file_bytes) return "file_bytes mismatch";
    if ((uint64_t)hdr_bytes > file_bytes) return "header_bytes exceeds file_bytes";

    if (final_norm_off < (uint64_t)hdr_bytes || final_norm_off > file_bytes)
        return "final_norm_offset out of bounds";
    if (embed_off < (uint64_t)hdr_bytes || embed_bytes == 0UL ||
        embed_off > file_bytes || embed_bytes > file_bytes - embed_off)
        return "embed span out of bounds";

    prev_end = (uint64_t)hdr_bytes;
    for (i = 0U; i < n_layers; ++i) {
        const uint8_t *rec = p + G4Q1_FIXED_HEADER_BYTES + (size_t)i * G4Q1_LAYER_RECORD_BYTES;
        const uint64_t off = rd64_le(rec + 0);
        const uint64_t sz = rd64_le(rec + 8);
        const uint64_t fl = rd64_le(rec + 16);
        if (sz == 0UL || off < prev_end || off > file_bytes || sz > file_bytes - off)
            return "layer span out of bounds or overlapping";
        if ((fl & ~3UL) != 0UL)
            return "unknown layer flags";
        out->layers[i].offset = off;
        out->layers[i].size = sz;
        out->layers[i].flags = fl;
        prev_end = off + sz;
    }

    if (final_norm_off < prev_end) return "final_norm overlaps layers";
    if (embed_off < final_norm_off) return "embed precedes final_norm";

    out->version = version;
    out->header_bytes = hdr_bytes;
    out->group_size = group_size;
    out->n_layers = n_layers;
    out->hidden_dim = hidden_dim;
    out->embed_offset = embed_off;
    out->embed_bytes = embed_bytes;
    out->final_norm_offset = final_norm_off;
    out->file_bytes = file_bytes;
    return NULL;
}

void q4_bridge_set_parallel(q4_parallel_fn fn, void *user, uint32_t max_workers)
{
    g_q4_parallel_fn = fn;
    g_q4_parallel_user = user;
    g_q4_parallel_max = max_workers ? max_workers : 1U;
}

void q4_bridge_set_avx2(int enable)
{
    g_q4_use_avx2 = enable ? 1 : 0;
}

int q4_bridge_uses_avx2(void)
{
    return g_q4_use_avx2;
}

struct q4_gemv_ctx {
    const uint8_t *weights;
    const float *x;
    float *y;
    uint64_t groups;
    uint64_t row_bytes;
    int use_avx2;
};

static void q4_gemv_range(void *ctx_ptr, uint64_t begin, uint64_t end, uint32_t worker_id)
{
    const struct q4_gemv_ctx *const ctx = (const struct q4_gemv_ctx *)ctx_ptr;
    uint64_t r;
    (void)worker_id;
    if (ctx->use_avx2) {
        for (r = begin; r < end; ++r) {
            q4_g64_dot_row_avx2(ctx->weights + r * ctx->row_bytes,
                                ctx->x, ctx->groups, &ctx->y[r]);
        }
    } else {
        for (r = begin; r < end; ++r) {
            q4_g64_dot_row_sse2(ctx->weights + r * ctx->row_bytes,
                                ctx->x, ctx->groups, &ctx->y[r]);
        }
    }
}

static int q4_check_dims(const uint8_t *weights, size_t weight_bytes,
                         const float *x, float *y, uint64_t rows, uint64_t cols,
                         uint64_t *out_groups, uint64_t *out_row_bytes)
{
    uint64_t groups, row_bytes;
    if (!weights || !x || !y) return -1;
    if (rows == 0UL || cols == 0UL || (cols % G4Q1_GROUP_SIZE) != 0UL) return -2;
    groups = cols / G4Q1_GROUP_SIZE;
    if (groups > (uint64_t)SIZE_MAX / G4Q1_BLOCK_BYTES) return -3;
    row_bytes = groups * G4Q1_BLOCK_BYTES;
    if (rows > (uint64_t)weight_bytes / row_bytes) return -4;
    *out_groups = groups;
    *out_row_bytes = row_bytes;
    return 0;
}

int q4_g64_gemv(const uint8_t *weights, size_t weight_bytes,
                const float *x, float *y, uint64_t rows, uint64_t cols)
{
    uint64_t groups = 0UL, row_bytes = 0UL;
    struct q4_gemv_ctx ctx;
    int rc = q4_check_dims(weights, weight_bytes, x, y, rows, cols, &groups, &row_bytes);
    if (rc != 0) return rc;

    ctx.weights = weights;
    ctx.x = x;
    ctx.y = y;
    ctx.groups = groups;
    ctx.row_bytes = row_bytes;
    ctx.use_avx2 = g_q4_use_avx2;

    if (g_q4_parallel_fn && g_q4_parallel_max > 1U && rows > 1UL) {
        g_q4_parallel_fn(g_q4_parallel_user, rows, g_q4_parallel_max, q4_gemv_range, &ctx);
    } else {
        q4_gemv_range(&ctx, 0UL, rows, 0U);
    }
    return 0;
}

int q4_g64_gemv_scalar_ref(const uint8_t *weights, size_t weight_bytes,
                           const float *x, float *y, uint64_t rows, uint64_t cols)
{
    uint64_t groups = 0UL, row_bytes = 0UL;
    uint64_t r, g, k;
    int rc = q4_check_dims(weights, weight_bytes, x, y, rows, cols, &groups, &row_bytes);
    if (rc != 0) return rc;

    for (r = 0UL; r < rows; ++r) {
        const uint8_t *row_p = weights + r * row_bytes;
        float acc = 0.0f;
        for (g = 0UL; g < groups; ++g) {
            const uint8_t *blk = row_p + g * G4Q1_BLOCK_BYTES;
            const uint16_t s16 = (uint16_t)((uint16_t)blk[0] | ((uint16_t)blk[1] << 8));
            const uint16_t l16 = (uint16_t)((uint16_t)blk[2] | ((uint16_t)blk[3] << 8));
            const float scale = fp16_to_f32_scalar(s16);
            const float lo = fp16_to_f32_scalar(l16);
            const float *xg = x + g * G4Q1_GROUP_SIZE;
            for (k = 0UL; k < 32UL; ++k) {
                const uint8_t packed = blk[4UL + k];
                const float w0 = lo + scale * (float)(packed & 0x0fU);
                const float w1 = lo + scale * (float)(packed >> 4);
                acc += w0 * xg[2UL * k];
                acc += w1 * xg[2UL * k + 1UL];
            }
        }
        y[r] = acc;
    }
    return 0;
}

/* ---- Bare-metal kernel self-test (static BSS, zero heap) ---- */

enum {
    ST_ROWS = 64,
    ST_COLS = 256,
    ST_GROUPS = ST_COLS / G4Q1_GROUP_SIZE,
    ST_ROW_BYTES = ST_GROUPS * G4Q1_BLOCK_BYTES,
    ST_WEIGHT_BYTES = ST_ROWS * ST_ROW_BYTES,
    ST_HDR_BYTES = 4096,
    ST_NORM_BYTES = ST_COLS * 2,
    ST_TOTAL_BYTES = ST_HDR_BYTES + ST_WEIGHT_BYTES + ST_NORM_BYTES
};

static uint8_t st_hdr_buf[ST_HDR_BYTES];
static uint8_t st_weights[ST_WEIGHT_BYTES];
static float st_x[ST_COLS];
static float st_y_single[ST_ROWS];
static float st_y_smp[ST_ROWS];
static float st_y_ref[ST_ROWS];

static uint32_t float_bits(float f)
{
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

int q4_bridge_kernel_self_test(uint32_t workers, uint64_t *out_hash)
{
    /* Exact dyadic FP16 scale/lo constants so scalar vs 4-lane SSE2 sums match
     * tightly (and dyadic subset is bit-exact), while 1-worker vs N-worker SMP
     * is guaranteed 0-ULP bit-exact. */
    static const uint16_t scales[4] = { 0x3000U, 0x3400U, 0x2c00U, 0x3800U }; /* 0.125, 0.25, 0.0625, 0.5 */
    static const uint16_t los[4]    = { 0xbc00U, 0xb800U, 0xc000U, 0xb400U }; /* -1.0, -0.5, -2.0, -0.25 */
    struct g4q1_header hdr;
    q4_parallel_fn saved_fn = g_q4_parallel_fn;
    void *saved_user = g_q4_parallel_user;
    uint32_t saved_max = g_q4_parallel_max;
    uint32_t seed = 0x13579bdfU;
    uint64_t fnv = 14695981039346656037ULL;
    size_t i;
    int r, g, k;

    /* 1. Build a valid 1-layer synthetic G4Q1 header and verify strict parser. */
    for (i = 0; i < sizeof(st_hdr_buf); ++i) st_hdr_buf[i] = 0U;
    wr32_le(st_hdr_buf + 0, G4Q1_MAGIC_U32);
    wr32_le(st_hdr_buf + 4, G4Q1_VERSION);
    wr32_le(st_hdr_buf + 8, ST_HDR_BYTES);
    wr32_le(st_hdr_buf + 12, G4Q1_GROUP_SIZE);
    wr32_le(st_hdr_buf + 16, 1U);
    wr32_le(st_hdr_buf + 20, ST_COLS);
    wr64_le(st_hdr_buf + 24, ST_HDR_BYTES + ST_NORM_BYTES);  /* embed_offset */
    wr64_le(st_hdr_buf + 32, ST_WEIGHT_BYTES);               /* embed_bytes */
    wr64_le(st_hdr_buf + 40, ST_HDR_BYTES + ST_WEIGHT_BYTES); /* temp check below */
    /* Place layer 0 at [ST_HDR_BYTES, ST_HDR_BYTES + ST_WEIGHT_BYTES/2),
     * final_norm right after, embed at second half so all spans are ordered. */
    wr64_le(st_hdr_buf + 56, ST_HDR_BYTES);                  /* L0 offset */
    wr64_le(st_hdr_buf + 64, ST_WEIGHT_BYTES / 2U);          /* L0 size */
    wr64_le(st_hdr_buf + 72, 1U);                            /* L0 flags = full */
    wr64_le(st_hdr_buf + 40, ST_HDR_BYTES + ST_WEIGHT_BYTES / 2U); /* final_norm */
    wr64_le(st_hdr_buf + 24, ST_HDR_BYTES + ST_WEIGHT_BYTES / 2U + ST_NORM_BYTES); /* embed_off */
    wr64_le(st_hdr_buf + 32, ST_WEIGHT_BYTES / 2U);          /* embed_bytes */
    wr64_le(st_hdr_buf + 48, ST_TOTAL_BYTES);                /* file_bytes */

    if (g4q1_parse_header(st_hdr_buf, sizeof(st_hdr_buf), ST_TOTAL_BYTES, &hdr) != NULL)
        return -10;
    if (hdr.n_layers != 1U || hdr.hidden_dim != ST_COLS || hdr.layers[0].flags != 1U)
        return -11;
    /* Negative check: truncated file_bytes must fail closed. */
    if (g4q1_parse_header(st_hdr_buf, sizeof(st_hdr_buf), ST_TOTAL_BYTES - 1U, &hdr) == NULL)
        return -12;

    /* 2. Populate deterministic dyadic weights and inputs. */
    for (i = 0; i < ST_COLS; ++i) {
        int v = (int)((i * 7U) % 9U) - 4;
        st_x[i] = (float)v * 0.25f;
    }
    for (r = 0; r < ST_ROWS; ++r) {
        for (g = 0; g < ST_GROUPS; ++g) {
            uint8_t *blk = st_weights + ((size_t)r * ST_GROUPS + (size_t)g) * G4Q1_BLOCK_BYTES;
            const uint16_t s16 = scales[(r + g) & 3];
            const uint16_t l16 = los[(r * 3 + g) & 3];
            blk[0] = (uint8_t)(s16 & 0xffU);
            blk[1] = (uint8_t)(s16 >> 8);
            blk[2] = (uint8_t)(l16 & 0xffU);
            blk[3] = (uint8_t)(l16 >> 8);
            for (k = 0; k < 32; ++k) {
                seed = seed * 1664525U + 1013904223U;
                blk[4 + k] = (uint8_t)(seed >> 24);
            }
        }
    }

    /* 3. Compute scalar FP32 reference. */
    if (q4_g64_gemv_scalar_ref(st_weights, sizeof(st_weights), st_x, st_y_ref, ST_ROWS, ST_COLS) != 0)
        return -20;

    /* 4. Run SSE2 assembly single-threaded (BSP only). */
    q4_bridge_set_parallel(NULL, NULL, 1U);
    if (q4_g64_gemv(st_weights, sizeof(st_weights), st_x, st_y_single, ST_ROWS, ST_COLS) != 0) {
        q4_bridge_set_parallel(saved_fn, saved_user, saved_max);
        return -21;
    }

    /* 5. Run SSE2 assembly across configured SMP AP worker pool. */
    q4_bridge_set_parallel(saved_fn, saved_user, workers ? workers : saved_max);
    if (q4_g64_gemv(st_weights, sizeof(st_weights), st_x, st_y_smp, ST_ROWS, ST_COLS) != 0) {
        q4_bridge_set_parallel(saved_fn, saved_user, saved_max);
        return -22;
    }
    q4_bridge_set_parallel(saved_fn, saved_user, saved_max);

    /* 6. Assert bit-exact 1-worker vs SMP parity AND exact scalar reference parity. */
    for (r = 0; r < ST_ROWS; ++r) {
        const uint32_t b1 = float_bits(st_y_single[r]);
        const uint32_t bp = float_bits(st_y_smp[r]);
        const uint32_t br = float_bits(st_y_ref[r]);
        if (b1 != bp) return -30;
        if (b1 != br) return -31;
        fnv ^= (uint64_t)bp;
        fnv *= 1099511628211ULL;
    }
    if (out_hash) *out_hash = fnv;
    return 0;
}
