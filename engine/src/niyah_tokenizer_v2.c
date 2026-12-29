/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 Sulaiman Alshammari */
/* Tokenizer v2: chunking rules, streaming chunk counting, weighted
 * incremental BPE training, and (multi-threaded) encoding.
 * The rules are specified in docs/TOKENIZER_V2.md; keep the two in step. */
#if defined(__unix__) || defined(__APPLE__)
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#endif

#include "niyah_tokenizer_internal.h"

#include <stdlib.h>
#include <string.h>

/* POSIX threads where available (ThreadSanitizer understands them; it does
 * not understand C11 thrd_create on current glibc), C11 threads otherwise. */
#if defined(__unix__) || defined(__APPLE__)
#include <pthread.h>
#define NIYAH_V2_HAVE_THREADS 1
#define NIYAH_V2_PTHREADS 1
#elif !defined(__STDC_NO_THREADS__)
#include <threads.h>
#define NIYAH_V2_HAVE_THREADS 1
#define NIYAH_V2_PTHREADS 0
#else
#define NIYAH_V2_HAVE_THREADS 0
#define NIYAH_V2_PTHREADS 0
#endif

/* ------------------------------------------------------------------ */
/* UTF-8 and character classes                                         */
/* ------------------------------------------------------------------ */

#define NIYAH_CP_INVALID UINT32_C(0xFFFFFFFF)

enum {
    NIYAH_CLS_LETTER = 0,
    NIYAH_CLS_DIGIT = 1,
    NIYAH_CLS_SPACE = 2,
    NIYAH_CLS_NEWLINE = 3,
    NIYAH_CLS_PUNCT = 4,
    NIYAH_CLS_SINGLE = 5
};

/* Decodes one character at s[0..n). Returns its length in bytes (1..4),
 * setting *cp, or 0 when the bytes are a valid but incomplete prefix and
 * more input may follow (final == 0). Anything malformed is one invalid
 * byte (*cp = NIYAH_CP_INVALID). Overlong forms, surrogates and values above
 * U+10FFFF are malformed. */
static size_t niyah_utf8_decode(const uint8_t *s, size_t n, int final, uint32_t *cp)
{
    const uint8_t b0 = s[0];
    size_t need;
    uint32_t value;
    uint8_t lo = 0x80U;
    uint8_t hi = 0xBFU;
    size_t i;

    if (b0 < 0x80U) {
        *cp = b0;
        return 1U;
    }
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
        need = 2U;
        value = b0 & 0x1FU;
    } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
        need = 3U;
        value = b0 & 0x0FU;
        if (b0 == 0xE0U) lo = 0xA0U;
        if (b0 == 0xEDU) hi = 0x9FU;
    } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
        need = 4U;
        value = b0 & 0x07U;
        if (b0 == 0xF0U) lo = 0x90U;
        if (b0 == 0xF4U) hi = 0x8FU;
    } else {
        *cp = NIYAH_CP_INVALID;
        return 1U;
    }
    for (i = 1U; i < need; ++i) {
        uint8_t b;
        if (i >= n) {
            if (final) {
                *cp = NIYAH_CP_INVALID;
                return 1U;
            }
            return 0U;
        }
        b = s[i];
        if (i == 1U ? (b < lo || b > hi) : (b < 0x80U || b > 0xBFU)) {
            *cp = NIYAH_CP_INVALID;
            return 1U;
        }
        value = (value << 6U) | (uint32_t)(b & 0x3FU);
    }
    *cp = value;
    return need;
}

static int niyah_cp_class(uint32_t cp)
{
    if (cp == NIYAH_CP_INVALID) return NIYAH_CLS_SINGLE;
    if (cp < 0x80U) {
        if (cp == '\n' || cp == '\r') return NIYAH_CLS_NEWLINE;
        if (cp == ' ' || cp == '\t' || cp == 0x0BU || cp == 0x0CU) return NIYAH_CLS_SPACE;
        if (cp >= '0' && cp <= '9') return NIYAH_CLS_DIGIT;
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || cp == '_') return NIYAH_CLS_LETTER;
        if (cp >= 0x21U && cp <= 0x7EU) return NIYAH_CLS_PUNCT;
        return NIYAH_CLS_SINGLE; /* C0 controls, DEL */
    }
    if (cp <= 0x9FU) return NIYAH_CLS_SINGLE; /* C1 controls */
    if (cp == 0xA0U) return NIYAH_CLS_SPACE;
    if (cp <= 0xBFU || cp == 0xD7U || cp == 0xF7U) return NIYAH_CLS_PUNCT;
    if ((cp >= 0x0660U && cp <= 0x0669U) || (cp >= 0x06F0U && cp <= 0x06F9U)) return NIYAH_CLS_DIGIT;
    if (cp == 0x060CU || cp == 0x060DU || cp == 0x061BU || cp == 0x061EU || cp == 0x061FU ||
        (cp >= 0x066AU && cp <= 0x066DU) || cp == 0x06D4U) return NIYAH_CLS_PUNCT;
    if (cp >= 0x2000U && cp <= 0x206FU) {
        if (cp <= 0x200BU || cp == 0x205FU) return NIYAH_CLS_SPACE;
        if (cp == 0x200CU || cp == 0x200DU) return NIYAH_CLS_LETTER; /* joiners */
        if (cp == 0x2028U || cp == 0x2029U) return NIYAH_CLS_NEWLINE;
        if (cp == 0x200EU || cp == 0x200FU || (cp >= 0x202AU && cp <= 0x202EU) ||
            (cp >= 0x2060U && cp <= 0x206FU)) return NIYAH_CLS_SINGLE; /* bidi and invisible controls */
        return NIYAH_CLS_PUNCT;
    }
    if (cp == 0x3000U) return NIYAH_CLS_SPACE;
    if (cp >= 0x3001U && cp <= 0x3003U) return NIYAH_CLS_PUNCT;
    if (cp == 0xFEFFU) return NIYAH_CLS_SINGLE;
    if (cp >= 0xFF10U && cp <= 0xFF19U) return NIYAH_CLS_DIGIT;
    if ((cp >= 0xFF01U && cp <= 0xFF0FU) || (cp >= 0xFF1AU && cp <= 0xFF20U) ||
        (cp >= 0xFF3BU && cp <= 0xFF40U) || (cp >= 0xFF5BU && cp <= 0xFF65U)) return NIYAH_CLS_PUNCT;
    return NIYAH_CLS_LETTER; /* every other letter, mark and symbol of any script */
}

/* Extends a run of `cls` characters starting at s[start]. Stops at a
 * character of another class, at `max_chars` characters, or before the run
 * would exceed `max_bytes`. Returns 1 with *end set, or 0 when the end of
 * s was reached without knowing whether the run continues (final == 0). */
static int niyah_run(const uint8_t *s, size_t n, size_t start, int cls,
                     size_t max_bytes, size_t max_chars, int final, size_t *end)
{
    size_t p = start;
    size_t chars = 0U;
    for (;;) {
        uint32_t cp;
        size_t len;
        if (chars == max_chars) break;
        if (p >= n) {
            if (final) break;
            return 0;
        }
        len = niyah_utf8_decode(s + p, n - p, final, &cp);
        if (len == 0U) return 0;
        if (niyah_cp_class(cp) != cls || p + len - start > max_bytes) break;
        p += len;
        chars += 1U;
    }
    *end = p;
    return 1;
}

/* Length of the chunk at s[0..n) (n >= 1), or 0 when more input is needed. */
static size_t niyah_chunk_len(const uint8_t *s, size_t n, uint32_t flags, int final)
{
    const size_t cap = NIYAH_TOKENIZER_V2_MAX_CHUNK;
    uint32_t cp;
    size_t len = niyah_utf8_decode(s, n, final, &cp);
    size_t end;
    int cls;

    if (len == 0U) return 0U;
    cls = niyah_cp_class(cp);
    switch (cls) {
    case NIYAH_CLS_SINGLE:
        return len;
    case NIYAH_CLS_DIGIT:
        return niyah_run(s, n, 0U, cls, cap, 3U, final, &end) ? end : 0U;
    case NIYAH_CLS_SPACE:
        if ((flags & NIYAH_TOKENIZER_V2_SPACE_PREFIX) != 0U && s[0] == ' ') {
            uint32_t next;
            size_t next_len;
            if (n < 2U) return final ? 1U : 0U;
            next_len = niyah_utf8_decode(s + 1U, n - 1U, final, &next);
            if (next_len == 0U) return 0U;
            if (niyah_cp_class(next) == NIYAH_CLS_LETTER) {
                return niyah_run(s, n, 1U, NIYAH_CLS_LETTER, cap - 1U, SIZE_MAX, final, &end) ? end : 0U;
            }
        }
        if (!niyah_run(s, n, 0U, cls, cap, SIZE_MAX, final, &end)) return 0U;
        if ((flags & NIYAH_TOKENIZER_V2_SPACE_PREFIX) != 0U && end > 1U && s[end - 1U] == ' ' &&
            end < n) {
            uint32_t next;
            size_t next_len = niyah_utf8_decode(s + end, n - end, final, &next);
            if (next_len == 0U) return 0U;
            /* Leave the last space for the word that follows. A run cut by
             * the size cap is followed by more space, never by a letter. */
            if (niyah_cp_class(next) == NIYAH_CLS_LETTER) return end - 1U;
        }
        return end;
    default:
        return niyah_run(s, n, 0U, cls, cap, SIZE_MAX, final, &end) ? end : 0U;
    }
}

NiyahStatus niyah_tokenizer_v2_chunks(uint32_t flags, const uint8_t *input, size_t input_size,
                                      size_t *output_ends, size_t output_capacity, size_t *output_count)
{
    size_t pos = 0U;
    size_t count = 0U;
    if (output_count == NULL || (input == NULL && input_size != 0U) ||
        (output_ends == NULL && output_capacity != 0U) ||
        (flags & ~NIYAH_TOKENIZER_V2_KNOWN_FLAGS) != 0U) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    while (pos < input_size) {
        pos += niyah_chunk_len(input + pos, input_size - pos, flags, 1);
        if (output_ends != NULL && count < output_capacity) {
            output_ends[count] = pos;
        }
        count += 1U;
    }
    *output_count = count;
    if (output_ends != NULL && output_capacity < count) {
        return NIYAH_ERR_BUFFER_TOO_SMALL;
    }
    return NIYAH_OK;
}

/* ------------------------------------------------------------------ */
/* Chunk counter                                                        */
/* ------------------------------------------------------------------ */

#define NIYAH_ARENA_BLOCK ((size_t)64U * 1024U * 1024U)
#define NIYAH_CARRY_MAX 512U

typedef struct NiyahChunkEntry {
    uint64_t hash;
    uint64_t count;
    const uint8_t *bytes;
    uint32_t length;
} NiyahChunkEntry;

struct NiyahChunkCounter {
    uint32_t flags;
    NiyahChunkEntry *entries;
    size_t entry_count;
    size_t entry_capacity;
    uint32_t *index; /* entry number + 1; 0 is empty */
    size_t index_mask;
    uint8_t **blocks;
    size_t block_count;
    size_t block_used; /* bytes used in the last block */
    size_t bytes_held;
    uint8_t carry[NIYAH_CARRY_MAX];
    size_t carry_len;
    int failed;
};

static uint64_t niyah_bytes_hash(const uint8_t *s, size_t n)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    size_t i;
    for (i = 0U; i < n; ++i) {
        h ^= s[i];
        h *= UINT64_C(0x100000001b3);
    }
    h ^= h >> 29U;
    h *= UINT64_C(0xbf58476d1ce4e5b9);
    h ^= h >> 32U;
    return h;
}

NiyahStatus niyah_chunk_counter_create(uint32_t flags, NiyahChunkCounter **out_counter)
{
    NiyahChunkCounter *c;
    if (out_counter == NULL || (flags & ~NIYAH_TOKENIZER_V2_KNOWN_FLAGS) != 0U) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    *out_counter = NULL;
    c = (NiyahChunkCounter *)calloc(1U, sizeof(*c));
    if (c == NULL) return NIYAH_ERR_OUT_OF_MEMORY;
    c->flags = flags;
    c->index_mask = ((size_t)1U << 16U) - 1U;
    c->index = (uint32_t *)calloc(c->index_mask + 1U, sizeof(uint32_t));
    if (c->index == NULL) {
        free(c);
        return NIYAH_ERR_OUT_OF_MEMORY;
    }
    *out_counter = c;
    return NIYAH_OK;
}

void niyah_chunk_counter_destroy(NiyahChunkCounter *counter)
{
    size_t i;
    if (counter == NULL) return;
    for (i = 0U; i < counter->block_count; ++i) free(counter->blocks[i]);
    free(counter->blocks);
    free(counter->entries);
    free(counter->index);
    free(counter);
}

size_t niyah_chunk_counter_unique(const NiyahChunkCounter *counter)
{
    return counter == NULL ? 0U : counter->entry_count;
}

size_t niyah_chunk_counter_bytes(const NiyahChunkCounter *counter)
{
    return counter == NULL ? 0U : counter->bytes_held;
}

static const uint8_t *niyah_counter_store(NiyahChunkCounter *c, const uint8_t *s, size_t n)
{
    uint8_t *dst;
    if (c->block_count == 0U || c->block_used + n > NIYAH_ARENA_BLOCK) {
        uint8_t **blocks = (uint8_t **)realloc(c->blocks, (c->block_count + 1U) * sizeof(uint8_t *));
        if (blocks == NULL) return NULL;
        c->blocks = blocks;
        c->blocks[c->block_count] = (uint8_t *)malloc(NIYAH_ARENA_BLOCK);
        if (c->blocks[c->block_count] == NULL) return NULL;
        c->block_count += 1U;
        c->block_used = 0U;
    }
    dst = c->blocks[c->block_count - 1U] + c->block_used;
    memcpy(dst, s, n);
    c->block_used += n;
    c->bytes_held += n;
    return dst;
}

static int niyah_counter_grow_index(NiyahChunkCounter *c)
{
    const size_t slots = (c->index_mask + 1U) * 2U;
    uint32_t *index = (uint32_t *)calloc(slots, sizeof(uint32_t));
    size_t i;
    if (index == NULL) return 0;
    for (i = 0U; i < c->entry_count; ++i) {
        size_t slot = (size_t)c->entries[i].hash & (slots - 1U);
        while (index[slot] != 0U) slot = (slot + 1U) & (slots - 1U);
        index[slot] = (uint32_t)(i + 1U);
    }
    free(c->index);
    c->index = index;
    c->index_mask = slots - 1U;
    return 1;
}

static int niyah_counter_add(NiyahChunkCounter *c, const uint8_t *s, size_t n)
{
    const uint64_t h = niyah_bytes_hash(s, n);
    size_t slot = (size_t)h & c->index_mask;
    NiyahChunkEntry *e;
    while (c->index[slot] != 0U) {
        e = &c->entries[c->index[slot] - 1U];
        if (e->hash == h && e->length == n && memcmp(e->bytes, s, n) == 0) {
            e->count += 1U;
            return 1;
        }
        slot = (slot + 1U) & c->index_mask;
    }
    if (c->entry_count >= (size_t)UINT32_MAX - 1U) return 0;
    if (c->entry_count == c->entry_capacity) {
        const size_t grown = c->entry_capacity == 0U ? 4096U : c->entry_capacity * 2U;
        NiyahChunkEntry *entries = (NiyahChunkEntry *)realloc(c->entries, grown * sizeof(NiyahChunkEntry));
        if (entries == NULL) return 0;
        c->entries = entries;
        c->entry_capacity = grown;
    }
    e = &c->entries[c->entry_count];
    e->bytes = niyah_counter_store(c, s, n);
    if (e->bytes == NULL) return 0;
    e->hash = h;
    e->count = 1U;
    e->length = (uint32_t)n;
    c->index[slot] = (uint32_t)(c->entry_count + 1U);
    c->entry_count += 1U;
    if ((c->entry_count + 1U) * 2U > c->index_mask + 1U && !niyah_counter_grow_index(c)) return 0;
    return 1;
}

/* Counts the chunks of s; returns how many bytes were consumed (the rest
 * belongs to a chunk that may continue). Sets c->failed on out of memory. */
static size_t niyah_counter_scan(NiyahChunkCounter *c, const uint8_t *s, size_t n, int final)
{
    size_t pos = 0U;
    while (pos < n) {
        const size_t len = niyah_chunk_len(s + pos, n - pos, c->flags, final);
        if (len == 0U) break;
        if (!niyah_counter_add(c, s + pos, len)) {
            c->failed = 1;
            break;
        }
        pos += len;
    }
    return pos;
}

NiyahStatus niyah_chunk_counter_feed(NiyahChunkCounter *counter, const uint8_t *data, size_t size)
{
    size_t used;
    if (counter == NULL || (data == NULL && size != 0U)) return NIYAH_ERR_INVALID_ARGUMENT;
    if (counter->failed) return NIYAH_ERR_OUT_OF_MEMORY;
    if (size == 0U) return NIYAH_OK;
    if (counter->carry_len != 0U) {
        /* A chunk is at most 128 bytes, so carry + 384 new bytes always
         * settles the chunks that start in the carry. */
        uint8_t joined[NIYAH_CARRY_MAX * 2U];
        const size_t take = size < NIYAH_CARRY_MAX ? size : NIYAH_CARRY_MAX;
        const size_t total = counter->carry_len + take;
        memcpy(joined, counter->carry, counter->carry_len);
        memcpy(joined + counter->carry_len, data, take);
        used = niyah_counter_scan(counter, joined, total, 0);
        if (counter->failed) return NIYAH_ERR_OUT_OF_MEMORY;
        if (used < counter->carry_len || take == size) {
            /* Everything left fits in the carry (only possible for small
             * feeds, since a chunk is at most 128 bytes). */
            if (total - used > NIYAH_CARRY_MAX) return NIYAH_ERR_CORRUPT_DATA;
            memmove(counter->carry, joined + used, total - used);
            counter->carry_len = total - used;
            return NIYAH_OK;
        }
        data += used - counter->carry_len;
        size -= used - counter->carry_len;
        counter->carry_len = 0U;
    }
    used = niyah_counter_scan(counter, data, size, 0);
    if (counter->failed) return NIYAH_ERR_OUT_OF_MEMORY;
    if (size - used > NIYAH_CARRY_MAX) return NIYAH_ERR_CORRUPT_DATA;
    memcpy(counter->carry, data + used, size - used);
    counter->carry_len = size - used;
    return NIYAH_OK;
}

NiyahStatus niyah_chunk_counter_end_document(NiyahChunkCounter *counter)
{
    if (counter == NULL) return NIYAH_ERR_INVALID_ARGUMENT;
    if (counter->failed) return NIYAH_ERR_OUT_OF_MEMORY;
    if (counter->carry_len != 0U) {
        const size_t used = niyah_counter_scan(counter, counter->carry, counter->carry_len, 1);
        if (counter->failed || used != counter->carry_len) return NIYAH_ERR_OUT_OF_MEMORY;
        counter->carry_len = 0U;
    }
    return NIYAH_OK;
}

/* ------------------------------------------------------------------ */
/* Weighted incremental training                                        */
/* ------------------------------------------------------------------ */
/* Same algorithm as the v1 incremental trainer (niyah_tokenizer.c), with
 * each position weighted by how many times its chunk occurs, and with no
 * pair across a chunk edge. The chosen pair is the highest total weight,
 * ties to the smallest (left << 32 | right). Merges inside a chunk apply
 * left to right, skipping overlaps. */

#define NIYAH_V2_NO_INDEX UINT32_MAX
#define NIYAH_V2_DEAD UINT32_MAX
#define NIYAH_V2_EMPTY UINT64_MAX

typedef struct NiyahV2Pair {
    uint64_t key;
    uint64_t count;
    uint32_t occ_len;
    uint32_t occ_cap;
    uint32_t *occ;
} NiyahV2Pair;

typedef struct NiyahV2PairMap {
    NiyahV2Pair *slots;
    size_t mask;
    size_t used;
} NiyahV2PairMap;

typedef struct NiyahV2HeapItem {
    uint64_t count;
    uint64_t key;
} NiyahV2HeapItem;

typedef struct NiyahV2Heap {
    NiyahV2HeapItem *items;
    size_t count;
    size_t capacity;
} NiyahV2Heap;

static size_t niyah_v2_hash(uint64_t key)
{
    key ^= key >> 33U;
    key *= UINT64_C(0xff51afd7ed558ccd);
    key ^= key >> 33U;
    return (size_t)key;
}

static int niyah_v2_map_init(NiyahV2PairMap *m, size_t slots)
{
    size_t i;
    m->slots = (NiyahV2Pair *)malloc(slots * sizeof(NiyahV2Pair));
    if (m->slots == NULL) return 0;
    for (i = 0U; i < slots; ++i) {
        m->slots[i].key = NIYAH_V2_EMPTY;
        m->slots[i].occ = NULL;
    }
    m->mask = slots - 1U;
    m->used = 0U;
    return 1;
}

static void niyah_v2_map_free(NiyahV2PairMap *m)
{
    size_t i;
    if (m->slots == NULL) return;
    for (i = 0U; i <= m->mask; ++i) free(m->slots[i].occ);
    free(m->slots);
    m->slots = NULL;
}

static NiyahV2Pair *niyah_v2_map_find(const NiyahV2PairMap *m, uint64_t key)
{
    size_t slot = niyah_v2_hash(key) & m->mask;
    while (m->slots[slot].key != NIYAH_V2_EMPTY) {
        if (m->slots[slot].key == key) return &m->slots[slot];
        slot = (slot + 1U) & m->mask;
    }
    return NULL;
}

static NiyahV2Pair *niyah_v2_map_get(NiyahV2PairMap *m, uint64_t key)
{
    size_t slot;
    if ((m->used + 1U) * 2U > m->mask + 1U) {
        NiyahV2PairMap bigger;
        size_t i;
        if (m->mask + 1U > SIZE_MAX / 2U / sizeof(NiyahV2Pair) ||
            !niyah_v2_map_init(&bigger, (m->mask + 1U) * 2U)) {
            return NULL;
        }
        for (i = 0U; i <= m->mask; ++i) {
            if (m->slots[i].key != NIYAH_V2_EMPTY) {
                size_t to = niyah_v2_hash(m->slots[i].key) & bigger.mask;
                while (bigger.slots[to].key != NIYAH_V2_EMPTY) to = (to + 1U) & bigger.mask;
                bigger.slots[to] = m->slots[i];
            }
        }
        bigger.used = m->used;
        free(m->slots);
        *m = bigger;
    }
    slot = niyah_v2_hash(key) & m->mask;
    while (m->slots[slot].key != NIYAH_V2_EMPTY) {
        if (m->slots[slot].key == key) return &m->slots[slot];
        slot = (slot + 1U) & m->mask;
    }
    m->slots[slot].key = key;
    m->slots[slot].count = 0U;
    m->slots[slot].occ_len = 0U;
    m->slots[slot].occ_cap = 0U;
    m->slots[slot].occ = NULL;
    m->used += 1U;
    return &m->slots[slot];
}

static int niyah_v2_occ_push(NiyahV2Pair *pair, uint32_t position)
{
    if (pair->occ_len == pair->occ_cap) {
        uint32_t grown;
        uint32_t *occ;
        if (pair->occ_cap > UINT32_MAX / 2U) return 0;
        grown = pair->occ_cap == 0U ? 4U : pair->occ_cap * 2U;
        occ = (uint32_t *)realloc(pair->occ, (size_t)grown * sizeof(uint32_t));
        if (occ == NULL) return 0;
        pair->occ = occ;
        pair->occ_cap = grown;
    }
    pair->occ[pair->occ_len++] = position;
    return 1;
}

static int niyah_v2_before(NiyahV2HeapItem a, NiyahV2HeapItem b)
{
    return a.count != b.count ? a.count > b.count : a.key < b.key;
}

static int niyah_v2_heap_push(NiyahV2Heap *h, uint64_t key, uint64_t count)
{
    size_t child;
    if (h->count == h->capacity) {
        size_t grown;
        NiyahV2HeapItem *items;
        if (h->capacity > SIZE_MAX / 2U / sizeof(NiyahV2HeapItem)) return 0;
        grown = h->capacity == 0U ? 1024U : h->capacity * 2U;
        items = (NiyahV2HeapItem *)realloc(h->items, grown * sizeof(NiyahV2HeapItem));
        if (items == NULL) return 0;
        h->items = items;
        h->capacity = grown;
    }
    child = h->count++;
    h->items[child].count = count;
    h->items[child].key = key;
    while (child > 0U) {
        const size_t parent = (child - 1U) / 2U;
        NiyahV2HeapItem tmp;
        if (!niyah_v2_before(h->items[child], h->items[parent])) break;
        tmp = h->items[parent];
        h->items[parent] = h->items[child];
        h->items[child] = tmp;
        child = parent;
    }
    return 1;
}

static NiyahV2HeapItem niyah_v2_heap_pop(NiyahV2Heap *h)
{
    const NiyahV2HeapItem top = h->items[0];
    size_t parent = 0U;
    h->items[0] = h->items[--h->count];
    for (;;) {
        const size_t l = parent * 2U + 1U;
        const size_t r = l + 1U;
        size_t best = parent;
        NiyahV2HeapItem tmp;
        if (l < h->count && niyah_v2_before(h->items[l], h->items[best])) best = l;
        if (r < h->count && niyah_v2_before(h->items[r], h->items[best])) best = r;
        if (best == parent) break;
        tmp = h->items[parent];
        h->items[parent] = h->items[best];
        h->items[best] = tmp;
        parent = best;
    }
    return top;
}

static int niyah_v2_u32_cmp(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a;
    const uint32_t y = *(const uint32_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static int niyah_v2_dec(NiyahV2PairMap *m, uint32_t left, uint32_t right, uint64_t weight)
{
    NiyahV2Pair *pair = niyah_v2_map_find(m, niyah_pair_key(left, right));
    if (pair == NULL || pair->count < weight) return 0;
    pair->count -= weight;
    return 1;
}

static int niyah_v2_inc(NiyahV2PairMap *m, NiyahV2Heap *h, uint32_t left, uint32_t right,
                        uint64_t weight, uint32_t position)
{
    const uint64_t key = niyah_pair_key(left, right);
    NiyahV2Pair *pair = niyah_v2_map_get(m, key);
    if (pair == NULL || pair->count > UINT64_MAX - weight || !niyah_v2_occ_push(pair, position)) return 0;
    pair->count += weight;
    return niyah_v2_heap_push(h, key, pair->count);
}

NiyahStatus niyah_tokenizer_train_v2(NiyahChunkCounter *counter,
                                     const NiyahTokenizerV2Config *config,
                                     NiyahTokenizer **out_tokenizer)
{
    NiyahTokenizer *tok = NULL;
    NiyahV2PairMap map = {NULL, 0U, 0U};
    NiyahV2Heap heap = {NULL, 0U, 0U};
    uint32_t *t = NULL;
    uint32_t *next = NULL;
    uint32_t *prev = NULL;
    uint32_t *cid = NULL;
    size_t positions = 0U;
    size_t i;
    NiyahStatus status = NIYAH_ERR_OUT_OF_MEMORY;

    if (counter == NULL || config == NULL || out_tokenizer == NULL) return NIYAH_ERR_INVALID_ARGUMENT;
    *out_tokenizer = NULL;
    if (config->target_vocab_size < NIYAH_TOKENIZER_V2_BASE_VOCAB_SIZE ||
        config->target_vocab_size > UINT32_C(0x80000000) ||
        config->min_pair_frequency == 0U || config->flags != counter->flags) {
        return NIYAH_ERR_INVALID_CONFIG;
    }
    if (counter->failed) return NIYAH_ERR_OUT_OF_MEMORY;

    /* Settle the last chunks of the stream. */
    status = niyah_chunk_counter_end_document(counter);
    if (status != NIYAH_OK) return status;

    status = niyah_tokenizer_alloc_internal(config->target_vocab_size, NIYAH_TOKENIZER_V2_BASE_VOCAB_SIZE, &tok);
    if (status != NIYAH_OK) return status;
    tok->version = 2U;
    tok->flags = config->flags;
    status = NIYAH_ERR_OUT_OF_MEMORY;

    /* Lay out every unique chunk of two or more bytes once; a one-byte chunk
     * has no pair and cannot change the result. */
    for (i = 0U; i < counter->entry_count; ++i) {
        if (counter->entries[i].length >= 2U) positions += counter->entries[i].length;
    }
    if (positions >= (size_t)NIYAH_V2_NO_INDEX) {
        status = NIYAH_ERR_OVERFLOW;
        goto done;
    }
    if (positions != 0U) {
        size_t at = 0U;
        t = (uint32_t *)malloc(positions * sizeof(uint32_t));
        next = (uint32_t *)malloc(positions * sizeof(uint32_t));
        prev = (uint32_t *)malloc(positions * sizeof(uint32_t));
        cid = (uint32_t *)malloc(positions * sizeof(uint32_t));
        if (t == NULL || next == NULL || prev == NULL || cid == NULL ||
            !niyah_v2_map_init(&map, (size_t)1U << 16U)) {
            goto done;
        }
        for (i = 0U; i < counter->entry_count; ++i) {
            const NiyahChunkEntry *e = &counter->entries[i];
            size_t k;
            if (e->length < 2U) continue;
            for (k = 0U; k < e->length; ++k) {
                t[at + k] = e->bytes[k];
                cid[at + k] = (uint32_t)i;
                prev[at + k] = k == 0U ? NIYAH_V2_NO_INDEX : (uint32_t)(at + k - 1U);
                next[at + k] = k + 1U == e->length ? NIYAH_V2_NO_INDEX : (uint32_t)(at + k + 1U);
            }
            for (k = 0U; k + 1U < e->length; ++k) {
                NiyahV2Pair *pair = niyah_v2_map_get(&map, niyah_pair_key(t[at + k], t[at + k + 1U]));
                if (pair == NULL || !niyah_v2_occ_push(pair, (uint32_t)(at + k))) goto done;
                pair->count += e->count;
            }
            at += e->length;
        }
        for (i = 0U; i <= map.mask; ++i) {
            if (map.slots[i].key != NIYAH_V2_EMPTY &&
                !niyah_v2_heap_push(&heap, map.slots[i].key, map.slots[i].count)) {
                goto done;
            }
        }
    }

    while (tok->vocab_size < tok->vocab_capacity && heap.count > 0U) {
        NiyahV2HeapItem best;
        NiyahV2Pair *pair = NULL;
        uint32_t *occ;
        uint32_t occ_len;
        uint32_t left;
        uint32_t right;
        uint32_t output;
        uint32_t j;
        int found = 0;

        while (heap.count > 0U) {
            best = niyah_v2_heap_pop(&heap);
            pair = niyah_v2_map_find(&map, best.key);
            if (pair == NULL || pair->count > best.count) {
                status = NIYAH_ERR_CORRUPT_DATA; /* every increase is queued */
                goto done;
            }
            if (pair->count == best.count) {
                found = 1;
                break;
            }
            if (pair->count > 0U && !niyah_v2_heap_push(&heap, best.key, pair->count)) goto done;
        }
        if (!found || best.count < config->min_pair_frequency) break;

        left = (uint32_t)(best.key >> 32U);
        right = (uint32_t)(best.key & UINT64_C(0xffffffff));
        status = niyah_tokenizer_add_merge(tok, left, right, &output);
        if (status != NIYAH_OK) goto done;
        status = NIYAH_ERR_OUT_OF_MEMORY;

        occ = pair->occ;
        occ_len = pair->occ_len;
        pair->occ = NULL;
        pair->occ_len = 0U;
        pair->occ_cap = 0U;
        qsort(occ, occ_len, sizeof(uint32_t), niyah_v2_u32_cmp);
        for (j = 0U; j < occ_len; ++j) {
            const uint32_t p = occ[j];
            uint32_t r;
            uint32_t a;
            uint32_t c;
            uint64_t w;
            if (j > 0U && occ[j - 1U] == p) continue;
            r = next[p];
            if (t[p] != left || r == NIYAH_V2_NO_INDEX || t[r] != right) continue;
            w = counter->entries[cid[p]].count;
            a = prev[p];
            c = next[r];
            if ((a != NIYAH_V2_NO_INDEX && !niyah_v2_dec(&map, t[a], left, w)) ||
                !niyah_v2_dec(&map, left, right, w) ||
                (c != NIYAH_V2_NO_INDEX && !niyah_v2_dec(&map, right, t[c], w))) {
                free(occ);
                status = NIYAH_ERR_CORRUPT_DATA;
                goto done;
            }
            t[p] = output;
            t[r] = NIYAH_V2_DEAD;
            next[p] = c;
            if (c != NIYAH_V2_NO_INDEX) prev[c] = p;
            if ((a != NIYAH_V2_NO_INDEX && !niyah_v2_inc(&map, &heap, t[a], output, w, a)) ||
                (c != NIYAH_V2_NO_INDEX && !niyah_v2_inc(&map, &heap, output, t[c], w, p))) {
                free(occ);
                goto done;
            }
        }
        free(occ);
        pair = niyah_v2_map_find(&map, best.key);
        if (pair == NULL || pair->count != 0U) {
            status = NIYAH_ERR_CORRUPT_DATA;
            goto done;
        }
    }
    status = NIYAH_OK;

done:
    free(heap.items);
    niyah_v2_map_free(&map);
    free(cid);
    free(prev);
    free(next);
    free(t);
    if (status != NIYAH_OK) {
        niyah_tokenizer_destroy(tok);
        return status;
    }
    *out_tokenizer = tok;
    return NIYAH_OK;
}

NiyahStatus niyah_tokenizer_train_v2_bytes(const uint8_t *corpus, size_t corpus_size,
                                           const NiyahTokenizerV2Config *config,
                                           NiyahTokenizer **out_tokenizer)
{
    NiyahChunkCounter *counter = NULL;
    NiyahStatus status;
    if (corpus == NULL || corpus_size == 0U || config == NULL || out_tokenizer == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    *out_tokenizer = NULL;
    status = niyah_chunk_counter_create(config->flags, &counter);
    if (status != NIYAH_OK) return status == NIYAH_ERR_INVALID_ARGUMENT ? NIYAH_ERR_INVALID_CONFIG : status;
    status = niyah_chunk_counter_feed(counter, corpus, corpus_size);
    if (status == NIYAH_OK) status = niyah_tokenizer_train_v2(counter, config, out_tokenizer);
    niyah_chunk_counter_destroy(counter);
    return status;
}

/* ------------------------------------------------------------------ */
/* Encoding                                                             */
/* ------------------------------------------------------------------ */

typedef struct NiyahV2Ranks {
    uint64_t *keys;
    uint32_t *ranks;
    size_t mask;
} NiyahV2Ranks;

static int niyah_v2_ranks_build(const NiyahTokenizer *tok, NiyahV2Ranks *r)
{
    size_t slots = 16U;
    size_t i;
    while (slots < tok->merge_count * 2U) slots *= 2U;
    r->keys = (uint64_t *)malloc(slots * sizeof(uint64_t));
    r->ranks = (uint32_t *)malloc(slots * sizeof(uint32_t));
    if (r->keys == NULL || r->ranks == NULL) {
        free(r->keys);
        free(r->ranks);
        r->keys = NULL;
        r->ranks = NULL;
        return 0;
    }
    for (i = 0U; i < slots; ++i) r->keys[i] = NIYAH_V2_EMPTY;
    r->mask = slots - 1U;
    for (i = 0U; i < tok->merge_count; ++i) {
        const uint64_t key = niyah_pair_key(tok->merges[i].left, tok->merges[i].right);
        size_t slot = niyah_v2_hash(key) & r->mask;
        while (r->keys[slot] != NIYAH_V2_EMPTY && r->keys[slot] != key) slot = (slot + 1U) & r->mask;
        if (r->keys[slot] == NIYAH_V2_EMPTY) {
            r->keys[slot] = key;
            r->ranks[slot] = (uint32_t)i;
        }
    }
    return 1;
}

static void niyah_v2_ranks_free(NiyahV2Ranks *r)
{
    free(r->keys);
    free(r->ranks);
}

static int niyah_v2_rank(const NiyahV2Ranks *r, uint32_t left, uint32_t right, uint32_t *rank)
{
    const uint64_t key = niyah_pair_key(left, right);
    size_t slot = niyah_v2_hash(key) & r->mask;
    while (r->keys[slot] != NIYAH_V2_EMPTY) {
        if (r->keys[slot] == key) {
            *rank = r->ranks[slot];
            return 1;
        }
        slot = (slot + 1U) & r->mask;
    }
    return 0;
}

/* A small direct-mapped cache of chunk -> tokens. A collision just replaces
 * the slot, so the cache never changes the output, only the speed. */
#define NIYAH_V2_CACHE_SLOTS 65536U
#define NIYAH_V2_CACHE_BYTES 24U

typedef struct NiyahV2CacheSlot {
    uint8_t length; /* 0: empty */
    uint8_t token_count;
    uint8_t bytes[NIYAH_V2_CACHE_BYTES];
    uint32_t tokens[NIYAH_V2_CACHE_BYTES];
} NiyahV2CacheSlot;

/* Encodes one chunk (at most 128 bytes) into out; returns the token count.
 * Lowest-ranked pair first, leftmost on a tie: the same tokens as applying
 * every merge in order (see the ranked encoder in niyah_tokenizer.c). */
static size_t niyah_v2_encode_chunk(const NiyahTokenizer *tok, const NiyahV2Ranks *ranks,
                                    NiyahV2CacheSlot *cache, const uint8_t *s, size_t n, uint32_t *out)
{
    size_t count = n;
    size_t i;
    NiyahV2CacheSlot *slot = NULL;
    if (n == 1U) {
        out[0] = s[0];
        return 1U;
    }
    if (cache != NULL && n <= NIYAH_V2_CACHE_BYTES) {
        slot = &cache[niyah_bytes_hash(s, n) & (NIYAH_V2_CACHE_SLOTS - 1U)];
        if (slot->length == n && memcmp(slot->bytes, s, n) == 0) {
            memcpy(out, slot->tokens, slot->token_count * sizeof(uint32_t));
            return slot->token_count;
        }
    }
    for (i = 0U; i < n; ++i) out[i] = s[i];
    for (;;) {
        uint32_t best_rank = UINT32_MAX;
        size_t best_at = SIZE_MAX;
        for (i = 0U; i + 1U < count; ++i) {
            uint32_t rank;
            if (niyah_v2_rank(ranks, out[i], out[i + 1U], &rank) && rank < best_rank) {
                best_rank = rank;
                best_at = i;
            }
        }
        if (best_at == SIZE_MAX) break;
        out[best_at] = tok->merges[best_rank].output;
        memmove(out + best_at + 1U, out + best_at + 2U, (count - best_at - 2U) * sizeof(uint32_t));
        count -= 1U;
    }
    if (slot != NULL) {
        slot->length = (uint8_t)n;
        slot->token_count = (uint8_t)count;
        memcpy(slot->bytes, s, n);
        memcpy(slot->tokens, out, count * sizeof(uint32_t));
    }
    return count;
}

/* Encodes s[0..n) (which starts on a chunk edge) into out (room for n). */
static size_t niyah_v2_encode_range(const NiyahTokenizer *tok, const NiyahV2Ranks *ranks,
                                    NiyahV2CacheSlot *cache, const uint8_t *s, size_t n, uint32_t *out)
{
    size_t pos = 0U;
    size_t count = 0U;
    while (pos < n) {
        const size_t len = niyah_chunk_len(s + pos, n - pos, tok->flags, 1);
        count += niyah_v2_encode_chunk(tok, ranks, cache, s + pos, len, out + count);
        pos += len;
    }
    return count;
}

NiyahStatus niyah_tokenizer_v2_encode(const NiyahTokenizer *tok, const uint8_t *input, size_t input_size,
                                      uint32_t *output_tokens, size_t output_capacity, size_t *output_count)
{
    uint32_t *tokens = NULL;
    size_t count = 0U;
    NiyahStatus status = niyah_tokenizer_encode_alloc(tok, input, input_size, 1U, &tokens, &count);
    if (status != NIYAH_OK) return status;
    *output_count = count;
    if (output_tokens == NULL) {
        free(tokens);
        return output_capacity == 0U ? NIYAH_OK : NIYAH_ERR_INVALID_ARGUMENT;
    }
    if (output_capacity < count) {
        free(tokens);
        return NIYAH_ERR_BUFFER_TOO_SMALL;
    }
    if (count != 0U) memcpy(output_tokens, tokens, count * sizeof(uint32_t));
    free(tokens);
    return NIYAH_OK;
}

typedef struct NiyahV2Job {
    const NiyahTokenizer *tok;
    const NiyahV2Ranks *ranks;
    const uint8_t *s;
    size_t n;
    uint32_t *out;
    size_t count;
    int ok;
} NiyahV2Job;

static int niyah_v2_job_run(void *arg);

#if NIYAH_V2_PTHREADS
static void *niyah_v2_job_thread(void *arg)
{
    (void)niyah_v2_job_run(arg);
    return NULL;
}
#endif

static int niyah_v2_job_run(void *arg)
{
    NiyahV2Job *job = (NiyahV2Job *)arg;
    NiyahV2CacheSlot *cache = (NiyahV2CacheSlot *)calloc(NIYAH_V2_CACHE_SLOTS, sizeof(NiyahV2CacheSlot));
    /* Without a cache the result is the same, only slower. */
    job->count = niyah_v2_encode_range(job->tok, job->ranks, cache, job->s, job->n, job->out);
    job->ok = 1;
    free(cache);
    return 0;
}

/* The first chunk edge at or after `from`: a position right after a '\n'
 * whose character is not a newline. A newline run is always its own chunk,
 * so a chunk must end there whatever came before. Returns n if none. */
static size_t niyah_v2_safe_split(const uint8_t *s, size_t n, size_t from)
{
    size_t p;
    for (p = from; p < n; ++p) {
        if (p > 0U && s[p - 1U] == '\n') {
            uint32_t cp;
            const size_t len = niyah_utf8_decode(s + p, n - p, 1, &cp);
            if (len != 0U && niyah_cp_class(cp) != NIYAH_CLS_NEWLINE) return p;
        }
    }
    return n;
}

static unsigned niyah_v2_cpu_count(void)
{
#if defined(_SC_NPROCESSORS_ONLN)
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n > 0L && n < 1024L) return (unsigned)n;
#endif
    return 1U;
}

#define NIYAH_V2_MAX_THREADS 64U
#define NIYAH_V2_MIN_BYTES_PER_THREAD ((size_t)256U * 1024U)

NiyahStatus niyah_tokenizer_encode_alloc(const NiyahTokenizer *tok, const uint8_t *input, size_t input_size,
                                         unsigned threads, uint32_t **out_tokens, size_t *out_count)
{
    NiyahV2Ranks ranks = {NULL, NULL, 0U};
    NiyahV2Job jobs[NIYAH_V2_MAX_THREADS];
    uint32_t *tokens;
    size_t parts = 1U;
    size_t total = 0U;
    size_t i;
    NiyahStatus status = NIYAH_OK;

    if (tok == NULL || out_tokens == NULL || out_count == NULL || (input == NULL && input_size != 0U)) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    *out_tokens = NULL;
    *out_count = 0U;
    if (input_size > SIZE_MAX / sizeof(uint32_t)) return NIYAH_ERR_OVERFLOW;
    tokens = (uint32_t *)malloc((input_size == 0U ? 1U : input_size) * sizeof(uint32_t));
    if (tokens == NULL) return NIYAH_ERR_OUT_OF_MEMORY;
    if (input_size == 0U) {
        *out_tokens = tokens;
        return NIYAH_OK;
    }
    if (tok->version != 2U) {
        size_t count = 0U;
        status = niyah_tokenizer_encode(tok, input, input_size, tokens, input_size, &count);
        if (status != NIYAH_OK) {
            free(tokens);
            return status;
        }
        *out_tokens = tokens;
        *out_count = count;
        return NIYAH_OK;
    }
    if (!niyah_v2_ranks_build(tok, &ranks)) {
        free(tokens);
        return NIYAH_ERR_OUT_OF_MEMORY;
    }

    if (threads == 0U) threads = niyah_v2_cpu_count();
    if (!NIYAH_V2_HAVE_THREADS) threads = 1U;
    if (threads > NIYAH_V2_MAX_THREADS) threads = NIYAH_V2_MAX_THREADS;
    if ((size_t)threads > input_size / NIYAH_V2_MIN_BYTES_PER_THREAD) {
        threads = (unsigned)(input_size / NIYAH_V2_MIN_BYTES_PER_THREAD);
    }
    if (threads == 0U) threads = 1U;

    /* Cut the input at safe chunk edges into up to `threads` parts. Each part
     * writes into its own slice of `tokens` (a part never has more tokens
     * than bytes), then the slices are packed together. */
    {
        size_t start = 0U;
        for (i = 0U; i < threads && start < input_size; ++i) {
            size_t end = input_size;
            if (i + 1U < threads) {
                end = niyah_v2_safe_split(input, input_size, start + (input_size - start) / (threads - i));
            }
            jobs[i].tok = tok;
            jobs[i].ranks = &ranks;
            jobs[i].s = input + start;
            jobs[i].n = end - start;
            jobs[i].out = tokens + start;
            jobs[i].count = 0U;
            jobs[i].ok = 0;
            start = end;
        }
        parts = i;
    }

#if NIYAH_V2_HAVE_THREADS
    if (parts > 1U) {
#if NIYAH_V2_PTHREADS
        pthread_t handles[NIYAH_V2_MAX_THREADS];
#else
        thrd_t handles[NIYAH_V2_MAX_THREADS];
#endif
        int started[NIYAH_V2_MAX_THREADS];
        for (i = 1U; i < parts; ++i) {
#if NIYAH_V2_PTHREADS
            started[i] = pthread_create(&handles[i], NULL, niyah_v2_job_thread, &jobs[i]) == 0;
#else
            started[i] = thrd_create(&handles[i], niyah_v2_job_run, &jobs[i]) == thrd_success;
#endif
        }
        niyah_v2_job_run(&jobs[0]);
        for (i = 1U; i < parts; ++i) {
            if (started[i]) {
#if NIYAH_V2_PTHREADS
                (void)pthread_join(handles[i], NULL);
#else
                (void)thrd_join(handles[i], NULL);
#endif
            } else {
                niyah_v2_job_run(&jobs[i]); /* could not start a thread: do it here */
            }
        }
    } else {
        niyah_v2_job_run(&jobs[0]);
    }
#else
    for (i = 0U; i < parts; ++i) niyah_v2_job_run(&jobs[i]);
#endif

    for (i = 0U; i < parts; ++i) {
        if (!jobs[i].ok) status = NIYAH_ERR_OUT_OF_MEMORY;
        if (jobs[i].out != tokens + total) {
            memmove(tokens + total, jobs[i].out, jobs[i].count * sizeof(uint32_t));
        }
        total += jobs[i].count;
    }
    niyah_v2_ranks_free(&ranks);
    if (status != NIYAH_OK) {
        free(tokens);
        return status;
    }
    *out_tokens = tokens;
    *out_count = total;
    return NIYAH_OK;
}

/* ------------------------------------------------------------------ */
/* Queries                                                              */
/* ------------------------------------------------------------------ */

uint32_t niyah_tokenizer_version(const NiyahTokenizer *tokenizer)
{
    return tokenizer == NULL ? 0U : tokenizer->version;
}

uint32_t niyah_tokenizer_base_vocab_size(const NiyahTokenizer *tokenizer)
{
    return tokenizer == NULL ? 0U : tokenizer->base_vocab;
}

int niyah_tokenizer_is_special(const NiyahTokenizer *tokenizer, uint32_t token)
{
    return tokenizer != NULL && niyah_tok_is_special(tokenizer->base_vocab, token);
}
