#include "mmr.h"

#include <stdio.h>
#include <string.h>

#define TEST_LEAVES 130u

static unsigned long checks;
static MmrWorkspace work, reference_work;
static MmrState state, saved;
static MmrProof proofs[TEST_LEAVES], changed;
static uint8_t records[TEST_LEAVES][32];
/* Host-only independent complete-tree representation: heap indices, root=1. */
static uint8_t tree[256][32];
static uint8_t reference_peaks[16][32];

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static void make_record(uint32_t index, uint8_t out[32])
{
    uint32_t i;
    for (i = 0; i < 32u; ++i)
        out[i] = (uint8_t)(index * 37u + i * 13u + 11u);
}

static int matches_hex(const uint8_t bytes[32], const char *hex)
{
    static const char digits[] = "0123456789abcdef";
    uint32_t i;
    for (i = 0; i < 32u; ++i) {
        if (digits[bytes[i] >> 4] != hex[i * 2u] ||
            digits[bytes[i] & 15u] != hex[i * 2u + 1u])
            return 0;
    }
    return hex[64] == '\0';
}

static int test_sha256(void)
{
    static const struct {
        uint32_t length;
        const char *hex;
    } vectors[] = {
        {0u, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {55u,"9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
        {56u,"b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
        {64u,"ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
        {65u,"635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"}
    };
    uint8_t input[66], out[32], before[32], zero[32] = {0};
    uint32_t i;
    memset(input, 'a', sizeof input);
    for (i = 0; i < sizeof vectors / sizeof vectors[0]; ++i) {
        CHECK(mmr_sha256_short(input, vectors[i].length, out, &work.sha) == 0);
        CHECK(matches_hex(out, vectors[i].hex));
    }
    CHECK(mmr_sha256_short((const uint8_t *)"abc", 3u, out, &work.sha) == 0);
    CHECK(matches_hex(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(mmr_sha256_short(0, 0u, out, &work.sha) == 0);
    CHECK(matches_hex(out, vectors[0].hex));
    memcpy(before, out, 32u);
    CHECK(mmr_sha256_short(input, 66u, out, &work.sha) == 1);
    CHECK(memcmp(before, out, 32u) == 0);
    CHECK(mmr_sha256_short(0, 1u, out, &work.sha) == 1);
    CHECK(mmr_sha256_short(input, 1u, 0, &work.sha) == 1);
    CHECK(mmr_sha256_short(input, 1u, out, 0) == 1);
    mmr_hash_leaf(zero, out, &work);
    CHECK(matches_hex(out, "7f9c9e31ac8256ca2f258583df262dbc7d6f68f2a03043d5c99a4ae5a7396ce9"));
    mmr_hash_node(zero, zero, out, &work);
    CHECK(matches_hex(out, "ae0798d0ecaed2b778eddebf18f071a561c53658c05e76cedecc27cafbdbc577"));
    mmr_hash_bag(zero, zero, out, &work);
    CHECK(matches_hex(out, "977c6d24ff2b851777af4dce0615e547112c6c0128a37338b3a1db9d055fff09"));
    mmr_hash_root(0u, zero, out, &work);
    CHECK(matches_hex(out, "314b680980b20c7a10528eb91f9bb2cea90c6a86d92153232624be524ec05e28"));
    return 0;
}

/* Construct complete binary trees independently of the incremental carry
 * algorithm. Partition the prefix by repeatedly taking its largest power
 * of two; derive sibling paths using heap-index xor, not MMR internals. */
static void reference_build(uint32_t count, uint8_t root[32])
{
    uint32_t offset = 0u, peak_count = 0u, remaining = count;
    uint32_t i, peak;
    uint8_t bag[32] = {0};
    memset(proofs, 0, sizeof proofs);
    memset(reference_peaks, 0, sizeof reference_peaks);
    while (remaining != 0u) {
        uint32_t span = 1u, height = 0u, node;
        while (span * 2u <= remaining) {
            span *= 2u;
            ++height;
        }
        for (i = 0; i < span; ++i)
            mmr_hash_leaf(records[offset + i], tree[span + i], &reference_work);
        for (node = span - 1u; node != 0u; --node)
            mmr_hash_node(tree[node * 2u], tree[node * 2u + 1u],
                          tree[node], &reference_work);
        memcpy(reference_peaks[peak_count], tree[1], 32u);
        for (i = 0; i < span; ++i) {
            uint32_t level = 0u;
            MmrProof *p = &proofs[offset + i];
            p->leaf_count = count;
            p->leaf_index = offset + i;
            p->peak_index_in_bag = peak_count;
            p->sibling_count = height;
            node = span + i;
            while (node > 1u) {
                memcpy(p->siblings[level++], tree[node ^ 1u], 32u);
                node /= 2u;
            }
        }
        ++peak_count;
        offset += span;
        remaining -= span;
    }
    for (i = 0; i < count; ++i) {
        proofs[i].peak_count = peak_count;
        memcpy(proofs[i].peaks, reference_peaks, sizeof reference_peaks);
    }
    if (peak_count != 0u) {
        memcpy(bag, reference_peaks[peak_count - 1u], 32u);
        for (peak = peak_count - 1u; peak != 0u; --peak)
            mmr_hash_bag(reference_peaks[peak - 1u], bag, bag, &reference_work);
    }
    mmr_hash_root(count, bag, root, &reference_work);
}

static int test_prefixes_and_proofs(void)
{
    uint8_t actual[32], expected[32], damaged[32], changed_record[32];
    uint32_t count, leaf, level, peak;
    for (leaf = 0; leaf < TEST_LEAVES; ++leaf)
        make_record(leaf, records[leaf]);
    mmr_init(&state);
    reference_build(0u, expected);
    CHECK(mmr_recompute_root(&state, actual, &work) == MMR_OK);
    CHECK(memcmp(actual, expected, 32u) == 0);
    for (count = 1u; count <= TEST_LEAVES; ++count) {
        CHECK(mmr_append(&state, records[count - 1u], &work) == MMR_OK);
        CHECK(state.leaf_count == count);
        reference_build(count, expected);
        CHECK(mmr_recompute_root(&state, actual, &work) == MMR_OK);
        CHECK(memcmp(actual, expected, 32u) == 0);
        for (leaf = 0; leaf < count; ++leaf) {
            const MmrProof *p = &proofs[leaf];
            CHECK(mmr_verify_proof(p, records[leaf], actual, &work) == MMR_OK);
            memcpy(damaged, actual, 32u);
            damaged[(leaf + count) % 32u] ^= 1u;
            CHECK(mmr_verify_proof(p, records[leaf], damaged, &work) == MMR_INVALID);
            memcpy(changed_record, records[leaf], 32u);
            changed_record[leaf % 32u] ^= 1u;
            CHECK(mmr_verify_proof(p, changed_record, actual, &work) == MMR_INVALID);
            changed = *p;
            changed.leaf_index = count;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            if (count > 1u) {
                changed.leaf_index = (leaf + 1u) % count;
                CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            }
            changed = *p;
            changed.leaf_count = count + 1u;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            changed = *p;
            changed.peak_index_in_bag = (p->peak_index_in_bag + 1u) % 16u;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            changed.peak_index_in_bag = UINT32_MAX;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            changed = *p;
            changed.sibling_count = UINT32_MAX;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            changed = *p;
            changed.peak_count = UINT32_MAX;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            changed = *p;
            changed.siblings[p->sibling_count][0] = 1u;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            changed = *p;
            changed.peaks[p->peak_count][31] = 1u;
            CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            for (level = 0; level < p->sibling_count; ++level) {
                changed = *p;
                changed.siblings[level][(leaf + level) % 32u] ^= 1u;
                CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            }
            for (peak = 0; peak < p->peak_count; ++peak) {
                changed = *p;
                changed.peaks[peak][(leaf + peak) % 32u] ^= 1u;
                CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
                changed = *p;
                memset(changed.peaks[peak], 0, 32u);
                CHECK(mmr_verify_proof(&changed, records[leaf], actual, &work) == MMR_INVALID);
            }
        }
    }
    printf("prefixes=130 valid_proofs=8515 altered_leaf/sibling/peak/root/metadata/padding=PASS\n");
    return 0;
}

static int test_zero_peaks(void)
{
    uint8_t leaf0[32], leaf1[32], pair[32], zero[32] = {0};
    uint8_t actual[32], expected[32], bag[32];
    mmr_hash_leaf(records[0], leaf0, &work);
    mmr_hash_leaf(records[1], leaf1, &work);
    mmr_hash_node(leaf0, leaf1, pair, &work);

    /* Rightmost occupied zero must be consumed as a peak before the left
     * peak is folded, not treated as an uninitialized accumulator. */
    mmr_init(&state);
    state.leaf_count = 3u;
    memcpy(state.peaks[1], pair, 32u);
    mmr_hash_bag(pair, zero, bag, &work);
    mmr_hash_root(3u, bag, expected, &work);
    CHECK(mmr_recompute_root(&state, actual, &work) == MMR_OK);
    CHECK(memcmp(actual, expected, 32u) == 0);
    memset(&changed, 0, sizeof changed);
    changed.leaf_count = 3u;
    changed.sibling_count = 1u;
    changed.peak_count = 2u;
    memcpy(changed.siblings[0], leaf1, 32u);
    memcpy(changed.peaks[0], pair, 32u);
    CHECK(mmr_verify_proof(&changed, records[0], actual, &work) == MMR_OK);
    mmr_hash_root(3u, pair, expected, &work);
    CHECK(mmr_verify_proof(&changed, records[0], expected, &work) == MMR_INVALID);

    /* An occupied zero on the left is also hashed, while the target is the
     * rightmost leaf. Target mapping comes from count/index, not hash bytes. */
    mmr_init(&state);
    state.leaf_count = 3u;
    memcpy(state.peaks[0], leaf0, 32u);
    mmr_hash_bag(zero, leaf0, bag, &work);
    mmr_hash_root(3u, bag, expected, &work);
    CHECK(mmr_recompute_root(&state, actual, &work) == MMR_OK);
    CHECK(memcmp(actual, expected, 32u) == 0);
    memset(&changed, 0, sizeof changed);
    changed.leaf_count = 3u;
    changed.leaf_index = 2u;
    changed.peak_index_in_bag = 1u;
    changed.peak_count = 2u;
    memcpy(changed.peaks[1], leaf0, 32u);
    CHECK(mmr_verify_proof(&changed, records[0], actual, &work) == MMR_OK);
    changed.peak_index_in_bag = 0u;
    CHECK(mmr_verify_proof(&changed, records[0], actual, &work) == MMR_INVALID);

    /* Carry treats an occupied zero digest as a left child. */
    mmr_init(&state);
    state.leaf_count = 1u;
    CHECK(mmr_append(&state, records[0], &work) == MMR_OK);
    CHECK(state.leaf_count == 2u);
    mmr_hash_node(zero, leaf0, pair, &work);
    CHECK(memcmp(state.peaks[1], pair, 32u) == 0);
    CHECK(memcmp(state.peaks[0], zero, 32u) == 0);

    /* Every one of the 16 slots can be an occupied zero. */
    mmr_init(&state);
    state.leaf_count = MMR_MAX_LEAVES;
    memcpy(bag, zero, 32u);
    for (uint32_t i = 1u; i < MMR_HEIGHTS; ++i)
        mmr_hash_bag(zero, bag, bag, &work);
    mmr_hash_root(MMR_MAX_LEAVES, bag, expected, &work);
    CHECK(mmr_recompute_root(&state, actual, &work) == MMR_OK);
    CHECK(memcmp(actual, expected, 32u) == 0);
    printf("occupied_zero_peaks=PASS empty_peak_consumption=PASS\n");
    return 0;
}

static int test_invalid_and_capacity(void)
{
    uint8_t record[32], root[32], before[32];
    uint32_t i;
    make_record(0u, record);
    mmr_init(0);
    mmr_init(&state);
    memset(root, 0xa5, 32u);
    memcpy(before, root, 32u);
    state.peaks[15][31] = 1u;
    saved = state;
    CHECK(mmr_append(&state, record, &work) == MMR_INVALID);
    CHECK(memcmp(&state, &saved, sizeof state) == 0);
    CHECK(mmr_recompute_root(&state, root, &work) == MMR_INVALID);
    CHECK(memcmp(root, before, 32u) == 0);
    mmr_init(&state);
    state.leaf_count = MMR_MAX_LEAVES + 1u;
    saved = state;
    CHECK(mmr_append(&state, record, &work) == MMR_INVALID);
    CHECK(memcmp(&state, &saved, sizeof state) == 0);
    CHECK(mmr_recompute_root(&state, root, &work) == MMR_INVALID);
    CHECK(mmr_append(0, record, &work) == MMR_INVALID);
    mmr_init(&state);
    CHECK(mmr_append(&state, 0, &work) == MMR_INVALID);
    CHECK(mmr_append(&state, record, 0) == MMR_INVALID);
    CHECK(mmr_recompute_root(0, root, &work) == MMR_INVALID);
    CHECK(mmr_recompute_root(&state, 0, &work) == MMR_INVALID);
    CHECK(mmr_recompute_root(&state, root, 0) == MMR_INVALID);
    memset(&changed, 0, sizeof changed);
    CHECK(mmr_verify_proof(&changed, record, root, &work) == MMR_INVALID);
    CHECK(mmr_verify_proof(0, record, root, &work) == MMR_INVALID);
    CHECK(mmr_verify_proof(&changed, 0, root, &work) == MMR_INVALID);
    CHECK(mmr_verify_proof(&changed, record, 0, &work) == MMR_INVALID);
    CHECK(mmr_verify_proof(&changed, record, root, 0) == MMR_INVALID);
    changed.leaf_count = MMR_MAX_LEAVES + 1u;
    CHECK(mmr_verify_proof(&changed, record, root, &work) == MMR_INVALID);

    for (i = 0; i < MMR_MAX_LEAVES; ++i) {
        make_record(i, record);
        CHECK(mmr_append(&state, record, &work) == MMR_OK);
    }
    CHECK(state.leaf_count == MMR_MAX_LEAVES);
    saved = state;
    CHECK(mmr_append(&state, record, &work) == MMR_FULL);
    CHECK(memcmp(&state, &saved, sizeof state) == 0);
    CHECK(mmr_recompute_root(&state, root, &work) == MMR_OK);
    memset(&changed, 0, sizeof changed);
    changed.leaf_count = MMR_MAX_LEAVES;
    changed.leaf_index = MMR_MAX_LEAVES - 1u;
    changed.peak_index_in_bag = MMR_HEIGHTS - 1u;
    changed.peak_count = MMR_HEIGHTS;
    for (i = 0; i < MMR_HEIGHTS; ++i)
        memcpy(changed.peaks[i], state.peaks[MMR_HEIGHTS - 1u - i], 32u);
    CHECK(mmr_verify_proof(&changed, record, root, &work) == MMR_OK);
    changed.peaks[15][0] ^= 1u;
    CHECK(mmr_verify_proof(&changed, record, root, &work) == MMR_INVALID);
    printf("capacity=65535 append_overflow_atomicity=PASS maximum_peak_mapping=PASS\n");
    return 0;
}

int main(void)
{
    if (test_sha256() || test_prefixes_and_proofs() || test_zero_peaks() ||
        test_invalid_and_capacity())
        return 1;
    printf("mmr: %lu checks PASS; state=%zu proof=%zu workspace=%zu bytes\n",
           checks, sizeof(MmrState), sizeof(MmrProof), sizeof(MmrWorkspace));
    return 0;
}
