#include "mmr.h"
#include "../kspike/kspike.h"

static MmrState state;
static MmrProof proof;
static MmrWorkspace workspace;
static uint8_t record[32];
static uint8_t root[32];
static uint8_t frame[98];
static KSpikePolicy policy;
static KSpikeScratch scratch;

/* An x86-64 executable linked without a C runtime exercises both the public
 * core and the exact packet parser. Only start_x86_64.S calls the OS to exit. */
int verification_probe(void)
{
    uint32_t i;
    mmr_init(&state);
    record[0] = 0x42;
    if (mmr_append(&state, record, &workspace) != MMR_OK ||
        mmr_recompute_root(&state, root, &workspace) != MMR_OK)
        return 1;
    proof.leaf_count = 1;
    proof.peak_count = 1;
    for (i = 0; i < 32u; ++i) proof.peaks[0][i] = state.peaks[0][i];
    if (mmr_verify_proof(&proof, record, root, &workspace) != MMR_OK)
        return 2;
    proof.peak_index_in_bag = 1;
    if (mmr_verify_proof(&proof, record, root, &workspace) != MMR_INVALID)
        return 3;
    frame[12] = 0x88; frame[13] = 0xb5;
    frame[14] = 'K'; frame[15] = 'S'; frame[16] = 'P'; frame[17] = '1';
    frame[18] = 1; frame[25] = 1; frame[32] = 1;
    policy.enabled = 1; policy.leaf_count = 1;
    for (i = 0; i < 32u; ++i) {
        frame[34u + i] = record[i];
        frame[66u + i] = state.peaks[0][i];
        policy.root[i] = root[i];
    }
    if (kspike_decide(frame, frame + sizeof frame, &policy, &scratch) != KSPIKE_PASS)
        return 4;
    frame[34] ^= 1u;
    if (kspike_decide(frame, frame + sizeof frame, &policy, &scratch) != KSPIKE_DROP)
        return 5;
    return 0;
}
