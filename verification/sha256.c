#include "sha256.h"
#if defined(NATIVE_BPF) && NATIVE_BPF
#define MMR_SHA_UNROLL _Pragma("clang loop unroll(full)")
#define MMR_SHA_COPY(dst, src, i) (((volatile uint8_t *)(dst))[i] = ((const volatile uint8_t *)(src))[i])
#else
#define MMR_SHA_UNROLL
#define MMR_SHA_COPY(dst, src, i) ((dst)[i] = (src)[i])
#endif

/* SHA-256 compression with the FIPS 180-4 constants and a 16-word circular
 * message schedule. All persistent temporary storage belongs to the caller. */
static const uint32_t mmr_sha256_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,
    0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,
    0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,
    0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,
    0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,
    0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,
    0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,
    0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,
    0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

MMR_TINY_INLINE uint32_t mmr_sha_rotr(uint32_t value, uint32_t shift)
{
    return (value >> shift) | (value << (32u - shift));
}

MMR_TINY_INLINE uint32_t mmr_sha_load_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* MMR_SHA_BPF_LOOP_V5: one bounded callback per SHA round. */
#if defined(NATIVE_BPF) && NATIVE_BPF
#include <linux/bpf.h>
static long (*const mmr_bpf_loop)(uint32_t, long (*)(uint32_t, void *),
                                  void *, uint64_t) =
    (long (*)(uint32_t, long (*)(uint32_t, void *), void *, uint64_t))BPF_FUNC_loop;
#endif

typedef struct {
    MmrSha256Workspace *w;
    uint32_t a, b, c, d, e, f, g, h;
} MmrShaRoundContext;

static long mmr_sha_round(uint32_t i, void *opaque)
{
    MmrShaRoundContext *r = opaque;
    MmrSha256Workspace *w = r->w;
    uint32_t a = r->a, b = r->b, c = r->c, d = r->d;
    uint32_t e = r->e, f = r->f, g = r->g, h = r->h;
    uint32_t word, sum0, sum1, choose, majority, t1, t2;
    if (i >= 64u)
        return 1;
#if defined(NATIVE_BPF) && NATIVE_BPF
    __asm__ __volatile__("" : "+r"(i));
    i &= 63u;
#endif
    if (i >= 16u) {
        uint32_t x = w->schedule[(i + 1u) & 15u];
        uint32_t y = w->schedule[(i + 14u) & 15u];
        uint32_t s0 = mmr_sha_rotr(x, 7u) ^ mmr_sha_rotr(x, 18u) ^ (x >> 3);
        uint32_t s1 = mmr_sha_rotr(y, 17u) ^ mmr_sha_rotr(y, 19u) ^ (y >> 10);
        w->schedule[i & 15u] += s0 + w->schedule[(i + 9u) & 15u] + s1;
    }
    word = w->schedule[i & 15u];
    sum1 = mmr_sha_rotr(e, 6u) ^ mmr_sha_rotr(e, 11u) ^ mmr_sha_rotr(e, 25u);
    choose = (e & f) ^ (~e & g);
    t1 = h + sum1 + choose + mmr_sha256_k[i] + word;
    sum0 = mmr_sha_rotr(a, 2u) ^ mmr_sha_rotr(a, 13u) ^ mmr_sha_rotr(a, 22u);
    majority = (a & b) ^ (a & c) ^ (b & c);
    t2 = sum0 + majority;
    r->h = g; r->g = f; r->f = e; r->e = d + t1;
    r->d = c; r->c = b; r->b = a; r->a = t1 + t2;
    return 0;
}

/* MMR_GLOBAL_COMPRESS_V7: independently verified, typed 160-byte argument. */
#if defined(NATIVE_BPF) && NATIVE_BPF
__attribute__((noinline))
#else
static
#endif
int mmr_sha_compress(MmrSha256Workspace *w)
{
    if (w == 0)
        return 1;
    MmrShaRoundContext r = {w, w->state[0], w->state[1], w->state[2],
                             w->state[3], w->state[4], w->state[5],
                             w->state[6], w->state[7]};
    uint32_t i;
    MMR_SHA_UNROLL
    for (i = 0; i < 16u; ++i)
        w->schedule[i] = mmr_sha_load_be32(w->block + 4u * i);
#if defined(NATIVE_BPF) && NATIVE_BPF
    if (mmr_bpf_loop(64u, mmr_sha_round, &r, 0u) != 64)
        return 1;
#else
    for (i = 0; i < 64u; ++i)
        if (mmr_sha_round(i, &r) != 0)
            return 1;
#endif
    w->state[0] += r.a; w->state[1] += r.b;
    w->state[2] += r.c; w->state[3] += r.d;
    w->state[4] += r.e; w->state[5] += r.f;
    w->state[6] += r.g; w->state[7] += r.h;
    return 0;
}

MMR_API int mmr_sha256_short(const uint8_t *input, uint32_t length,
                     uint8_t out[32], MmrSha256Workspace *workspace)
{
    uint32_t blocks, block_index, i;
    if (workspace == 0 || out == 0 || length > 65u ||
        (length != 0u && input == 0))
        return 1;
    workspace->state[0] = 0x6a09e667u;
    workspace->state[1] = 0xbb67ae85u;
    workspace->state[2] = 0x3c6ef372u;
    workspace->state[3] = 0xa54ff53au;
    workspace->state[4] = 0x510e527fu;
    workspace->state[5] = 0x9b05688cu;
    workspace->state[6] = 0x1f83d9abu;
    workspace->state[7] = 0x5be0cd19u;
    /* MMR_FIXED_PADDING_V6: exact domain lengths, generic fallback retained. */
    if (length == 65u) {
        MMR_SHA_UNROLL
        for (i = 0; i < 64u; ++i)
            MMR_SHA_COPY(workspace->block, input, i);
        if (mmr_sha_compress(workspace) != 0)
            return 1;
        MMR_SHA_UNROLL
        for (i = 0; i < 64u; ++i)
            workspace->block[i] = 0u;
        workspace->block[0] = input[64];
        workspace->block[1] = 0x80u;
        workspace->block[62] = 2u;
        workspace->block[63] = 8u;
        if (mmr_sha_compress(workspace) != 0)
            return 1;
    } else if (length == 33u || length == 37u) {
        MMR_SHA_UNROLL
        for (i = 0; i < 64u; ++i)
            workspace->block[i] = 0u;
        if (length == 33u) {
            MMR_SHA_UNROLL
            for (i = 0; i < 33u; ++i)
                MMR_SHA_COPY(workspace->block, input, i);
            workspace->block[33] = 0x80u;
            workspace->block[62] = 1u;
            workspace->block[63] = 8u;
        } else {
            MMR_SHA_UNROLL
            for (i = 0; i < 37u; ++i)
                MMR_SHA_COPY(workspace->block, input, i);
            workspace->block[37] = 0x80u;
            workspace->block[62] = 1u;
            workspace->block[63] = 40u;
        }
        if (mmr_sha_compress(workspace) != 0)
            return 1;
    } else {
        blocks = length < 56u ? 1u : 2u;
        for (block_index = 0; block_index < 2u; ++block_index) {
            if (block_index >= blocks)
                break;
            for (i = 0; i < 64u; ++i) {
                uint32_t position = block_index * 64u + i;
                workspace->block[i] = position < length ? input[position] :
                                      (position == length ? 0x80u : 0u);
            }
            if (block_index + 1u == blocks) {
                /* length <= 65, so only the last two bit-length bytes can differ
                 * from zero. The first six are already zero padding. */
                workspace->block[62] = (uint8_t)((length * 8u) >> 8);
                workspace->block[63] = (uint8_t)(length * 8u);
            }
            if (mmr_sha_compress(workspace) != 0)
                return 1;
        }
    }
    for (i = 0; i < 8u; ++i) {
        uint32_t value = workspace->state[i];
        out[i * 4u] = (uint8_t)(value >> 24);
        out[i * 4u + 1u] = (uint8_t)(value >> 16);
        out[i * 4u + 2u] = (uint8_t)(value >> 8);
        out[i * 4u + 3u] = (uint8_t)value;
    }
    return 0;
}
