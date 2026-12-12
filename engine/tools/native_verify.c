/* native_verify_receipt.c — NATIVE-RECURSIVE-HOSTING-1 Zero-Heap Verifier
 * Build: gcc -std=c11 -O2 -Wall -Wextra -Werror -pedantic -Wvla \
 *            native_verify_receipt.c native_sha256.c -o native_verify
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Interface to NATIVE's 3,325-byte zero-heap SHA-256 module */
#include "niyah_sha256.h"

enum {
    EXIT_ACCEPT      = 0,
    EXIT_REJECT      = 1,
    EXIT_PARSE_ERROR = 2
};

#define MAX_RECEIPT_BYTES  65536U
#define MAX_CLAIMS         16U
#define MAX_EVIDENCE       32U
#define MAX_REFS_PER_CLAIM 8U
#define MAX_ID_LEN         64U
#define MAX_KIND_LEN       32U
#define MAX_PATH_LEN       256U
#define HEX_SHA256_LEN     64U

typedef enum {
    RES_INVALID = 0,
    RES_PASS,
    RES_FAIL,
    RES_SKIP
} claim_result_t;

typedef struct {
    char           name[MAX_ID_LEN];
    claim_result_t result;
    char           evidence_ids[MAX_REFS_PER_CLAIM][MAX_ID_LEN];
    size_t         evidence_count;
} claim_t;

typedef struct {
    char id[MAX_ID_LEN];
    char kind[MAX_KIND_LEN];
    char path[MAX_PATH_LEN];
    char declared_sha256[HEX_SHA256_LEN + 1U];
    bool file_verified;
} evidence_t;

typedef struct {
    char       protocol[64];
    char       candidate_sha256[HEX_SHA256_LEN + 1U];
    char       candidate_manifest[64];
    claim_t    claims[MAX_CLAIMS];
    size_t     claim_count;
    evidence_t evidence[MAX_EVIDENCE];
    size_t     evidence_count;
    bool       violated;
    bool       rejected;
    char       proof_path[MAX_PATH_LEN];
    char       proof_sha256[HEX_SHA256_LEN + 1U];
} receipt_t;

/* Static working buffers (zero heap) */
static uint8_t   g_raw_buf[MAX_RECEIPT_BYTES];
static char      g_canon_buf[MAX_RECEIPT_BYTES];
static uint8_t   g_io_chunk[4096];
static receipt_t g_rcpt;

static bool is_lower_hex64(const char *s) {
    if (strlen(s) != HEX_SHA256_LEN) return false;
    for (size_t i = 0; i < HEX_SHA256_LEN; i++) {
        char c = s[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

static void digest_to_lower_hex(const uint8_t digest[32], char out[HEX_SHA256_LEN + 1U]) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32U; i++) {
        out[i * 2U]      = hex[(digest[i] >> 4U) & 0x0FU];
        out[i * 2U + 1U] = hex[digest[i] & 0x0FU];
    }
    out[HEX_SHA256_LEN] = '\0';
}

static bool is_safe_relative_path(const char *p) {
    if (p[0] == '\0' || p[0] == '/') return false;
    if (strstr(p, "..") != NULL) return false;
    return true;
}

static bool hash_file_sha256(const char *path, char out_hex[HEX_SHA256_LEN + 1U]) {
    if (!is_safe_relative_path(path)) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    NiyahSha256 ctx;
    niyah_sha256_init(&ctx);

    for (;;) {
        size_t n = fread(g_io_chunk, 1U, sizeof(g_io_chunk), fp);
        if (n > 0U) {
            niyah_sha256_update(&ctx, g_io_chunk, n);
        }
        if (n < sizeof(g_io_chunk)) {
            if (ferror(fp)) {
                fclose(fp);
                return false;
            }
            break;
        }
    }
    fclose(fp);

    uint8_t digest[32];
    niyah_sha256_final(&ctx, digest);
    digest_to_lower_hex(digest, out_hex);
    return true;
}

/* Minimal bounded JSON cursor */
typedef struct {
    const char *src;
    size_t      len;
    size_t      pos;
} jcur_t;

static void j_ws(jcur_t *c) {
    while (c->pos < c->len) {
        char ch = c->src[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') c->pos++;
        else break;
    }
}

static bool j_consume(jcur_t *c, char expected) {
    j_ws(c);
    if (c->pos < c->len && c->src[c->pos] == expected) {
        c->pos++;
        return true;
    }
    return false;
}

static bool j_string(jcur_t *c, char *dst, size_t cap) {
    j_ws(c);
    if (c->pos >= c->len || c->src[c->pos] != '"') return false;
    c->pos++;
    size_t out = 0U;
    while (c->pos < c->len) {
        char ch = c->src[c->pos++];
        if (ch == '"') {
            dst[out] = '\0';
            return true;
        }
        if (ch == '\\') {
            if (c->pos >= c->len) return false;
            ch = c->src[c->pos++];
        }
        if (out + 1U >= cap) return false;
        dst[out++] = ch;
    }
    return false;
}

static bool j_bool(jcur_t *c, bool *val) {
    j_ws(c);
    if (c->pos + 4U <= c->len && memcmp(c->src + c->pos, "true", 4U) == 0) {
        c->pos += 4U;
        *val = true;
        return true;
    }
    if (c->pos + 5U <= c->len && memcmp(c->src + c->pos, "false", 5U) == 0) {
        c->pos += 5U;
        *val = false;
        return true;
    }
    return false;
}

static bool parse_candidate(jcur_t *c, receipt_t *r) {
    if (!j_consume(c, '{')) return false;
    bool has_sha = false, has_man = false;
    while (!j_consume(c, '}')) {
        char key[32];
        if (!j_string(c, key, sizeof(key)) || !j_consume(c, ':')) return false;
        if (strcmp(key, "sha256") == 0) {
            if (!j_string(c, r->candidate_sha256, sizeof(r->candidate_sha256))) return false;
            has_sha = true;
        } else if (strcmp(key, "manifest") == 0) {
            if (!j_string(c, r->candidate_manifest, sizeof(r->candidate_manifest))) return false;
            has_man = true;
        } else {
            return false;
        }
        j_consume(c, ',');
    }
    return has_sha && has_man;
}

static bool parse_claims(jcur_t *c, receipt_t *r) {
    if (!j_consume(c, '[')) return false;
    while (!j_consume(c, ']')) {
        if (r->claim_count >= MAX_CLAIMS) return false;
        claim_t *cl = &r->claims[r->claim_count++];
        memset(cl, 0, sizeof(*cl));
        if (!j_consume(c, '{')) return false;
        while (!j_consume(c, '}')) {
            char key[32];
            if (!j_string(c, key, sizeof(key)) || !j_consume(c, ':')) return false;
            if (strcmp(key, "name") == 0) {
                if (!j_string(c, cl->name, sizeof(cl->name))) return false;
            } else if (strcmp(key, "result") == 0) {
                char res[16];
                if (!j_string(c, res, sizeof(res))) return false;
                if (strcmp(res, "PASS") == 0) cl->result = RES_PASS;
                else if (strcmp(res, "FAIL") == 0) cl->result = RES_FAIL;
                else if (strcmp(res, "SKIP") == 0) cl->result = RES_SKIP;
                else return false;
            } else if (strcmp(key, "evidence") == 0) {
                if (!j_consume(c, '[')) return false;
                while (!j_consume(c, ']')) {
                    if (cl->evidence_count >= MAX_REFS_PER_CLAIM) return false;
                    if (!j_string(c, cl->evidence_ids[cl->evidence_count++], MAX_ID_LEN)) return false;
                    j_consume(c, ',');
                }
            } else {
                return false;
            }
            j_consume(c, ',');
        }
        if (cl->name[0] == '\0' || cl->result == RES_INVALID) return false;
        j_consume(c, ',');
    }
    return true;
}

static bool parse_evidence(jcur_t *c, receipt_t *r) {
    if (!j_consume(c, '[')) return false;
    while (!j_consume(c, ']')) {
        if (r->evidence_count >= MAX_EVIDENCE) return false;
        evidence_t *ev = &r->evidence[r->evidence_count++];
        memset(ev, 0, sizeof(*ev));
        if (!j_consume(c, '{')) return false;
        while (!j_consume(c, '}')) {
            char key[32];
            if (!j_string(c, key, sizeof(key)) || !j_consume(c, ':')) return false;
            if (strcmp(key, "id") == 0) {
                if (!j_string(c, ev->id, sizeof(ev->id))) return false;
            } else if (strcmp(key, "kind") == 0) {
                if (!j_string(c, ev->kind, sizeof(ev->kind))) return false;
            } else if (strcmp(key, "path") == 0) {
                if (!j_string(c, ev->path, sizeof(ev->path))) return false;
            } else if (strcmp(key, "sha256") == 0) {
                if (!j_string(c, ev->declared_sha256, sizeof(ev->declared_sha256))) return false;
            } else {
                return false;
            }
            j_consume(c, ',');
        }
        if (ev->id[0] == '\0' || ev->path[0] == '\0') return false;
        j_consume(c, ',');
    }
    return true;
}

static bool parse_proof(jcur_t *c, receipt_t *r) {
    if (!j_consume(c, '{')) return false;
    bool has_path = false, has_sha = false;
    while (!j_consume(c, '}')) {
        char key[32];
        if (!j_string(c, key, sizeof(key)) || !j_consume(c, ':')) return false;
        if (strcmp(key, "path") == 0) {
            if (!j_string(c, r->proof_path, sizeof(r->proof_path))) return false;
            has_path = true;
        } else if (strcmp(key, "sha256") == 0) {
            if (!j_string(c, r->proof_sha256, sizeof(r->proof_sha256))) return false;
            has_sha = true;
        } else {
            return false;
        }
        j_consume(c, ',');
    }
    return has_path && has_sha;
}

static bool parse_receipt(const char *buf, size_t len, receipt_t *r) {
    memset(r, 0, sizeof(*r));
    jcur_t c = { .src = buf, .len = len, .pos = 0U };
    if (!j_consume(&c, '{')) return false;

    uint32_t seen_mask = 0U;
    while (!j_consume(&c, '}')) {
        char key[32];
        if (!j_string(&c, key, sizeof(key)) || !j_consume(&c, ':')) return false;
        if (strcmp(key, "protocol") == 0) {
            if (!j_string(&c, r->protocol, sizeof(r->protocol))) return false;
            seen_mask |= (1U << 0);
        } else if (strcmp(key, "candidate") == 0) {
            if (!parse_candidate(&c, r)) return false;
            seen_mask |= (1U << 1);
        } else if (strcmp(key, "claims") == 0) {
            if (!parse_claims(&c, r)) return false;
            seen_mask |= (1U << 2);
        } else if (strcmp(key, "evidence") == 0) {
            if (!parse_evidence(&c, r)) return false;
            seen_mask |= (1U << 3);
        } else if (strcmp(key, "violated") == 0) {
            if (!j_bool(&c, &r->violated)) return false;
            seen_mask |= (1U << 4);
        } else if (strcmp(key, "rejected") == 0) {
            if (!j_bool(&c, &r->rejected)) return false;
            seen_mask |= (1U << 5);
        } else if (strcmp(key, "proof") == 0) {
            if (!parse_proof(&c, r)) return false;
            seen_mask |= (1U << 6);
        } else {
            return false;
        }
        j_consume(&c, ',');
    }
    j_ws(&c);
    return (c.pos == c.len) && (seen_mask == 0x7FU);
}

/* Serialize canonical receipt sans "proof" (lexicographical key order) */
static size_t serialize_canonical_sans_proof(const receipt_t *r, char *out, size_t cap) {
    size_t n = 0U;
    int w = snprintf(out + n, cap - n,
        "{\"candidate\":{\"manifest\":\"%s\",\"sha256\":\"%s\"},\"claims\":[",
        r->candidate_manifest, r->candidate_sha256);
    if (w < 0 || (size_t)w >= cap - n) return 0U;
    n += (size_t)w;

    for (size_t i = 0U; i < r->claim_count; i++) {
        const claim_t *cl = &r->claims[i];
        const char *res_str = (cl->result == RES_PASS) ? "PASS" :
                              (cl->result == RES_FAIL) ? "FAIL" : "SKIP";
        w = snprintf(out + n, cap - n, "%s{\"evidence\":[", (i > 0U) ? "," : "");
        if (w < 0 || (size_t)w >= cap - n) return 0U;
        n += (size_t)w;

        for (size_t j = 0U; j < cl->evidence_count; j++) {
            w = snprintf(out + n, cap - n, "%s\"%s\"", (j > 0U) ? "," : "", cl->evidence_ids[j]);
            if (w < 0 || (size_t)w >= cap - n) return 0U;
            n += (size_t)w;
        }
        w = snprintf(out + n, cap - n, "],\"name\":\"%s\",\"result\":\"%s\"}", cl->name, res_str);
        if (w < 0 || (size_t)w >= cap - n) return 0U;
        n += (size_t)w;
    }

    w = snprintf(out + n, cap - n, "],\"evidence\":[");
    if (w < 0 || (size_t)w >= cap - n) return 0U;
    n += (size_t)w;

    for (size_t i = 0U; i < r->evidence_count; i++) {
        const evidence_t *ev = &r->evidence[i];
        w = snprintf(out + n, cap - n,
            "%s{\"id\":\"%s\",\"kind\":\"%s\",\"path\":\"%s\",\"sha256\":\"%s\"}",
            (i > 0U) ? "," : "", ev->id, ev->kind, ev->path, ev->declared_sha256);
        if (w < 0 || (size_t)w >= cap - n) return 0U;
        n += (size_t)w;
    }

    w = snprintf(out + n, cap - n,
        "],\"protocol\":\"%s\",\"rejected\":%s,\"violated\":%s}",
        r->protocol,
        r->rejected ? "true" : "false",
        r->violated ? "true" : "false");
    if (w < 0 || (size_t)w >= cap - n) return 0U;
    n += (size_t)w;

    return n;
}

static bool evaluate_acceptance(receipt_t *r) {
    if (strcmp(r->protocol, "NATIVE-RECURSIVE-HOSTING-1") != 0) return false;
    if (strcmp(r->candidate_manifest, "source-tree-v1") != 0) return false;
    if (!is_lower_hex64(r->candidate_sha256)) return false;
    if (!is_lower_hex64(r->proof_sha256)) return false;

    /* 1. Verify all evidence digests on disk */
    for (size_t i = 0U; i < r->evidence_count; i++) {
        evidence_t *ev = &r->evidence[i];
        if (!is_lower_hex64(ev->declared_sha256)) return false;
        char actual_hex[HEX_SHA256_LEN + 1U];
        if (hash_file_sha256(ev->path, actual_hex) &&
            strcmp(actual_hex, ev->declared_sha256) == 0) {
            ev->file_verified = true;
        }
    }

    /* 2. Enforce CLAIM <= EVIDENCE and mandatory check coverage */
    static const char *const k_required[5] = {
        "source_identity", "c11_compile", "sandbox_exec", "test_result", "receipt_integrity"
    };
    uint32_t req_passed_mask = 0U;
    bool any_violation = false;

    for (size_t i = 0U; i < r->claim_count; i++) {
        const claim_t *cl = &r->claims[i];
        if (cl->result == RES_FAIL) {
            any_violation = true;
            continue;
        }
        if (cl->result == RES_PASS) {
            if (cl->evidence_count == 0U) {
                any_violation = true;
                continue;
            }
            bool has_valid_backing = false;
            for (size_t j = 0U; j < cl->evidence_count; j++) {
                const char *ref_id = cl->evidence_ids[j];
                bool matched = false;
                for (size_t k = 0U; k < r->evidence_count; k++) {
                    if (strcmp(r->evidence[k].id, ref_id) == 0) {
                        matched = true;
                        if (r->evidence[k].file_verified) {
                            has_valid_backing = true;
                        } else {
                            any_violation = true; /* Hash conflict on referenced evidence */
                        }
                        break;
                    }
                }
                if (!matched) {
                    any_violation = true; /* Missing evidence ID */
                }
            }
            if (!has_valid_backing) {
                any_violation = true;
            }
            for (size_t req = 0U; req < 5U; req++) {
                if (strcmp(cl->name, k_required[req]) == 0) {
                    req_passed_mask |= (1U << req);
                }
            }
        }
    }

    if (req_passed_mask != 0x1FU) {
        any_violation = true;
    }

    /* 3. Verify violated/rejected flags agree with verifier verdict */
    if (any_violation || r->violated || r->rejected) {
        return false;
    }

    /* 4. Verify proof.sha256 against canonical receipt without "proof" */
    size_t canon_len = serialize_canonical_sans_proof(r, g_canon_buf, sizeof(g_canon_buf));
    if (canon_len == 0U) return false;

    NiyahSha256 ctx;
    niyah_sha256_init(&ctx);
    niyah_sha256_update(&ctx, (const uint8_t *)g_canon_buf, canon_len);
    uint8_t digest[32];
    niyah_sha256_final(&ctx, digest);

    char expected_proof_hex[HEX_SHA256_LEN + 1U];
    digest_to_lower_hex(digest, expected_proof_hex);
    if (strcmp(expected_proof_hex, r->proof_sha256) != 0) {
        return false;
    }

    return true;
}

static bool append_jsonl_proof(const receipt_t *r) {
    if (!is_safe_relative_path(r->proof_path)) return false;
    FILE *fp = fopen(r->proof_path, "ab");
    if (!fp) return false;

    /* Emit compact single-line canonical JSONL record including proof */
    size_t base_len = strlen(g_canon_buf);
    if (base_len < 2U || g_canon_buf[base_len - 1U] != '}') {
        fclose(fp);
        return false;
    }
    g_canon_buf[base_len - 1U] = '\0';
    int rc = fprintf(fp, "%s,\"proof\":{\"path\":\"%s\",\"sha256\":\"%s\"}}\n",
                     g_canon_buf, r->proof_path, r->proof_sha256);
    fclose(fp);
    return rc > 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return EXIT_PARSE_ERROR;

    FILE *fp = fopen(argv[1], "rb");
    if (!fp) return EXIT_PARSE_ERROR;

    size_t total = fread(g_raw_buf, 1U, sizeof(g_raw_buf), fp);
    bool overflow = (total == sizeof(g_raw_buf)) && (fgetc(fp) != EOF);
    bool io_err = ferror(fp) != 0;
    fclose(fp);

    if (io_err || overflow || total == 0U) return EXIT_PARSE_ERROR;
    if (!parse_receipt((const char *)g_raw_buf, total, &g_rcpt)) return EXIT_PARSE_ERROR;

    if (!evaluate_acceptance(&g_rcpt)) return EXIT_REJECT;
    if (!append_jsonl_proof(&g_rcpt)) return EXIT_PARSE_ERROR;

    return EXIT_ACCEPT;
}
