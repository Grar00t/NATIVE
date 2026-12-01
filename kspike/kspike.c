/* Covered by the repository LICENSE. */
#include <linux/bpf.h>
#include "kspike.h"

#define SEC(name) __attribute__((section(name), used))
#define MAP_UINT(name, value) int (*name)[value]
#define MAP_TYPE(name, value) value *name

/* No libbpf headers or runtime are linked into the packet-processing code. */
static void *(*const map_lookup)(void *map, const void *key) =
    (void *(*)(void *, const void *))BPF_FUNC_map_lookup_elem;

struct {
    MAP_UINT(type, BPF_MAP_TYPE_ARRAY);
    MAP_UINT(max_entries, 1);
    MAP_UINT(map_flags, BPF_F_RDONLY_PROG);
    MAP_TYPE(key, uint32_t);
    MAP_TYPE(value, KSpikePolicy);
} kspike_policy SEC(".maps");

struct {
    MAP_UINT(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    MAP_UINT(max_entries, 1);
    MAP_TYPE(key, uint32_t);
    MAP_TYPE(value, KSpikeScratch);
} kspike_scratch SEC(".maps");

/* Compile exactly the same allocation-free functions used by host tests. */
#include "../verification/sha256.c"
#include "../verification/mmr.c"
#include "packet.c"

SEC("xdp")
int kspike_xdp(struct xdp_md *ctx)
{
    const uint8_t *frame = (const uint8_t *)(unsigned long)ctx->data;
    const uint8_t *end = (const uint8_t *)(unsigned long)ctx->data_end;
    const uint32_t key = 0;
    const KSpikePolicy *policy = map_lookup(&kspike_policy, &key);
    KSpikeScratch *scratch = map_lookup(&kspike_scratch, &key);
    return kspike_decide(frame, end, policy, scratch);
}

char kspike_license[] SEC("license") = "Proprietary";
