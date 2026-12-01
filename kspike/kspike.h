#ifndef NATIVE_KSPIKE_H
#define NATIVE_KSPIKE_H

#include <stddef.h>
#include <stdint.h>
#include "../verification/mmr.h"

#define KSPIKE_ETHERTYPE 0x88b5u
#define KSPIKE_WIRE_VERSION 1u
#define KSPIKE_HEADER_BYTES 20u
#define KSPIKE_RECORD_BYTES 32u
#define KSPIKE_MAX_VLAN_TAGS 2u
#define KSPIKE_DROP 1
#define KSPIKE_PASS 2

#if defined(NATIVE_BPF) && NATIVE_BPF
#define KSPIKE_API static inline __attribute__((always_inline))
#else
#define KSPIKE_API
#endif

/* Independent, trusted input. A zero-initialized map rejects KSP1 frames. */
typedef struct {
    uint32_t enabled;
    uint32_t leaf_count;
    uint8_t root[MMR_DIGEST_BYTES];
} KSpikePolicy;

/* One fixed-capacity value per CPU; never allocated while handling a frame. */
typedef struct {
    MmrProof proof;
    MmrWorkspace workspace;
    uint8_t record[KSPIKE_RECORD_BYTES];
} KSpikeScratch;

/*
 * Ethernet + up to two 802.1Q/802.1ad tags + EtherType 0x88b5:
 *   0..3 KSP1; 4 version=1; 5..7 zero; 8..11 BE32 leaf_count;
 *   12..15 BE32 leaf_index; 16 peak_index_in_bag; 17 sibling_count;
 *   18 peak_count (including target); 19 zero; 20..51 record[32];
 *   sibling_count hashes[32], then peak_count hashes[32].
 * Length is exact: no trailing bytes or unspecified Ethernet padding.
 * Unused fixed-array entries are reconstructed as zero by this parser.
 * Only this experimental Ethernet protocol is intercepted.
 */
KSPIKE_API int kspike_decide(const uint8_t *frame, const uint8_t *frame_end,
                  const KSpikePolicy *policy, KSpikeScratch *scratch);

#endif
