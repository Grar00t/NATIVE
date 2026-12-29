#ifndef NIYAH_TOKENIZER_H
#define NIYAH_TOKENIZER_H

#include "niyah/niyah.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NIYAH_TOKENIZER_BYTE_VOCAB_SIZE 256U
#define NIYAH_TOKEN_BOS 256U
#define NIYAH_TOKEN_EOS 257U
#define NIYAH_TOKENIZER_BASE_VOCAB_SIZE 258U
#define NIYAH_TOKENIZER_IDENTITY_SHA256_SIZE 32U

typedef struct NiyahTokenizer NiyahTokenizer;

typedef struct NiyahTokenizerTrainConfig {
    uint32_t target_vocab_size;
    uint32_t min_pair_frequency;
} NiyahTokenizerTrainConfig;

NiyahStatus niyah_tokenizer_train(const uint8_t *corpus,
                                  size_t corpus_size,
                                  const NiyahTokenizerTrainConfig *config,
                                  NiyahTokenizer **out_tokenizer);

void niyah_tokenizer_destroy(NiyahTokenizer *tokenizer);

size_t niyah_tokenizer_vocab_size(const NiyahTokenizer *tokenizer);
size_t niyah_tokenizer_merge_count(const NiyahTokenizer *tokenizer);

NiyahStatus niyah_tokenizer_merge_at(const NiyahTokenizer *tokenizer,
                                     size_t merge_index,
                                     uint32_t *left_token,
                                     uint32_t *right_token,
                                     uint32_t *output_token);

NiyahStatus niyah_tokenizer_identity_sha256(
    const NiyahTokenizer *tokenizer,
    uint8_t out_identity[NIYAH_TOKENIZER_IDENTITY_SHA256_SIZE]);

NiyahStatus niyah_tokenizer_save(const NiyahTokenizer *tokenizer,
                                 const char *path);

NiyahStatus niyah_tokenizer_load(const char *path,
                                 NiyahTokenizer **out_tokenizer);

NiyahStatus niyah_tokenizer_encode(const NiyahTokenizer *tokenizer,
                                   const uint8_t *input,
                                   size_t input_size,
                                   uint32_t *output_tokens,
                                   size_t output_capacity,
                                   size_t *output_count);

NiyahStatus niyah_tokenizer_decode(const NiyahTokenizer *tokenizer,
                                   const uint32_t *tokens,
                                   size_t token_count,
                                   uint8_t *output_bytes,
                                   size_t output_capacity,
                                   size_t *output_size);

/* ---------------------------------------------------------------------
 * Tokenizer v2 (file format version 2). See docs/TOKENIZER_V2.md.
 *
 * Text is first cut into chunks by fixed, documented rules (letters, digits
 * in groups of up to 3, horizontal space, newlines, punctuation), and merges
 * never cross a chunk edge. Training counts unique chunks, so memory grows
 * with the number of different chunks, not with the size of the corpus.
 *
 * Ids 256..287 are special tokens. Encoding text never produces them: a
 * caller inserts them by id, so text from a file or a tool result can never
 * forge a tool-call or file marker. They decode to no bytes.
 * --------------------------------------------------------------------- */
#define NIYAH_TOKENIZER_V2_BASE_VOCAB_SIZE 288U
#define NIYAH_TOKENIZER_V2_RULES 1U

/* 256 and 257 keep their v1 meaning. */
#define NIYAH_TOKEN_PAD 258U
#define NIYAH_TOKEN_TOOL_CALL_BEGIN 259U
#define NIYAH_TOKEN_TOOL_CALL_END 260U
#define NIYAH_TOKEN_TOOL_RESULT_BEGIN 261U
#define NIYAH_TOKEN_TOOL_RESULT_END 262U
#define NIYAH_TOKEN_FILE_BEGIN 263U
#define NIYAH_TOKEN_FILE_END 264U
#define NIYAH_TOKEN_PATH_BEGIN 265U
#define NIYAH_TOKEN_PATH_END 266U
#define NIYAH_TOKEN_SYSTEM_BEGIN 267U
#define NIYAH_TOKEN_SYSTEM_END 268U
#define NIYAH_TOKEN_USER_BEGIN 269U
#define NIYAH_TOKEN_USER_END 270U
#define NIYAH_TOKEN_ASSISTANT_BEGIN 271U
#define NIYAH_TOKEN_ASSISTANT_END 272U
/* 273..287 are reserved for later special tokens. */

/* Flag: a single ASCII space directly before a letter run joins that run
 * (" return" is one chunk). Without it, spaces are always their own chunk. */
#define NIYAH_TOKENIZER_V2_SPACE_PREFIX 1U
#define NIYAH_TOKENIZER_V2_KNOWN_FLAGS NIYAH_TOKENIZER_V2_SPACE_PREFIX

/* Longest chunk in bytes; longer runs are cut at a character boundary. */
#define NIYAH_TOKENIZER_V2_MAX_CHUNK 128U

typedef struct NiyahTokenizerV2Config {
    uint32_t target_vocab_size;  /* >= 289 to learn any merge; up to 2^31 */
    uint64_t min_pair_frequency; /* >= 1 */
    uint32_t flags;              /* NIYAH_TOKENIZER_V2_* */
} NiyahTokenizerV2Config;

typedef struct NiyahChunkCounter NiyahChunkCounter;

/* Streaming training: create a counter, feed the corpus in any number of
 * pieces of any size (a piece may end in the middle of a character), then
 * train. The result does not depend on how the corpus was cut into pieces. */
NiyahStatus niyah_chunk_counter_create(uint32_t flags, NiyahChunkCounter **out_counter);
NiyahStatus niyah_chunk_counter_feed(NiyahChunkCounter *counter, const uint8_t *data, size_t size);
/* Unique chunks seen so far, and bytes held for them. */
/* Ends the current document: no chunk joins the end of one document to the
 * start of the next. Call it between files. */
NiyahStatus niyah_chunk_counter_end_document(NiyahChunkCounter *counter);
size_t niyah_chunk_counter_unique(const NiyahChunkCounter *counter);
size_t niyah_chunk_counter_bytes(const NiyahChunkCounter *counter);
NiyahStatus niyah_tokenizer_train_v2(NiyahChunkCounter *counter,
                                     const NiyahTokenizerV2Config *config,
                                     NiyahTokenizer **out_tokenizer);
void niyah_chunk_counter_destroy(NiyahChunkCounter *counter);

/* Same as above for a corpus already in memory. */
NiyahStatus niyah_tokenizer_train_v2_bytes(const uint8_t *corpus,
                                           size_t corpus_size,
                                           const NiyahTokenizerV2Config *config,
                                           NiyahTokenizer **out_tokenizer);

/* Ends (exclusive byte offsets) of the v2 chunks of input, for inspection and
 * tests. Like encode, NULL/0 output returns the count only. */
NiyahStatus niyah_tokenizer_v2_chunks(uint32_t flags,
                                      const uint8_t *input,
                                      size_t input_size,
                                      size_t *output_ends,
                                      size_t output_capacity,
                                      size_t *output_count);

/* 1 or 2. */
uint32_t niyah_tokenizer_version(const NiyahTokenizer *tokenizer);
/* 258 for v1, 288 for v2: the first id a merge can have. */
uint32_t niyah_tokenizer_base_vocab_size(const NiyahTokenizer *tokenizer);
/* Nonzero for ids that are special tokens in this tokenizer. */
int niyah_tokenizer_is_special(const NiyahTokenizer *tokenizer, uint32_t token);

/* Encodes into a newly allocated array (free() it) using up to `threads`
 * threads (0 means one per online CPU). The tokens are the same for every
 * thread count, and the same as niyah_tokenizer_encode. Works for v1 too
 * (single-threaded). */
NiyahStatus niyah_tokenizer_encode_alloc(const NiyahTokenizer *tokenizer,
                                         const uint8_t *input,
                                         size_t input_size,
                                         unsigned threads,
                                         uint32_t **out_tokens,
                                         size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif
