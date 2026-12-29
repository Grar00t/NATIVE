/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* Shared between the v1 tokenizer (niyah_tokenizer.c) and v2
 * (niyah_tokenizer_v2.c). Not part of the public API. */
#ifndef NIYAH_TOKENIZER_INTERNAL_H
#define NIYAH_TOKENIZER_INTERNAL_H

#include "niyah/tokenizer.h"

#include <stddef.h>
#include <stdint.h>

typedef struct NiyahTokenBytes {
    uint8_t *data;
    size_t length;
} NiyahTokenBytes;

typedef struct NiyahMerge {
    uint32_t left;
    uint32_t right;
    uint32_t output;
} NiyahMerge;

struct NiyahTokenizer {
    NiyahTokenBytes *vocab;
    size_t vocab_size;
    size_t vocab_capacity;
    NiyahMerge *merges;
    size_t merge_count;
    size_t merge_capacity;
    /* 1 or 2. Ids [256, base_vocab) are special tokens: never produced by
     * encoding text, never part of a merge, decoded to no bytes. */
    uint32_t version;
    uint32_t base_vocab;
    uint32_t flags;
};

static inline uint64_t niyah_pair_key(uint32_t left, uint32_t right)
{
    return ((uint64_t)left << 32U) | (uint64_t)right;
}

static inline int niyah_tok_is_special(uint32_t base_vocab, uint32_t token)
{
    return token >= NIYAH_TOKENIZER_BYTE_VOCAB_SIZE && token < base_vocab;
}

NiyahStatus niyah_tokenizer_alloc_internal(uint32_t target_vocab_size,
                                           uint32_t base_vocab,
                                           NiyahTokenizer **out_tokenizer);

NiyahStatus niyah_tokenizer_add_merge(NiyahTokenizer *tokenizer,
                                      uint32_t left,
                                      uint32_t right,
                                      uint32_t *out_token);

/* v2 encoding into a caller buffer, same contract as niyah_tokenizer_encode. */
NiyahStatus niyah_tokenizer_v2_encode(const NiyahTokenizer *tokenizer,
                                      const uint8_t *input,
                                      size_t input_size,
                                      uint32_t *output_tokens,
                                      size_t output_capacity,
                                      size_t *output_count);

#endif
