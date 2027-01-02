/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Freestanding G4Q1 (Q4_G64 asymmetric) validator and SSE2 assembly GEMV
 * bridge for Hadeed. No libc, no heap, no Linux dependencies.
 *
 * No floating-point value is passed or returned by value across this header
 * so -mgeneral-regs-only kernel code can call it safely. */
#ifndef HADEED_Q4_BRIDGE_H
#define HADEED_Q4_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#define G4Q1_MAGIC_U32          0x31513447U /* "G4Q1" little-endian */
#define G4Q1_VERSION            1U
#define G4Q1_GROUP_SIZE         64U
#define G4Q1_BLOCK_BYTES        36U
#define G4Q1_MAX_LAYERS         60U
#define G4Q1_FIXED_HEADER_BYTES 56U
#define G4Q1_LAYER_RECORD_BYTES 24U

struct g4q1_layer_desc {
    uint64_t offset;
    uint64_t size;
    uint64_t flags;
};

struct g4q1_header {
    uint32_t version;
    uint32_t header_bytes;
    uint32_t group_size;
    uint32_t n_layers;
    uint32_t hidden_dim;
    uint64_t embed_offset;
    uint64_t embed_bytes;
    uint64_t final_norm_offset;
    uint64_t file_bytes;
    struct g4q1_layer_desc layers[G4Q1_MAX_LAYERS];
};

typedef void (*q4_range_fn)(void *fn_ctx, uint64_t begin, uint64_t end, uint32_t worker_id);
typedef void (*q4_parallel_fn)(void *user, uint64_t count, uint32_t max_workers,
                               q4_range_fn fn, void *fn_ctx);

/* Parse and strictly bounds-check a G4Q1 header buffer against total_file_bytes.
 * Returns NULL on success, or a short static diagnostic string on error. */
const char *g4q1_parse_header(const void *buf, size_t buf_size,
                              uint64_t total_file_bytes,
                              struct g4q1_header *out);

/* Configure optional parallel row dispatcher (e.g. Hadeed SMP AP worker pool). */
void q4_bridge_set_parallel(q4_parallel_fn fn, void *user, uint32_t max_workers);

/* Enable or disable AVX2+FMA+F16C dot kernel (caller must verify CPU/OS support). */
void q4_bridge_set_avx2(int enable);
int q4_bridge_uses_avx2(void);

/* Pure x86-64 SSE2 and AVX2 assembly single-row Q4_G64 dot products. */
void q4_g64_dot_row_sse2(const uint8_t *blocks, const float *x,
                         uint64_t groups, float *out_sum);
void q4_g64_dot_row_avx2(const uint8_t *blocks, const float *x,
                         uint64_t groups, float *out_sum);

/* Parallelized Q4_G64 matrix-vector product y[0..rows) = W * x[0..cols).
 * Returns 0 on success, negative on invalid arguments or bounds failure. */
int q4_g64_gemv(const uint8_t *weights, size_t weight_bytes,
                const float *x, float *y, uint64_t rows, uint64_t cols);

/* Scalar freestanding FP32 reference implementation for numerical verification. */
int q4_g64_gemv_scalar_ref(const uint8_t *weights, size_t weight_bytes,
                           const float *x, float *y, uint64_t rows, uint64_t cols);

/* Bare-metal kernel self-test: validates a synthetic G4Q1 header and verifies
 * bit-exact parity of q4_g64_gemv (via q4_g64_dot_row_sse2) between 1 worker
 * and the configured SMP AP worker pool, plus scalar FP32 reference parity.
 * Returns 0 on pass and writes the output FNV-1a hash to *out_hash. */
int q4_bridge_kernel_self_test(uint32_t workers, uint64_t *out_hash);

#endif /* HADEED_Q4_BRIDGE_H */
