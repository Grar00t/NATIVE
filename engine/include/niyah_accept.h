#ifndef NIYAH_ACCEPT_H
#define NIYAH_ACCEPT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define NIYAH_MAX_WINDOW_BYTES 65536U  /* 64 KiB static ceiling */
#define NIYAH_SHA256_HEX_LEN   65U     /* 64 chars + NUL */

typedef enum {
    NIYAH_GATE_PASS        = 0,
    NIYAH_GATE_ERR_LEX     = 10,
    NIYAH_GATE_ERR_COMPILE = 20,
    NIYAH_GATE_ERR_HEAP    = 30,
    NIYAH_GATE_ERR_SANDBOX = 40,
    NIYAH_GATE_ERR_PROOF   = 50
} niyah_gate_status_t;

typedef struct {
    uint8_t  arena[NIYAH_MAX_WINDOW_BYTES];
    size_t   arena_used;
    uint32_t tests_passed;
    uint32_t tests_total;
    bool     violated;
    bool     rejected;
    char     proof_sha256[NIYAH_SHA256_HEX_LEN];
} niyah_accept_ctx_t;

/* Pure, zero-heap verification entry point implemented by each candidate */
niyah_gate_status_t niyah_verify_candidate(niyah_accept_ctx_t *ctx);

#endif /* NIYAH_ACCEPT_H */
