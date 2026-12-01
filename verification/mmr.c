#include "mmr.h"

/* MMR_PROOF_LOOPS_V6: shared callbacks; BPF uses bounded kernel loop driver. */
#if defined(NATIVE_BPF) && NATIVE_BPF
#define MMR_UNROLL _Pragma("clang loop unroll(full)")
#define mmr_run_loop(n, fn, ctx) mmr_bpf_loop((n), (fn), (ctx), 0u)
#else
#define MMR_UNROLL
static long mmr_run_loop(uint32_t n, long (*fn)(uint32_t, void *), void *ctx)
{
    uint32_t i;
    for (i = 0; i < n; ++i)
        if (fn(i, ctx) != 0)
            return (long)i + 1;
    return (long)n;
}
#endif

/* The checked index mask is only a verifier-visible bound, not normalization. */
MMR_TINY_INLINE uint32_t mmr_index16(uint32_t i)
{
#if defined(NATIVE_BPF) && NATIVE_BPF
    _Static_assert(MMR_HEIGHTS == 16u, "expected 16 slots");
    __asm__ __volatile__("" : "+r"(i));
    i &= 15u;
#endif
    return i;
}

MMR_TINY_INLINE uint32_t mmr_popcount16(uint32_t v)
{
    v &= 65535u;
    v -= (v >> 1u) & 0x5555u;
    v = (v & 0x3333u) + ((v >> 2u) & 0x3333u);
    v = (v + (v >> 4u)) & 0x0f0fu;
    return (v + (v >> 8u)) & 31u;
}

/* For index < count, the highest differing bit selects the containing peak. */
MMR_TINY_INLINE uint32_t mmr_peak_height(uint32_t count, uint32_t index)
{
    uint32_t v = count ^ index;
    v |= v >> 1u;
    v |= v >> 2u;
    v |= v >> 4u;
    v |= v >> 8u;
    return mmr_popcount16(v) - 1u;
}

static void mmr_copy_digest(uint8_t out[32], const uint8_t in[32])
{
    uint32_t i;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i)
        out[i] = in[i];
}

static void mmr_zero_digest(uint8_t out[32])
{
    uint32_t i;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i)
        out[i] = 0;
}

static int mmr_digest_equal(const uint8_t left[32], const uint8_t right[32])
{
    uint32_t difference = 0, i;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i) {
        difference |= (uint32_t)(left[i] ^ right[i]);
#if defined(NATIVE_BPF) && NATIVE_BPF
        /* MMR_SCALAR_DIGEST_V8: prevent vector-compare lowering into
         * 32 independent branches in the BPF backend. */
        __asm__ __volatile__("" : "+r"(difference));
#endif
    }
    return difference == 0u;
}

static int mmr_digest_is_zero(const uint8_t digest[32])
{
    uint32_t value = 0, i;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i)
        value |= digest[i];
    return value == 0u;
}

/* MMR_GLOBAL_WORKSPACE_V7: a typed, fixed-size BPF-to-BPF ABI.
 * The global call is verified independently of leaf/branch/bag/root callers.
 * Its digest is staged in w->digest; no pointer escapes the workspace. */
#if (defined(NATIVE_BPF) && NATIVE_BPF) || defined(MMR_V7_EMULATE)
#if defined(NATIVE_BPF) && NATIVE_BPF
__attribute__((noinline))
#else
static
#endif
int mmr_sha_workspace(MmrWorkspace *w, uint32_t length)
{
    if (w == 0)
        return 1;
    switch (length) {
    case 33u:
        return mmr_sha256_short(w->input, 33u, w->digest, &w->sha);
    case 37u:
        return mmr_sha256_short(w->input, 37u, w->digest, &w->sha);
    case 65u:
        return mmr_sha256_short(w->input, 65u, w->digest, &w->sha);
    default:
        return 1;
    }
}
#endif

MMR_TINY_INLINE int mmr_hash_workspace(MmrWorkspace *w, uint32_t length,
                                     uint8_t out[32])
{
#if (defined(NATIVE_BPF) && NATIVE_BPF) || defined(MMR_V7_EMULATE)
    if (mmr_sha_workspace(w, length) != 0)
        return 1;
    mmr_copy_digest(out, w->digest);
    return 0;
#else
    return mmr_sha256_short(w->input, length, out, &w->sha);
#endif
}

/* MMR_HASH_STATUS_V5: propagate internal SHA errors in proof verification. */
static int mmr_hash_leaf_checked(const uint8_t record[32], uint8_t out[32], MmrWorkspace *w)
{
    uint32_t i;
    w->input[0] = 0u;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i)
        w->input[i + 1u] = record[i];
    return mmr_hash_workspace(w, 33u, out);
}

MMR_API void mmr_hash_leaf(const uint8_t record[32], uint8_t out[32], MmrWorkspace *w)
{
    (void)mmr_hash_leaf_checked(record, out, w);
}

static int mmr_hash_pair(uint32_t domain, const uint8_t left[32],
                          const uint8_t right[32], uint8_t out[32],
                          MmrWorkspace *w)
{
    uint32_t i;
    w->input[0] = (uint8_t)domain;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i) {
        w->input[i + 1u] = left[i];
        w->input[i + 33u] = right[i];
    }
    return mmr_hash_workspace(w, 65u, out);
}

MMR_API void mmr_hash_node(const uint8_t left[32], const uint8_t right[32],
                   uint8_t out[32], MmrWorkspace *w)
{
    (void)mmr_hash_pair(1u, left, right, out, w);
}

MMR_API void mmr_hash_bag(const uint8_t left[32], const uint8_t right[32],
                  uint8_t out[32], MmrWorkspace *w)
{
    (void)mmr_hash_pair(2u, left, right, out, w);
}

static int mmr_hash_root_checked(uint32_t leaf_count, const uint8_t bag[32],
                   uint8_t out[32], MmrWorkspace *w)
{
    uint32_t i;
    w->input[0] = 3u;
    w->input[1] = (uint8_t)(leaf_count >> 24);
    w->input[2] = (uint8_t)(leaf_count >> 16);
    w->input[3] = (uint8_t)(leaf_count >> 8);
    w->input[4] = (uint8_t)leaf_count;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i)
        w->input[i + 5u] = bag[i];
    return mmr_hash_workspace(w, 37u, out);
}

MMR_API void mmr_hash_root(uint32_t leaf_count, const uint8_t bag[32],
                   uint8_t out[32], MmrWorkspace *w)
{
    (void)mmr_hash_root_checked(leaf_count, bag, out, w);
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

/* The same fold handles sparse state and dense descending-height proofs.
 * The first slot is chosen by its position, never by digest bytes. */
typedef struct {
    const uint8_t (*peaks)[MMR_DIGEST_BYTES];
    MmrWorkspace *w;
    uint32_t n, bits, dense, failed;
} MmrBagContext;

static long mmr_bag_step(uint32_t i, void *opaque)
{
    MmrBagContext *r = opaque;
    uint32_t index;
    if (i >= r->n || r->n > MMR_HEIGHTS || i >= MMR_HEIGHTS)
        goto invalid;
    if (r->dense != 0u) {
        index = r->n - 1u - i;
    } else {
        uint32_t bits = r->bits;
        if (bits == 0u)
            goto invalid;
        index = mmr_popcount16((bits & (0u - bits)) - 1u);
        r->bits = bits & (bits - 1u);
    }
    if (index >= MMR_HEIGHTS)
        goto invalid;
    index = mmr_index16(index);
    if (i == 0u)
        mmr_copy_digest(r->w->bag, r->peaks[index]);
    else if (mmr_hash_pair(2u, r->peaks[index], r->w->bag,
                           r->w->bag, r->w) != 0)
        goto invalid;
    return 0;
invalid:
    r->failed = 1u;
    return 1;
}

static MmrStatus mmr_root_from_peaks(uint32_t count,
                                const uint8_t peaks[MMR_HEIGHTS][MMR_DIGEST_BYTES],
                                uint32_t bag_order, uint8_t out[32],
                                MmrWorkspace *w)
{
    uint32_t n = mmr_popcount16(count);
    MmrBagContext r = {peaks, w, n, count, bag_order, 0u};
    mmr_zero_digest(w->bag);
    if (n > MMR_HEIGHTS)
        return MMR_INVALID;
    if (mmr_run_loop(n, mmr_bag_step, &r) != (long)n || r.failed != 0u)
        return MMR_INVALID;
    return mmr_hash_root_checked(count, w->bag, out, w) == 0
               ? MMR_OK : MMR_INVALID;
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
    return mmr_root_from_peaks(state->leaf_count, state->peaks, 0u, out, w);
}

typedef struct {
    const MmrProof *proof;
    uint32_t sibling_count, peak_count, failed;
} MmrPaddingContext;

static long mmr_padding_step(uint32_t i, void *opaque)
{
    MmrPaddingContext *r = opaque;
    if (i >= MMR_HEIGHTS)
        goto invalid;
    i = mmr_index16(i);
    if ((i >= r->sibling_count && !mmr_digest_is_zero(r->proof->siblings[i])) ||
        (i >= r->peak_count && !mmr_digest_is_zero(r->proof->peaks[i])))
        goto invalid;
    return 0;
invalid:
    r->failed = 1u;
    return 1;
}

typedef struct {
    const MmrProof *proof;
    MmrWorkspace *w;
    uint32_t local_index, target_height, failed;
} MmrPathContext;

static long mmr_path_step(uint32_t height, void *opaque)
{
    MmrPathContext *r = opaque;
    MmrWorkspace *w = r->w;
    uint32_t i, mask;
    if (height >= r->target_height || height >= MMR_HEIGHTS)
        goto invalid;
    height = mmr_index16(height);
    /* XOR swap selects the left/right digest without a branch per level. */
    mask = 0u - ((r->local_index >> height) & 1u);
    w->input[0] = 1u;
    MMR_UNROLL
    for (i = 0; i < 32u; ++i) {
        uint32_t a = w->current[i], b = r->proof->siblings[height][i];
        uint32_t d = (a ^ b) & mask;
        w->input[i + 1u] = (uint8_t)(a ^ d);
        w->input[i + 33u] = (uint8_t)(b ^ d);
    }
    if (mmr_hash_workspace(w, 65u, w->current) != 0)
        goto invalid;
    return 0;
invalid:
    r->failed = 1u;
    return 1;
}

MMR_API MmrStatus mmr_verify_proof(const MmrProof *proof, const uint8_t record[32],
                           const uint8_t expected_root[32], MmrWorkspace *w)
{
    uint32_t count, index, total_peaks, target_height, target_peak, local_index;
    if (proof == 0 || record == 0 || expected_root == 0 || w == 0)
        return MMR_INVALID;
    count = proof->leaf_count;
    index = proof->leaf_index;
    if (count == 0u || count > MMR_MAX_LEAVES || index >= count)
        return MMR_INVALID;
    target_height = mmr_peak_height(count, index);
    if (target_height >= MMR_HEIGHTS)
        return MMR_INVALID;
    target_height = mmr_index16(target_height);
    total_peaks = mmr_popcount16(count);
    target_peak = mmr_popcount16(count >> (target_height + 1u));
    local_index = index & ((1u << target_height) - 1u);
    if (target_peak >= MMR_HEIGHTS || total_peaks == 0u || total_peaks > MMR_HEIGHTS ||
        target_peak >= total_peaks || proof->peak_index_in_bag != target_peak ||
        proof->sibling_count != target_height || proof->peak_count != total_peaks)
        return MMR_INVALID;
    target_peak = mmr_index16(target_peak);
    MmrPaddingContext padding = {proof, target_height, total_peaks, 0u};
    if (mmr_run_loop(MMR_HEIGHTS, mmr_padding_step, &padding) != (long)MMR_HEIGHTS ||
        padding.failed != 0u)
        return MMR_INVALID;
    if (mmr_hash_leaf_checked(record, w->current, w) != 0)
        return MMR_INVALID;
    MmrPathContext path = {proof, w, local_index, target_height, 0u};
    if (mmr_run_loop(target_height, mmr_path_step, &path) != (long)target_height ||
        path.failed != 0u)
        return MMR_INVALID;
    if (!mmr_digest_equal(w->current, proof->peaks[target_peak]))
        return MMR_INVALID;
    if (mmr_root_from_peaks(count, proof->peaks, 1u, w->digest, w) != MMR_OK)
        return MMR_INVALID;
    return mmr_digest_equal(w->digest, expected_root) ? MMR_OK : MMR_INVALID;
}
