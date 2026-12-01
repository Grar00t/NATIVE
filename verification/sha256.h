#ifndef NATIVE_VERIFICATION_SHA256_H
#define NATIVE_VERIFICATION_SHA256_H

#include <stdint.h>

/* The BPF build includes the core in one translation unit. Internal linkage
 * retains call-site pointer bounds and removes unused host-library APIs. */
#if defined(NATIVE_BPF) && NATIVE_BPF
#define MMR_API static inline
#define MMR_TINY_INLINE static inline __attribute__((always_inline))
#else
#define MMR_API
#define MMR_TINY_INLINE static
#endif

/* Fixed workspace for messages of at most 65 bytes: the largest MMR hash
 * input is one domain byte and two 32-byte digests. No streaming state or
 * allocation is required. The workspace must not overlap input or output. */
typedef struct {
    uint32_t state[8];
    uint32_t schedule[16];
    uint8_t block[64];
} MmrSha256Workspace;

/* Returns 0 on success, 1 for null arguments or length > 65. A null input
 * is permitted only for an empty message. Invalid calls leave out intact. */
MMR_API int mmr_sha256_short(const uint8_t *input, uint32_t length,
                     uint8_t out[32], MmrSha256Workspace *workspace);

#endif
