#ifndef NATIVE_VERIFICATION_MMR_H
#define NATIVE_VERIFICATION_MMR_H

#include <stdint.h>
#include "sha256.h"

#define MMR_HEIGHTS 16u
#define MMR_DIGEST_BYTES 32u
#define MMR_MAX_LEAVES 65535u

typedef enum {
    MMR_OK = 0,
    MMR_INVALID = 1,
    MMR_FULL = 2
} MmrStatus;

/* Bit h of leaf_count is the occupancy bit for peaks[h]. Hash bytes never
 * determine occupancy. An occupied zero digest is data, not an empty slot. */
typedef struct {
    uint32_t leaf_count;
    uint8_t peaks[MMR_HEIGHTS][MMR_DIGEST_BYTES];
} MmrState;

/* Peaks are in descending height (left-to-right) order and include the
 * target peak. Siblings run from leaf level upwards. All unused array slots
 * must be zero. The verifier derives every count/index from leaf_count and
 * leaf_index; the serialized fields must match those derived values. */
typedef struct {
    uint32_t leaf_count;
    uint32_t leaf_index;
    uint32_t peak_index_in_bag;
    uint32_t sibling_count;
    uint32_t peak_count;
    uint8_t siblings[MMR_HEIGHTS][MMR_DIGEST_BYTES];
    uint8_t peaks[MMR_HEIGHTS][MMR_DIGEST_BYTES];
} MmrProof;

/* Caller-owned scratch: use one instance per concurrent invocation.
 * State/proof/record/output buffers must not overlap this workspace. */
typedef struct {
    MmrSha256Workspace sha;
    uint8_t input[65];
    uint8_t current[MMR_DIGEST_BYTES];
    uint8_t bag[MMR_DIGEST_BYTES];
    uint8_t digest[MMR_DIGEST_BYTES];
} MmrWorkspace;

/* Initialization clears count and every peak; a null state is ignored. */
MMR_API void mmr_init(MmrState *state);

/* Rejects noncanonical state, null arguments, and capacity overflow before
 * changing state. A successful append clears every peak consumed by carry. */
MMR_API MmrStatus mmr_append(MmrState *state, const uint8_t record[MMR_DIGEST_BYTES],
                     MmrWorkspace *workspace);
MMR_API MmrStatus mmr_recompute_root(const MmrState *state,
                             uint8_t out[MMR_DIGEST_BYTES],
                             MmrWorkspace *workspace);
MMR_API MmrStatus mmr_verify_proof(const MmrProof *proof,
                           const uint8_t record[MMR_DIGEST_BYTES],
                           const uint8_t expected_root[MMR_DIGEST_BYTES],
                           MmrWorkspace *workspace);

/* Hash helpers require nonnull, valid buffers. Input digests may alias out.
 * Domain bytes: leaf=0, node=1, bag=2, root=3. Root binds BE32 leaf_count.
 * The root bag is folded right-to-left; the empty bag is 32 zero bytes. */
MMR_API void mmr_hash_leaf(const uint8_t record[MMR_DIGEST_BYTES],
                   uint8_t out[MMR_DIGEST_BYTES], MmrWorkspace *workspace);
MMR_API void mmr_hash_node(const uint8_t left[MMR_DIGEST_BYTES],
                   const uint8_t right[MMR_DIGEST_BYTES],
                   uint8_t out[MMR_DIGEST_BYTES], MmrWorkspace *workspace);
MMR_API void mmr_hash_bag(const uint8_t left[MMR_DIGEST_BYTES],
                  const uint8_t right[MMR_DIGEST_BYTES],
                  uint8_t out[MMR_DIGEST_BYTES], MmrWorkspace *workspace);
MMR_API void mmr_hash_root(uint32_t leaf_count, const uint8_t bag[MMR_DIGEST_BYTES],
                   uint8_t out[MMR_DIGEST_BYTES], MmrWorkspace *workspace);

#endif
