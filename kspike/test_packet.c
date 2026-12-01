#include "kspike.h"
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(KSpikePolicy) == 40, "policy map wire ABI changed");

static unsigned long checks;
static unsigned long failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
    } \
} while (0)

static void put_be16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static void put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void record_for(uint32_t index, uint8_t record[32])
{
    uint32_t j;
    for (j = 0; j < 32; ++j)
        record[j] = (uint8_t)(index * 31u + j);
}

static int fixture(uint32_t count, uint32_t leaf, MmrProof *proof,
                    uint8_t record[32], KSpikePolicy *policy)
{
    MmrState state;
    MmrWorkspace workspace;
    uint8_t nodes[32][32];
    uint8_t current[32];
    uint32_t i, height, base = 0, span = 0, mountain_start = 0;
    uint32_t width, local_index, level;
    if (count == 0 || count > 31 || leaf >= count) return 0;
    memset(proof, 0, sizeof(*proof));
    memset(policy, 0, sizeof(*policy));
    mmr_init(&state);
    for (i = 0; i < count; ++i) {
        record_for(i, current);
        if (mmr_append(&state, current, &workspace) != MMR_OK) return 0;
    }
    proof->leaf_count = count;
    proof->leaf_index = leaf;
    for (i = 0; i < MMR_HEIGHTS; ++i) {
        height = MMR_HEIGHTS - 1u - i;
        if ((count & (1u << height)) == 0) continue;
        memcpy(proof->peaks[proof->peak_count], state.peaks[height], 32);
        if (leaf >= base && leaf - base < (1u << height)) {
            mountain_start = base;
            span = 1u << height;
            proof->peak_index_in_bag = proof->peak_count;
            proof->sibling_count = height;
        }
        base += 1u << height;
        ++proof->peak_count;
    }
    if (span == 0 || span > 32) return 0;
    for (i = 0; i < span; ++i) {
        record_for(mountain_start + i, current);
        mmr_hash_leaf(current, nodes[i], &workspace);
    }
    local_index = leaf - mountain_start;
    for (level = 0, width = span; width > 1; ++level, width /= 2) {
        memcpy(proof->siblings[level], nodes[local_index ^ 1u], 32);
        for (i = 0; i < width / 2; ++i)
            mmr_hash_node(nodes[2u * i], nodes[2u * i + 1u], nodes[i],
                          &workspace);
        local_index /= 2;
    }
    record_for(leaf, record);
    policy->enabled = 1;
    policy->leaf_count = count;
    return mmr_recompute_root(&state, policy->root, &workspace) == MMR_OK;
}

static size_t encode(uint8_t frame[1200], const MmrProof *proof,
                     const uint8_t record[32], unsigned int tags)
{
    uint8_t *p;
    unsigned int i;
    memset(frame, 0, 1200);
    for (i = 0; i < 12; ++i) frame[i] = (uint8_t)(i + 1);
    put_be16(frame + 12, tags == 0 ? KSPIKE_ETHERTYPE : 0x88a8u);
    p = frame + 14;
    for (i = 0; i < tags; ++i) {
        put_be16(p, (uint16_t)(100u + i));
        put_be16(p + 2, i + 1 == tags ? KSPIKE_ETHERTYPE : 0x8100u);
        p += 4;
    }
    memcpy(p, "KSP1", 4);
    p[4] = KSPIKE_WIRE_VERSION;
    put_be32(p + 8, proof->leaf_count);
    put_be32(p + 12, proof->leaf_index);
    p[16] = (uint8_t)proof->peak_index_in_bag;
    p[17] = (uint8_t)proof->sibling_count;
    p[18] = (uint8_t)proof->peak_count;
    memcpy(p + KSPIKE_HEADER_BYTES, record, 32);
    p += KSPIKE_HEADER_BYTES + 32;
    for (i = 0; i < proof->sibling_count; ++i, p += 32)
        memcpy(p, proof->siblings[i], 32);
    for (i = 0; i < proof->peak_count; ++i, p += 32)
        memcpy(p, proof->peaks[i], 32);
    return (size_t)(p - frame);
}

static void valid_and_truncated(void)
{
    MmrProof proof;
    KSpikePolicy policy;
    KSpikeScratch scratch;
    uint8_t frame[1200], record[32];
    uint32_t count, leaf;
    unsigned int tags;
    size_t length, cut, i;
    /* Reuse nonzero scratch across every frame to exercise canonical clearing. */
    memset(&scratch, 0xa5, sizeof(scratch));
    for (count = 1; count <= 31; ++count) {
        for (leaf = 0; leaf < count; ++leaf) {
            CHECK(fixture(count, leaf, &proof, record, &policy));
            for (tags = 0; tags <= KSPIKE_MAX_VLAN_TAGS; ++tags) {
                length = encode(frame, &proof, record, tags);
                CHECK(kspike_decide(frame, frame + length, &policy, &scratch)
                       == KSPIKE_PASS);
                for (cut = 0; cut < length; ++cut)
                    CHECK(kspike_decide(frame, frame + cut, &policy, &scratch)
                           == KSPIKE_DROP);
                CHECK(kspike_decide(frame, frame + length + 1, &policy, &scratch)
                       == KSPIKE_DROP);
                for (i = proof.sibling_count; i < MMR_HEIGHTS; ++i) {
                    uint8_t zero[32] = {0};
                    CHECK(memcmp(scratch.proof.siblings[i], zero, 32) == 0);
                }
                for (i = proof.peak_count; i < MMR_HEIGHTS; ++i) {
                    uint8_t zero[32] = {0};
                    CHECK(memcmp(scratch.proof.peaks[i], zero, 32) == 0);
                }
            }
        }
    }
}

static void forged_and_malformed(void)
{
    MmrProof proof;
    KSpikePolicy policy, altered;
    KSpikeScratch scratch;
    uint8_t frame[1200], saved[1200], record[32];
    size_t length, i;
    const size_t payload = 14;
    const unsigned int bad_header[] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,
                                       14,15,16,17,18,19};
    CHECK(fixture(7, 1, &proof, record, &policy));
    length = encode(frame, &proof, record, 0);
    memcpy(saved, frame, sizeof(saved));
    for (i = 0; i < sizeof(bad_header) / sizeof(bad_header[0]); ++i) {
        frame[payload + bad_header[i]] ^= 0x80;
        CHECK(kspike_decide(frame, frame + length, &policy, &scratch)
               == KSPIKE_DROP);
        memcpy(frame, saved, sizeof(frame));
    }
    /* Every byte of the record and each authenticated proof element matters. */
    for (i = payload + KSPIKE_HEADER_BYTES; i < length; ++i) {
        frame[i] ^= 1;
        CHECK(kspike_decide(frame, frame + length, &policy, &scratch)
               == KSPIKE_DROP);
        frame[i] ^= 1;
    }
    for (i = 0; i < 32; ++i) {
        altered = policy;
        altered.root[i] ^= 1;
        CHECK(kspike_decide(frame, frame + length, &altered, &scratch)
               == KSPIKE_DROP);
    }
    altered = policy;
    altered.leaf_count = 6;
    CHECK(kspike_decide(frame, frame + length, &altered, &scratch) == KSPIKE_DROP);
    altered.leaf_count = 0;
    CHECK(kspike_decide(frame, frame + length, &altered, &scratch) == KSPIKE_DROP);
    altered.leaf_count = MMR_MAX_LEAVES + 1;
    CHECK(kspike_decide(frame, frame + length, &altered, &scratch) == KSPIKE_DROP);
    altered = policy;
    altered.enabled = 0;
    CHECK(kspike_decide(frame, frame + length, &altered, &scratch) == KSPIKE_DROP);
    altered.enabled = 2;
    CHECK(kspike_decide(frame, frame + length, &altered, &scratch) == KSPIKE_DROP);
    CHECK(kspike_decide(frame, frame + length, NULL, &scratch) == KSPIKE_DROP);
    CHECK(kspike_decide(frame, frame + length, &policy, NULL) == KSPIKE_DROP);
    CHECK(kspike_decide(NULL, NULL, &policy, &scratch) == KSPIKE_DROP);
    length = encode(frame, &proof, record, 3);
    CHECK(kspike_decide(frame, frame + length, &policy, &scratch) == KSPIKE_DROP);
}

static void unrelated_frames(void)
{
    uint8_t frame[64] = {0};
    const uint16_t types[] = {0x0800u, 0x0806u, 0x86ddu, 0x88b6u};
    unsigned int i, tags;
    for (i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        put_be16(frame + 12, types[i]);
        CHECK(kspike_decide(frame, frame + 14, NULL, NULL) == KSPIKE_PASS);
        for (tags = 1; tags <= KSPIKE_MAX_VLAN_TAGS; ++tags) {
            put_be16(frame + 12, 0x88a8u);
            put_be16(frame + 16, tags == 1 ? types[i] : 0x8100u);
            if (tags == 2) put_be16(frame + 20, types[i]);
            CHECK(kspike_decide(frame, frame + 14 + tags * 4, NULL, NULL)
                   == KSPIKE_PASS);
        }
    }
}

int main(void)
{
    valid_and_truncated();
    forged_and_malformed();
    unrelated_frames();
    printf("KSpike packet: %lu checks, %lu failures; policy=%zu scratch=%zu\n",
           checks, failures, sizeof(KSpikePolicy), sizeof(KSpikeScratch));
    return failures == 0 ? 0 : 1;
}
