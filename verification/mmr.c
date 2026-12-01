#include "mmr.h"

static void mmr_copy_digest(uint8_t out[32], const uint8_t in[32])
{
    uint32_t i;
    for (i = 0; i < 32u; ++i)
        out[i] = in[i];
}

static void mmr_zero_digest(uint8_t out[32])
{
    uint32_t i;
    for (i = 0; i < 32u; ++i)
        out[i] = 0;
}

static int mmr_digest_equal(const uint8_t left[32], const uint8_t right[32])
{
    uint32_t difference = 0, i;
    for (i = 0; i < 32u; ++i)
        difference |= (uint32_t)(left[i] ^ right[i]);
    return difference == 0u;
}

static int mmr_digest_is_zero(const uint8_t digest[32])
{
    uint32_t value = 0, i;
    for (i = 0; i < 32u; ++i)
        value |= digest[i];
    return value == 0u;
}

MMR_API void mmr_hash_leaf(const uint8_t record[32], uint8_t out[32], MmrWorkspace *w)
{
    uint32_t i;
    w->input[0] = 0u;
    for (i = 0; i < 32u; ++i)
        w->input[i + 1u] = record[i];
    (void)mmr_sha256_short(w->input, 33u, out, &w->sha);
}

static void mmr_hash_pair(uint32_t domain, const uint8_t left[32],
                          const uint8_t right[32], uint8_t out[32],
                          MmrWorkspace *w)
{
    uint32_t i;
    w->input[0] = (uint8_t)domain;
    for (i = 0; i < 32u; ++i) {
        w->input[i + 1u] = left[i];
        w->input[i + 33u] = right[i];
    }
    (void)mmr_sha256_short(w->input, 65u, out, &w->sha);
}

MMR_API void mmr_hash_node(const uint8_t left[32], const uint8_t right[32],
                   uint8_t out[32], MmrWorkspace *w)
{
    mmr_hash_pair(1u, left, right, out, w);
}

MMR_API void mmr_hash_bag(const uint8_t left[32], const uint8_t right[32],
                  uint8_t out[32], MmrWorkspace *w)
{
    mmr_hash_pair(2u, left, right, out, w);
}

MMR_API void mmr_hash_root(uint32_t leaf_count, const uint8_t bag[32],
                   uint8_t out[32], MmrWorkspace *w)
{
    uint32_t i;
    w->input[0] = 3u;
    w->input[1] = (uint8_t)(leaf_count >> 24);
    w->input[2] = (uint8_t)(leaf_count >> 16);
    w->input[3] = (uint8_t)(leaf_count >> 8);
    w->input[4] = (uint8_t)leaf_count;
    for (i = 0; i < 32u; ++i)
        w->input[i + 5u] = bag[i];
    (void)mmr_sha256_short(w->input, 37u, out, &w->sha);
}

static int mmr_state_valid(const MmrState *state)
{
    uint32_t height;
    if (state->leaf_count > MMR_MAX_LEAVES)
        return 0;
    for (height = 0; height < MMR_HEIGHTS; ++height) {
        if ((state->leaf_count & (1u << height)) == 0u &&
            !mmr_digest_is_zero(state->peaks[height]))
            return 0;
    }
    return 1;
}

/* The sole peak-bagging implementation for both state and proof roots.
 * A separate occupancy flag is necessary even when the first peak is zero.
 * Layout 0 is height-indexed state; layout 1 is descending-height proof. */
static void mmr_root_from_peaks(uint32_t count,
                                const uint8_t peaks[MMR_HEIGHTS][MMR_DIGEST_BYTES],
                                uint32_t bag_order, uint8_t out[32],
                                MmrWorkspace *w)
{
    uint32_t height, remaining = 0u, have_bag = 0u;
    for (height = 0; height < MMR_HEIGHTS; ++height)
        remaining += (count >> height) & 1u;
    mmr_zero_digest(w->bag);
    for (height = 0; height < MMR_HEIGHTS; ++height) {
        if ((count & (1u << height)) != 0u) {
            uint32_t index = bag_order != 0u ? --remaining : height;
            const uint8_t *peak = peaks[index];
            if (have_bag == 0u) {
                mmr_copy_digest(w->bag, peak);
                have_bag = 1u;
            } else {
                mmr_hash_bag(peak, w->bag, w->bag, w);
            }
        }
    }
    mmr_hash_root(count, w->bag, out, w);
}

MMR_API void mmr_init(MmrState *state)
{
    uint32_t height;
    if (state == 0)
        return;
    state->leaf_count = 0u;
    for (height = 0; height < MMR_HEIGHTS; ++height)
        mmr_zero_digest(state->peaks[height]);
}

MMR_API MmrStatus mmr_append(MmrState *state, const uint8_t record[32], MmrWorkspace *w)
{
    uint32_t count, height;
    if (state == 0 || record == 0 || w == 0 || !mmr_state_valid(state))
        return MMR_INVALID;
    count = state->leaf_count;
    if (count == MMR_MAX_LEAVES)
        return MMR_FULL;
    mmr_hash_leaf(record, w->current, w);
    for (height = 0; height < MMR_HEIGHTS; ++height) {
        if ((count & (1u << height)) != 0u) {
            mmr_hash_node(state->peaks[height], w->current, w->current, w);
            mmr_zero_digest(state->peaks[height]);
        } else {
            mmr_copy_digest(state->peaks[height], w->current);
            state->leaf_count = count + 1u;
            return MMR_OK;
        }
    }
    /* Unreachable for a validated count below MMR_MAX_LEAVES. */
    return MMR_INVALID;
}

MMR_API MmrStatus mmr_recompute_root(const MmrState *state, uint8_t out[32],
                             MmrWorkspace *w)
{
    if (state == 0 || out == 0 || w == 0 || !mmr_state_valid(state))
        return MMR_INVALID;
    mmr_root_from_peaks(state->leaf_count, state->peaks, 0u, out, w);
    return MMR_OK;
}

MMR_API MmrStatus mmr_verify_proof(const MmrProof *proof, const uint8_t record[32],
                           const uint8_t expected_root[32], MmrWorkspace *w)
{
    uint32_t height, offset = 0u, total_peaks = 0u;
    uint32_t target_height = MMR_HEIGHTS, target_peak = MMR_HEIGHTS;
    uint32_t local_index = 0u, i;
    if (proof == 0 || record == 0 || expected_root == 0 || w == 0)
        return MMR_INVALID;
    if (proof->leaf_count == 0u || proof->leaf_count > MMR_MAX_LEAVES ||
        proof->leaf_index >= proof->leaf_count)
        return MMR_INVALID;
    for (i = 0; i < MMR_HEIGHTS; ++i) {
        height = MMR_HEIGHTS - 1u - i;
        if ((proof->leaf_count & (1u << height)) != 0u) {
            uint32_t span = 1u << height;
            if (proof->leaf_index >= offset &&
                proof->leaf_index - offset < span) {
                target_height = height;
                target_peak = total_peaks;
                local_index = proof->leaf_index - offset;
            }
            offset += span;
            ++total_peaks;
        }
    }
    if (target_height >= MMR_HEIGHTS || target_peak >= MMR_HEIGHTS ||
        proof->peak_index_in_bag != target_peak ||
        proof->sibling_count != target_height || proof->peak_count != total_peaks)
        return MMR_INVALID;
    for (i = 0; i < MMR_HEIGHTS; ++i) {
        if ((i >= proof->sibling_count && !mmr_digest_is_zero(proof->siblings[i])) ||
            (i >= proof->peak_count && !mmr_digest_is_zero(proof->peaks[i])))
            return MMR_INVALID;
    }
    mmr_hash_leaf(record, w->current, w);
    for (height = 0; height < MMR_HEIGHTS; ++height) {
        if (height >= target_height)
            break;
        if (((local_index >> height) & 1u) != 0u)
            mmr_hash_node(proof->siblings[height], w->current, w->current, w);
        else
            mmr_hash_node(w->current, proof->siblings[height], w->current, w);
    }
    if (!mmr_digest_equal(w->current, proof->peaks[target_peak]))
        return MMR_INVALID;
    mmr_root_from_peaks(proof->leaf_count, proof->peaks, 1u, w->digest, w);
    return mmr_digest_equal(w->digest, expected_root) ? MMR_OK : MMR_INVALID;
}
