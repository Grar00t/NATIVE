#include "kspike.h"

#if defined(__clang__)
#define KSPIKE_UNROLL _Pragma("clang loop unroll(full)")
#else
#define KSPIKE_UNROLL
#endif

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void copy_digest(uint8_t out[32], const uint8_t in[32])
{
    unsigned int i;
    KSPIKE_UNROLL
    for (i = 0; i < 32; ++i) out[i] = in[i];
}

static void zero_digest(uint8_t out[32])
{
    unsigned int i;
    KSPIKE_UNROLL
    for (i = 0; i < 32; ++i) out[i] = 0;
}

KSPIKE_API int kspike_decide(const uint8_t *frame, const uint8_t *frame_end,
                  const KSpikePolicy *policy, KSpikeScratch *scratch)
{
    const uint8_t *p;
    uint16_t ether_type;
    uint32_t leaf_count;
    uint32_t sibling_count;
    uint32_t peak_count;
    size_t bytes;
    unsigned int i;

    if (frame == NULL || frame_end == NULL || frame_end < frame)
        return KSPIKE_DROP;
    bytes = (size_t)(frame_end - frame);
    if (bytes < 14 || frame + 14 > frame_end) return KSPIKE_DROP;
    ether_type = read_be16(frame + 12);
    p = frame + 14;
    KSPIKE_UNROLL
    for (i = 0; i < KSPIKE_MAX_VLAN_TAGS; ++i) {
        if (ether_type != 0x8100u && ether_type != 0x88a8u) break;
        if ((size_t)(frame_end - p) < 4 || p + 4 > frame_end)
            return KSPIKE_DROP;
        ether_type = read_be16(p + 2);
        p += 4;
    }
    if (ether_type == 0x8100u || ether_type == 0x88a8u)
        return KSPIKE_DROP;
    if (ether_type != KSPIKE_ETHERTYPE) return KSPIKE_PASS;
    if (policy == NULL || scratch == NULL || policy->enabled != 1 ||
        policy->leaf_count == 0 || policy->leaf_count > MMR_MAX_LEAVES)
        return KSPIKE_DROP;
    if ((size_t)(frame_end - p) < KSPIKE_HEADER_BYTES + 32u ||
        p + KSPIKE_HEADER_BYTES + 32u > frame_end)
        return KSPIKE_DROP;
    if (p[0] != 'K' || p[1] != 'S' || p[2] != 'P' || p[3] != '1' ||
        p[4] != KSPIKE_WIRE_VERSION || p[5] != 0 || p[6] != 0 ||
        p[7] != 0 || p[19] != 0)
        return KSPIKE_DROP;
    leaf_count = read_be32(p + 8);
    sibling_count = p[17];
    peak_count = p[18];
    if (leaf_count != policy->leaf_count || sibling_count >= MMR_HEIGHTS ||
        peak_count == 0 || peak_count > MMR_HEIGHTS || p[16] >= peak_count)
        return KSPIKE_DROP;
    if ((size_t)(frame_end - p) != KSPIKE_HEADER_BYTES + 32u +
        32u * (sibling_count + peak_count))
        return KSPIKE_DROP;
    scratch->proof.leaf_count = leaf_count;
    scratch->proof.leaf_index = read_be32(p + 12);
    scratch->proof.peak_index_in_bag = p[16];
    scratch->proof.sibling_count = sibling_count;
    scratch->proof.peak_count = peak_count;
    copy_digest(scratch->record, p + KSPIKE_HEADER_BYTES);
    p += KSPIKE_HEADER_BYTES + 32u;

    /* Fixed loop limits preserve the canonical zero padding required by MMR. */
    for (i = 0; i < MMR_HEIGHTS; ++i) {
        if (i < sibling_count) {
            if ((size_t)(frame_end - p) < 32 || p + 32 > frame_end)
                return KSPIKE_DROP;
            copy_digest(scratch->proof.siblings[i], p);
            p += 32;
        } else {
            zero_digest(scratch->proof.siblings[i]);
        }
    }
    for (i = 0; i < MMR_HEIGHTS; ++i) {
        if (i < peak_count) {
            if ((size_t)(frame_end - p) < 32 || p + 32 > frame_end)
                return KSPIKE_DROP;
            copy_digest(scratch->proof.peaks[i], p);
            p += 32;
        } else {
            zero_digest(scratch->proof.peaks[i]);
        }
    }
    if (p != frame_end) return KSPIKE_DROP;
    return mmr_verify_proof(&scratch->proof, scratch->record, policy->root,
                            &scratch->workspace) == MMR_OK
               ? KSPIKE_PASS : KSPIKE_DROP;
}
