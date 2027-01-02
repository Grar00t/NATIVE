/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Freestanding streaming 60-layer Gemma 4 31B (G4Q1) inference engine for
 * Hadeed OS. Zero libc, zero libm, zero Linux dependencies.
 *
 * All weights stream directly from a raw 512-byte sector block device through
 * a caller-provided 4 MiB slab buffer, dispatching Q4_G64 GEMV rows across
 * q4_bridge's SMP worker pool (AVX2+FMA+F16C when available, SSE2 fallback).
 *
 * No floating-point values cross this header so -mgeneral-regs-only kernel
 * code can include and call it safely. */
#ifndef HADEED_G4_ENGINE_H
#define HADEED_G4_ENGINE_H

#include "q4_bridge.h"
#include <stddef.h>
#include <stdint.h>

#define G4_HIDDEN_DIM      5376U
#define G4_FFN_DIM         21504U
#define G4_VOCAB_SIZE      262144U
#define G4_N_HEADS         32U
#define G4_MAX_BATCH       16U
#define G4_MAX_SEQ         32U
#define G4_KV_LAYER_BYTES  (1024U * 1024U) /* 32 pos * 4096 * 4B * 2 (K+V) */
#define G4_SLAB_BYTES      (4U * 1024U * 1024U)
#define G4_ARENA_BYTES     (72U * 1024U * 1024U) /* 4 MiB slab + 60 MiB KV + ~8 MiB scratch */

/* Sector-level read callback (BSP-only; never invoked from SMP AP workers).
 * Returns 0 on success, non-zero on I/O error. */
typedef int (*g4_sector_read_fn)(void *user, uint64_t lba, uint32_t sectors, void *buf);

/* Optional progress callback after each completed layer (layer = 0..n_layers-1). */
typedef void (*g4_progress_fn)(void *user, uint32_t step, uint32_t layer, uint32_t n_layers);

struct g4_engine_cfg {
    g4_sector_read_fn read_sectors;
    void *read_user;
    uint64_t disk_bytes;     /* Total usable byte span of raw disk/partition */
    void *arena;             /* Caller-allocated contiguous RAM >= G4_ARENA_BYTES */
    size_t arena_bytes;
    uint32_t max_layers;     /* 0 = all layers in header (60) */
    g4_progress_fn progress; /* Optional progress hook */
    void *progress_user;
};

struct g4_engine_state {
    struct g4q1_header hdr;
    struct g4_engine_cfg cfg;
    uint32_t n_layers;
    uint32_t pos;            /* Number of tokens already cached in KV-cache */
    uint64_t bytes_read;     /* Cumulative bytes streamed from block device */
    /* Arena sub-slices (allocated once in g4_engine_init). */
    uint8_t *slab;
    uint8_t *kv_base;
    void *scratch;
};

/* Parse and validate a G4Q1 header at LBA 0 of a raw disk/partition.
 * Allows disk_bytes >= hdr.file_bytes (raw partitions may exceed exact file size).
 * Returns NULL on success, or a static diagnostic string on failure. */
const char *g4_probe_header(g4_sector_read_fn read_sectors, void *read_user,
                            uint64_t disk_bytes, struct g4q1_header *out_hdr);

/* Initialize engine state, probe/validate header, precompute RoPE tables,
 * and partition the caller-provided arena. Returns 0 on success. */
int g4_engine_init(struct g4_engine_state *st, const struct g4_engine_cfg *cfg);

/* Run a batched prefill or single-token decode step for tokens[0..n_tokens-1].
 * Appends K/V to the 60-layer KV-cache, computes final norm + tied LM head
 * for the last token in the batch, and writes greedy argmax token ID to
 * *out_next_token (and optional max-logit bits to *out_max_logit_bits).
 * Returns 0 on success, negative on error. */
int g4_engine_step(struct g4_engine_state *st,
                   const uint32_t *tokens, uint32_t n_tokens,
                   uint32_t *out_next_token, uint32_t *out_max_logit_bits);

#endif /* HADEED_G4_ENGINE_H */
