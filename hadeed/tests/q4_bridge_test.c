/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 * Host unit test (ASan+UBSan) for Hadeed's freestanding G4Q1 validator and
 * pure x86-64 SSE2 assembly Q4_G64 GEMV bridge. */
#include "q4_bridge.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *msg)
{
    fprintf(stderr, "q4_bridge_test FAIL: %s\n", msg);
    exit(1);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)(v & 0xffffffffUL));
    wr32(p + 4, (uint32_t)(v >> 32));
}

struct sim_smp_state {
    uint32_t calls;
    uint32_t workers_used;
};

static void sim_smp_dispatch(void *user, uint64_t count, uint32_t max_workers,
                             q4_range_fn fn, void *fn_ctx)
{
    struct sim_smp_state *st = (struct sim_smp_state *)user;
    uint32_t nw = max_workers;
    uint32_t w;
    if (nw == 0U) nw = 1U;
    if ((uint64_t)nw > count) nw = (uint32_t)count;
    st->calls++;
    st->workers_used = nw;
    for (w = 0U; w < nw; ++w) {
        uint64_t begin = (count * w) / nw;
        uint64_t end = (count * (w + 1U)) / nw;
        if (begin < end) fn(fn_ctx, begin, end, w);
    }
}

static void test_g4q1_header_validation(void)
{
    uint8_t hdr_buf[4096];
    struct g4q1_header hdr;
    uint64_t off = 4096UL;
    uint32_t i;

    memset(hdr_buf, 0, sizeof(hdr_buf));
    wr32(hdr_buf + 0, G4Q1_MAGIC_U32);
    wr32(hdr_buf + 4, G4Q1_VERSION);
    wr32(hdr_buf + 8, 4096U);
    wr32(hdr_buf + 12, 64U);
    wr32(hdr_buf + 16, 60U);
    wr32(hdr_buf + 20, 5376U);

    for (i = 0U; i < 60U; ++i) {
        uint64_t sz = (i % 6U == 5U) ? 280000000UL : 265000000UL;
        uint64_t fl = (i % 6U == 5U) ? 1UL : 2UL;
        wr64(hdr_buf + 56 + i * 24 + 0, off);
        wr64(hdr_buf + 56 + i * 24 + 8, sz);
        wr64(hdr_buf + 56 + i * 24 + 16, fl);
        off += sz;
    }
    wr64(hdr_buf + 40, off);              /* final_norm_offset */
    off += 10752UL;
    wr64(hdr_buf + 24, off);              /* embed_offset */
    wr64(hdr_buf + 32, 792723456UL);      /* embed_bytes */
    off += 792723456UL;
    wr64(hdr_buf + 48, off);              /* file_bytes */

    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) != NULL)
        die("valid 60-layer G4Q1 header rejected");
    if (hdr.n_layers != 60U || hdr.hidden_dim != 5376U || hdr.embed_bytes != 792723456UL)
        die("parsed 60-layer G4Q1 fields mismatch");

    /* Negative controls */
    if (g4q1_parse_header(hdr_buf, 55U, off, &hdr) == NULL)
        die("truncated fixed header accepted");
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off - 1UL, &hdr) == NULL)
        die("file_bytes mismatch accepted");

    hdr_buf[0] = 'X';
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) == NULL)
        die("bad magic accepted");
    hdr_buf[0] = 'G';

    wr32(hdr_buf + 4, 2U);
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) == NULL)
        die("bad version accepted");
    wr32(hdr_buf + 4, 1U);

    wr32(hdr_buf + 12, 32U);
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) == NULL)
        die("bad group_size accepted");
    wr32(hdr_buf + 12, 64U);

    wr32(hdr_buf + 16, 61U);
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) == NULL)
        die("n_layers > 60 accepted");
    wr32(hdr_buf + 16, 60U);

    wr32(hdr_buf + 20, 5375U);
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) == NULL)
        die("non-multiple-of-64 hidden_dim accepted");
    wr32(hdr_buf + 20, 5376U);

    /* Overlapping layer 1 inside layer 0 */
    wr64(hdr_buf + 56 + 24 + 0, 4096UL);
    if (g4q1_parse_header(hdr_buf, sizeof(hdr_buf), off, &hdr) == NULL)
        die("overlapping layer span accepted");
}

static void test_fp16_edge_and_gemv_parity(void)
{
    /* Include Gemma-4 hidden_dim=5376 (84 groups per row) and subnormal fp16! */
    const uint64_t rows = 16UL;
    const uint64_t cols = 5376UL;
    const uint64_t groups = cols / G4Q1_GROUP_SIZE;
    const size_t wbytes = (size_t)(rows * groups * G4Q1_BLOCK_BYTES);
    uint8_t *w = (uint8_t *)malloc(wbytes);
    float *x = (float *)malloc((size_t)cols * sizeof(float));
    float *y1 = (float *)malloc((size_t)rows * sizeof(float));
    float *y4 = (float *)malloc((size_t)rows * sizeof(float));
    float *yr = (float *)malloc((size_t)rows * sizeof(float));
    struct sim_smp_state smp = {0U, 0U};
    uint32_t seed = 0x2468ace1U;
    double max_abs = 0.0;
    double max_rel = 0.0;
    uint64_t r, g, c;

    if (!w || !x || !y1 || !y4 || !yr) die("oom");

    for (c = 0UL; c < cols; ++c) {
        seed = seed * 1664525U + 1013904223U;
        x[c] = ((float)(int32_t)((seed >> 16) & 0xffU) - 128.0f) * 0.015625f;
    }

    /* Mix normal, zero, -0.0, and subnormal fp16 scales/los */
    static const uint16_t edge_fp16[8] = {
        0x0000U, /* +0.0 */
        0x8000U, /* -0.0 */
        0x0001U, /* min positive subnormal 2^-24 */
        0x83ffU, /* max negative subnormal */
        0x211fU, /* ~0.0100 */
        0xa800U, /* -0.03125 */
        0x3400U, /* 0.25 */
        0xbc00U  /* -1.0 */
    };

    for (r = 0UL; r < rows; ++r) {
        for (g = 0UL; g < groups; ++g) {
            uint8_t *blk = w + (size_t)((r * groups + g) * G4Q1_BLOCK_BYTES);
            uint16_t s16 = edge_fp16[(r + g) & 7U];
            uint16_t l16 = edge_fp16[(r * 3U + g + 1U) & 7U];
            size_t k;
            blk[0] = (uint8_t)(s16 & 0xffU);
            blk[1] = (uint8_t)(s16 >> 8);
            blk[2] = (uint8_t)(l16 & 0xffU);
            blk[3] = (uint8_t)(l16 >> 8);
            for (k = 0U; k < 32U; ++k) {
                seed = seed * 1664525U + 1013904223U;
                blk[4U + k] = (uint8_t)(seed >> 24);
            }
        }
    }

    if (q4_g64_gemv_scalar_ref(w, wbytes, x, yr, rows, cols) != 0)
        die("scalar ref failed");

    q4_bridge_set_parallel(NULL, NULL, 1U);
    if (q4_g64_gemv(w, wbytes, x, y1, rows, cols) != 0)
        die("single-worker gemv failed");

    q4_bridge_set_parallel(sim_smp_dispatch, &smp, 4U);
    if (q4_g64_gemv(w, wbytes, x, y4, rows, cols) != 0)
        die("4-worker gemv failed");
    if (smp.calls != 1U || smp.workers_used != 4U)
        die("parallel hook did not dispatch 4 workers");

    if (memcmp(y1, y4, (size_t)rows * sizeof(float)) != 0)
        die("1-worker vs 4-worker output is not bit-exact");

    for (r = 0UL; r < rows; ++r) {
        double diff = fabs((double)y1[r] - (double)yr[r]);
        double rel = diff / (1.0 + fabs((double)yr[r]));
        if (diff > max_abs) max_abs = diff;
        if (rel > max_rel) max_rel = rel;
        /* Over 5376 signed FP32 terms with cancellation, 4-lane SIMD vs sequential
         * FP32 accumulation differs at ~O(sqrt(N)*eps*L1) ~ 1e-4..1e-3. */
        if (diff > 1e-3) {
            fprintf(stderr, "row %llu: asm=%.9g ref=%.9g diff=%.3e rel=%.3e\n",
                    (unsigned long long)r, y1[r], yr[r], diff, rel);
            die("SSE2 asm vs scalar fp32 reference exceeded tolerance");
        }
    }

    /* Bounds & negative checks */
    if (q4_g64_gemv(w, wbytes - 1U, x, y1, rows, cols) == 0)
        die("truncated weight buffer accepted");
    if (q4_g64_gemv(w, wbytes, x, y1, rows, cols - 1U) == 0)
        die("non-multiple-of-64 cols accepted");

    /* AVX2 + FMA + F16C parity & 1v4 SMP bit-exact check when host supports it */
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("f16c")) {
        float *ya1 = (float *)malloc((size_t)rows * sizeof(float));
        float *ya4 = (float *)malloc((size_t)rows * sizeof(float));
        double avx_max_abs = 0.0;
        if (!ya1 || !ya4) die("oom avx2");
        q4_bridge_set_avx2(1);
        q4_bridge_set_parallel(NULL, NULL, 1U);
        if (q4_g64_gemv(w, wbytes, x, ya1, rows, cols) != 0)
            die("single-worker avx2 gemv failed");
        q4_bridge_set_parallel(sim_smp_dispatch, &smp, 4U);
        if (q4_g64_gemv(w, wbytes, x, ya4, rows, cols) != 0)
            die("4-worker avx2 gemv failed");
        if (memcmp(ya1, ya4, (size_t)rows * sizeof(float)) != 0)
            die("1-worker vs 4-worker AVX2 output is not bit-exact");
        for (r = 0UL; r < rows; ++r) {
            double diff = fabs((double)ya1[r] - (double)yr[r]);
            if (diff > avx_max_abs) avx_max_abs = diff;
            if (diff > 1e-3) {
                fprintf(stderr, "avx2 row %llu: asm=%.9g ref=%.9g diff=%.3e\n",
                        (unsigned long long)r, ya1[r], yr[r], diff);
                die("AVX2 asm vs scalar fp32 reference exceeded tolerance");
            }
        }
        printf("q4_bridge_test: AVX2+FMA+F16C 5376-col parity (max_abs=%.2e) and 1v4 SMP bit-exact passed\n",
               avx_max_abs);
        q4_bridge_set_avx2(0);
        free(ya1);
        free(ya4);
    }

    /* Run the kernel self-test itself under host ASan+UBSan with 4 workers */
    {
        uint64_t h_single = 0UL, h_smp = 0UL;
        q4_bridge_set_parallel(NULL, NULL, 1U);
        if (q4_bridge_kernel_self_test(1U, &h_single) != 0)
            die("kernel self-test (1 worker) failed");
        q4_bridge_set_parallel(sim_smp_dispatch, &smp, 4U);
        if (q4_bridge_kernel_self_test(4U, &h_smp) != 0)
            die("kernel self-test (4 workers) failed");
        if (h_single != h_smp)
            die("kernel self-test hash mismatch 1 vs 4 workers");
        printf("q4_bridge_test: G4Q1 header/bounds, 5376-col fp16 edge + SSE2 asm parity (max_abs=%.2e max_rel=%.2e), and 1v4 SMP bit-exact (hash=0x%016llx / %llu) passed\n",
               max_abs, max_rel, (unsigned long long)h_smp, (unsigned long long)h_smp);
    }

    free(w);
    free(x);
    free(y1);
    free(y4);
    free(yr);
}

int main(void)
{
    test_g4q1_header_validation();
    test_fp16_edge_and_gemv_parity();
    return 0;
}
