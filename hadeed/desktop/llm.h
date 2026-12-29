/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * Runs a GGUF language model of the "llama" architecture on the processor:
 * F32, F16, Q4_0, Q5_0, Q8_0, Q4_K and Q6_K weights, the SentencePiece
 * ("llama") and byte-pair ("gpt2") tokenizers. No C library and no heap: the
 * caller gives the file's bytes and one block of memory. The file is
 * untrusted; every offset and size in it is checked.
 *
 * No floating point value is passed to or returned from these functions: the
 * engine is built with SSE and its callers in the kernel are not, so such a
 * value would not arrive. */
#ifndef HADEED_LLM_H
#define HADEED_LLM_H

#include <stddef.h>
#include <stdint.h>

#define LLM_CONTEXT_MAX 512

struct llm;

/* NULL on success, else what is wrong. The file's bytes and work must stay as
 * they are for as long as the model is used. work is 16-byte aligned. */
const char *llm_open(struct llm **out, const void *file, size_t size, void *work, size_t work_size);
/* The tokens of a prompt, with the beginning token or the chat frame the model
 * expects; how many, or -1 when they do not fit. */
int llm_prompt(struct llm *m, const char *text, int *tokens, int capacity);
/* Feeds one token at the next position. The scores of the token after it, or
 * NULL when the token is out of range or the context is full. */
const float *llm_eval(struct llm *m, int token);
/* Forgets the conversation. */
void llm_reset(struct llm *m);
int llm_context(const struct llm *m);
int llm_vocabulary(const struct llm *m);
/* The best token; with a temperature above 0, in hundredths, one drawn by
 * *seed. */
int llm_pick(struct llm *m, const float *scores, unsigned percent, uint64_t *seed);
int llm_is_end(const struct llm *m, int token);
/* Optional parallel row-range hook for matmul (e.g. SMP AP worker pool).
 * fn(fn_ctx, begin, end, worker_id) is invoked with distinct worker_id < max_workers. */
typedef void (*llm_range_fn)(void *fn_ctx, uint64_t begin, uint64_t end, uint32_t worker_id);
typedef void (*llm_parallel_fn)(void *user, uint64_t count, uint32_t max_workers,
                                llm_range_fn fn, void *fn_ctx);
void llm_set_parallel(llm_parallel_fn fn, void *user);

/* The bytes a token stands for, never more than capacity. */
size_t llm_piece(const struct llm *m, int token, char *out, size_t capacity);

#endif
