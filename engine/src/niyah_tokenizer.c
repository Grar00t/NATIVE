#include "niyah/tokenizer.h"
#include "niyah_publish_internal.h"
#include "niyah_sha256.h"
#include "niyah_tokenizer_internal.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static int niyah_size_mul_ok(size_t a, size_t b, size_t *out)
{
    if (out == NULL || (a != 0U && b > SIZE_MAX / a)) {
        return 0;
    }
    *out = a * b;
    return 1;
}

static int niyah_size_add_ok(size_t a, size_t b, size_t *out)
{
    if (out == NULL || a > SIZE_MAX - b) {
        return 0;
    }
    *out = a + b;
    return 1;
}

static int niyah_u64_compare(const void *a, const void *b)
{
    const uint64_t lhs = *(const uint64_t *)a;
    const uint64_t rhs = *(const uint64_t *)b;
    if (lhs < rhs) {
        return -1;
    }
    if (lhs > rhs) {
        return 1;
    }
    return 0;
}


NiyahStatus niyah_tokenizer_alloc_internal(uint32_t target_vocab_size,
                                           uint32_t base_vocab,
                                           NiyahTokenizer **out_tokenizer)
{
    NiyahTokenizer *tokenizer;
    size_t vocab_bytes = 0U;
    size_t merge_capacity;
    size_t merge_bytes = 0U;
    uint32_t i;

    if (out_tokenizer == NULL || base_vocab < NIYAH_TOKENIZER_BASE_VOCAB_SIZE ||
        target_vocab_size < base_vocab) {
        return NIYAH_ERR_INVALID_CONFIG;
    }
    if (!niyah_size_mul_ok((size_t)target_vocab_size, sizeof(NiyahTokenBytes), &vocab_bytes)) {
        return NIYAH_ERR_OVERFLOW;
    }

    tokenizer = (NiyahTokenizer *)calloc(1U, sizeof(*tokenizer));
    if (tokenizer == NULL) {
        return NIYAH_ERR_OUT_OF_MEMORY;
    }

    tokenizer->vocab = (NiyahTokenBytes *)calloc(1U, vocab_bytes);
    if (tokenizer->vocab == NULL) {
        free(tokenizer);
        return NIYAH_ERR_OUT_OF_MEMORY;
    }

    merge_capacity = (size_t)target_vocab_size - (size_t)base_vocab;
    if (merge_capacity != 0U) {
        if (!niyah_size_mul_ok(merge_capacity, sizeof(NiyahMerge), &merge_bytes)) {
            free(tokenizer->vocab);
            free(tokenizer);
            return NIYAH_ERR_OVERFLOW;
        }
        tokenizer->merges = (NiyahMerge *)calloc(1U, merge_bytes);
        if (tokenizer->merges == NULL) {
            free(tokenizer->vocab);
            free(tokenizer);
            return NIYAH_ERR_OUT_OF_MEMORY;
        }
    }

    tokenizer->vocab_capacity = (size_t)target_vocab_size;
    tokenizer->merge_capacity = merge_capacity;
    tokenizer->vocab_size = (size_t)base_vocab;
    tokenizer->version = 1U;
    tokenizer->base_vocab = base_vocab;
    tokenizer->flags = 0U;

    for (i = 0U; i < NIYAH_TOKENIZER_BYTE_VOCAB_SIZE; ++i) {
        tokenizer->vocab[i].data = (uint8_t *)malloc(1U);
        if (tokenizer->vocab[i].data == NULL) {
            niyah_tokenizer_destroy(tokenizer);
            return NIYAH_ERR_OUT_OF_MEMORY;
        }
        tokenizer->vocab[i].data[0] = (uint8_t)i;
        tokenizer->vocab[i].length = 1U;
    }

    *out_tokenizer = tokenizer;
    return NIYAH_OK;
}
static NiyahStatus niyah_tokenizer_alloc_base(uint32_t target_vocab_size,
                                               NiyahTokenizer **out_tokenizer)
{
    return niyah_tokenizer_alloc_internal(target_vocab_size,
                                          NIYAH_TOKENIZER_BASE_VOCAB_SIZE,
                                          out_tokenizer);
}

NiyahStatus niyah_tokenizer_add_merge(NiyahTokenizer *tokenizer,
                                             uint32_t left,
                                             uint32_t right,
                                             uint32_t *out_token)
{
    NiyahTokenBytes *left_bytes;
    NiyahTokenBytes *right_bytes;
    NiyahTokenBytes *new_bytes;
    size_t total_length = 0U;
    uint32_t token_id;

    if (tokenizer == NULL || out_token == NULL ||
        (size_t)left >= tokenizer->vocab_size ||
        (size_t)right >= tokenizer->vocab_size ||
        tokenizer->vocab_size >= tokenizer->vocab_capacity ||
        tokenizer->merge_count >= tokenizer->merge_capacity ||
        tokenizer->vocab_size > (size_t)UINT32_MAX) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    left_bytes = &tokenizer->vocab[left];
    right_bytes = &tokenizer->vocab[right];
    if (!niyah_size_add_ok(left_bytes->length, right_bytes->length, &total_length)) {
        return NIYAH_ERR_OVERFLOW;
    }
    if (total_length == 0U) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    new_bytes = &tokenizer->vocab[tokenizer->vocab_size];
    new_bytes->data = (uint8_t *)malloc(total_length);
    if (new_bytes->data == NULL) {
        return NIYAH_ERR_OUT_OF_MEMORY;
    }
    memcpy(new_bytes->data, left_bytes->data, left_bytes->length);
    memcpy(new_bytes->data + left_bytes->length, right_bytes->data, right_bytes->length);
    new_bytes->length = total_length;

    token_id = (uint32_t)tokenizer->vocab_size;
    tokenizer->merges[tokenizer->merge_count].left = left;
    tokenizer->merges[tokenizer->merge_count].right = right;
    tokenizer->merges[tokenizer->merge_count].output = token_id;
    tokenizer->merge_count += 1U;
    tokenizer->vocab_size += 1U;
    *out_token = token_id;
    return NIYAH_OK;
}

static void niyah_apply_merge(uint32_t *tokens,
                              size_t *token_count,
                              uint32_t left,
                              uint32_t right,
                              uint32_t output)
{
    size_t read_index = 0U;
    size_t write_index = 0U;
    size_t count;

    if (tokens == NULL || token_count == NULL) {
        return;
    }

    count = *token_count;
    while (read_index < count) {
        if (read_index + 1U < count &&
            tokens[read_index] == left &&
            tokens[read_index + 1U] == right) {
            tokens[write_index++] = output;
            read_index += 2U;
        } else {
            tokens[write_index++] = tokens[read_index++];
        }
    }
    *token_count = write_index;
}

/* Incremental trainer.
 *
 * The reference trainer recounts every adjacent pair in the whole corpus after
 * each merge (a full sort per merge). This one counts pairs once, then keeps
 * the counts up to date as merges happen, and remembers where each pair occurs
 * so a merge only touches its own occurrences.
 *
 * It produces the same merges in the same order:
 *  - a pair's count is the number of adjacent positions holding it, exactly
 *    what a recount gives (overlapping runs such as "aaa" count twice);
 *  - the chosen pair is the highest count, ties going to the smallest
 *    (left << 32 | right), as the sorted scan does;
 *  - a merge is applied to its occurrences left to right, skipping one that
 *    overlaps an occurrence just merged, as the reference pass does.
 * If the counts ever disagree with that (they should not), the trainer gives
 * up and the caller reruns the reference trainer. */

#define NIYAH_TRAIN_NO_INDEX UINT32_MAX
#define NIYAH_TRAIN_DEAD UINT32_MAX
#define NIYAH_TRAIN_EMPTY UINT64_MAX

typedef struct NiyahPairStat {
    uint64_t key;
    uint32_t count;
    uint32_t occ_len;
    uint32_t occ_cap;
    uint32_t *occ;
} NiyahPairStat;

typedef struct NiyahPairMap {
    NiyahPairStat *slots;
    size_t mask;
    size_t used;
} NiyahPairMap;

typedef struct NiyahCountEntry {
    uint32_t left;
    uint32_t right;
    uint32_t count;
} NiyahCountEntry;

typedef struct NiyahCountHeap {
    NiyahCountEntry *items;
    size_t count;
    size_t capacity;
} NiyahCountHeap;

static size_t niyah_train_hash(uint64_t key)
{
    key ^= key >> 33U;
    key *= UINT64_C(0xc4ceb9fe1a85ec53);
    key ^= key >> 33U;
    return (size_t)key;
}

static int niyah_pair_map_init(NiyahPairMap *map, size_t slots)
{
    size_t i;
    map->slots = (NiyahPairStat *)malloc(slots * sizeof(NiyahPairStat));
    if (map->slots == NULL) {
        return 0;
    }
    for (i = 0U; i < slots; ++i) {
        map->slots[i].key = NIYAH_TRAIN_EMPTY;
        map->slots[i].occ = NULL;
    }
    map->mask = slots - 1U;
    map->used = 0U;
    return 1;
}

static void niyah_pair_map_free(NiyahPairMap *map)
{
    size_t i;
    if (map->slots == NULL) {
        return;
    }
    for (i = 0U; i <= map->mask; ++i) {
        free(map->slots[i].occ);
    }
    free(map->slots);
    map->slots = NULL;
}

static NiyahPairStat *niyah_pair_map_find(const NiyahPairMap *map, uint64_t key)
{
    size_t slot = niyah_train_hash(key) & map->mask;
    while (map->slots[slot].key != NIYAH_TRAIN_EMPTY) {
        if (map->slots[slot].key == key) {
            return &map->slots[slot];
        }
        slot = (slot + 1U) & map->mask;
    }
    return NULL;
}

/* Finds or inserts; grows the table at half full. Pointers into the table are
 * invalid after a call that may insert. */
static NiyahPairStat *niyah_pair_map_get(NiyahPairMap *map, uint64_t key)
{
    size_t slot;
    if ((map->used + 1U) * 2U > map->mask + 1U) {
        NiyahPairMap bigger;
        size_t i;
        if (map->mask + 1U > SIZE_MAX / 2U / sizeof(NiyahPairStat) ||
            !niyah_pair_map_init(&bigger, (map->mask + 1U) * 2U)) {
            return NULL;
        }
        for (i = 0U; i <= map->mask; ++i) {
            if (map->slots[i].key != NIYAH_TRAIN_EMPTY) {
                size_t to = niyah_train_hash(map->slots[i].key) & bigger.mask;
                while (bigger.slots[to].key != NIYAH_TRAIN_EMPTY) {
                    to = (to + 1U) & bigger.mask;
                }
                bigger.slots[to] = map->slots[i];
            }
        }
        bigger.used = map->used;
        free(map->slots);
        *map = bigger;
    }
    slot = niyah_train_hash(key) & map->mask;
    while (map->slots[slot].key != NIYAH_TRAIN_EMPTY) {
        if (map->slots[slot].key == key) {
            return &map->slots[slot];
        }
        slot = (slot + 1U) & map->mask;
    }
    map->slots[slot].key = key;
    map->slots[slot].count = 0U;
    map->slots[slot].occ_len = 0U;
    map->slots[slot].occ_cap = 0U;
    map->slots[slot].occ = NULL;
    map->used += 1U;
    return &map->slots[slot];
}

static int niyah_occ_push(NiyahPairStat *stat, uint32_t position)
{
    if (stat->occ_len == stat->occ_cap) {
        uint32_t grown;
        uint32_t *occ;
        if (stat->occ_cap > UINT32_MAX / 2U) {
            return 0;
        }
        grown = stat->occ_cap == 0U ? 4U : stat->occ_cap * 2U;
        occ = (uint32_t *)realloc(stat->occ, (size_t)grown * sizeof(uint32_t));
        if (occ == NULL) {
            return 0;
        }
        stat->occ = occ;
        stat->occ_cap = grown;
    }
    stat->occ[stat->occ_len++] = position;
    return 1;
}

/* Higher count first; on a tie the smaller key first. */
static int niyah_count_before(NiyahCountEntry a, NiyahCountEntry b)
{
    if (a.count != b.count) {
        return a.count > b.count;
    }
    return niyah_pair_key(a.left, a.right) < niyah_pair_key(b.left, b.right);
}

static int niyah_count_heap_push(NiyahCountHeap *heap, uint32_t left, uint32_t right, uint32_t count)
{
    size_t child;
    if (heap->count == heap->capacity) {
        size_t grown;
        NiyahCountEntry *items;
        if (heap->capacity > SIZE_MAX / 2U / sizeof(NiyahCountEntry)) {
            return 0;
        }
        grown = heap->capacity == 0U ? 1024U : heap->capacity * 2U;
        items = (NiyahCountEntry *)realloc(heap->items, grown * sizeof(NiyahCountEntry));
        if (items == NULL) {
            return 0;
        }
        heap->items = items;
        heap->capacity = grown;
    }
    child = heap->count++;
    heap->items[child].left = left;
    heap->items[child].right = right;
    heap->items[child].count = count;
    while (child > 0U) {
        const size_t parent = (child - 1U) / 2U;
        NiyahCountEntry tmp;
        if (!niyah_count_before(heap->items[child], heap->items[parent])) {
            break;
        }
        tmp = heap->items[parent];
        heap->items[parent] = heap->items[child];
        heap->items[child] = tmp;
        child = parent;
    }
    return 1;
}

static NiyahCountEntry niyah_count_heap_pop(NiyahCountHeap *heap)
{
    const NiyahCountEntry top = heap->items[0];
    size_t parent = 0U;
    heap->items[0] = heap->items[--heap->count];
    for (;;) {
        const size_t left = parent * 2U + 1U;
        const size_t right = left + 1U;
        size_t best = parent;
        NiyahCountEntry tmp;
        if (left < heap->count && niyah_count_before(heap->items[left], heap->items[best])) {
            best = left;
        }
        if (right < heap->count && niyah_count_before(heap->items[right], heap->items[best])) {
            best = right;
        }
        if (best == parent) {
            break;
        }
        tmp = heap->items[parent];
        heap->items[parent] = heap->items[best];
        heap->items[best] = tmp;
        parent = best;
    }
    return top;
}

static int niyah_u32_compare(const void *a, const void *b)
{
    const uint32_t lhs = *(const uint32_t *)a;
    const uint32_t rhs = *(const uint32_t *)b;
    return lhs < rhs ? -1 : (lhs > rhs ? 1 : 0);
}

/* Lowers a pair's count by one. A lowered count needs no heap entry: the old,
 * higher entry is found stale when popped and re-queued at the true count. */
static int niyah_pair_dec(NiyahPairMap *map, uint32_t left, uint32_t right)
{
    NiyahPairStat *stat = niyah_pair_map_find(map, niyah_pair_key(left, right));
    if (stat == NULL || stat->count == 0U) {
        return 0;
    }
    stat->count -= 1U;
    return 1;
}

static int niyah_pair_inc(NiyahPairMap *map, NiyahCountHeap *heap,
                          uint32_t left, uint32_t right, uint32_t position)
{
    NiyahPairStat *stat = niyah_pair_map_get(map, niyah_pair_key(left, right));
    if (stat == NULL || stat->count == UINT32_MAX || !niyah_occ_push(stat, position)) {
        return 0;
    }
    stat->count += 1U;
    return niyah_count_heap_push(heap, left, right, stat->count);
}

/* Returns 1 when training finished (merges added to tokenizer), 0 when it was
 * not attempted (tokenizer untouched), -1 when it stopped part way (out of
 * memory, or counts that disagree with a recount); the caller then discards
 * the tokenizer and runs the reference trainer. */
static int niyah_train_incremental(const uint8_t *corpus,
                                   size_t corpus_size,
                                   const NiyahTokenizerTrainConfig *config,
                                   NiyahTokenizer *tokenizer)
{
    NiyahPairMap map = {NULL, 0U, 0U};
    NiyahCountHeap heap = {NULL, 0U, 0U};
    uint32_t *tok = NULL;
    uint32_t *next = NULL;
    uint32_t *prev = NULL;
    size_t live = corpus_size;
    size_t i;
    int result = 0;

    if (corpus_size < 2U || corpus_size >= (size_t)NIYAH_TRAIN_NO_INDEX) {
        return 0;
    }
    tok = (uint32_t *)malloc(corpus_size * sizeof(uint32_t));
    next = (uint32_t *)malloc(corpus_size * sizeof(uint32_t));
    prev = (uint32_t *)malloc(corpus_size * sizeof(uint32_t));
    if (tok == NULL || next == NULL || prev == NULL || !niyah_pair_map_init(&map, 1U << 17U)) {
        goto done; /* result 0: nothing changed yet */
    }
    for (i = 0U; i < corpus_size; ++i) {
        tok[i] = (uint32_t)corpus[i];
        next[i] = i + 1U < corpus_size ? (uint32_t)(i + 1U) : NIYAH_TRAIN_NO_INDEX;
        prev[i] = i > 0U ? (uint32_t)(i - 1U) : NIYAH_TRAIN_NO_INDEX;
    }

    /* Count every byte pair once and record where it occurs. */
    for (i = 0U; i + 1U < corpus_size; ++i) {
        NiyahPairStat *stat = niyah_pair_map_get(&map, niyah_pair_key(tok[i], tok[i + 1U]));
        if (stat == NULL || !niyah_occ_push(stat, (uint32_t)i)) {
            goto done;
        }
        stat->count += 1U;
    }
    for (i = 0U; i <= map.mask; ++i) {
        const NiyahPairStat *stat = &map.slots[i];
        if (stat->key != NIYAH_TRAIN_EMPTY &&
            !niyah_count_heap_push(&heap, (uint32_t)(stat->key >> 32U),
                                   (uint32_t)(stat->key & UINT64_C(0xffffffff)), stat->count)) {
            goto done;
        }
    }

    result = -1; /* from here on the tokenizer may hold merges */
    while (tokenizer->vocab_size < tokenizer->vocab_capacity && live > 1U) {
        NiyahCountEntry best;
        NiyahPairStat *stat;
        uint32_t *occ;
        uint32_t occ_len;
        uint32_t left;
        uint32_t right;
        uint32_t output;
        uint32_t j;
        int found = 0;

        while (heap.count > 0U) {
            best = niyah_count_heap_pop(&heap);
            stat = niyah_pair_map_find(&map, niyah_pair_key(best.left, best.right));
            if (stat == NULL) {
                goto done;
            }
            if (stat->count == best.count) {
                found = 1;
                break;
            }
            if (stat->count > best.count) {
                goto done; /* every increase is queued, so this cannot happen */
            }
            if (stat->count > 0U &&
                !niyah_count_heap_push(&heap, best.left, best.right, stat->count)) {
                goto done;
            }
        }
        if (!found || best.count < config->min_pair_frequency) {
            break;
        }

        left = best.left;
        right = best.right;
        if (niyah_tokenizer_add_merge(tokenizer, left, right, &output) != NIYAH_OK) {
            goto done;
        }

        /* Take this pair's occurrence list out of the table: the table may
         * grow (and move) while the merge adds new pairs. */
        stat = niyah_pair_map_find(&map, niyah_pair_key(left, right));
        occ = stat->occ;
        occ_len = stat->occ_len;
        stat->occ = NULL;
        stat->occ_len = 0U;
        stat->occ_cap = 0U;
        qsort(occ, occ_len, sizeof(uint32_t), niyah_u32_compare);

        for (j = 0U; j < occ_len; ++j) {
            const uint32_t p = occ[j];
            uint32_t r;
            uint32_t a;
            uint32_t c;
            if (j > 0U && occ[j - 1U] == p) {
                continue;
            }
            r = next[p];
            if (tok[p] != left || r == NIYAH_TRAIN_NO_INDEX || tok[r] != right) {
                continue; /* stale, or overlaps an occurrence just merged */
            }
            a = prev[p];
            c = next[r];
            if ((a != NIYAH_TRAIN_NO_INDEX && !niyah_pair_dec(&map, tok[a], left)) ||
                !niyah_pair_dec(&map, left, right) ||
                (c != NIYAH_TRAIN_NO_INDEX && !niyah_pair_dec(&map, right, tok[c]))) {
                free(occ);
                goto done;
            }
            tok[p] = output;
            tok[r] = NIYAH_TRAIN_DEAD;
            next[p] = c;
            if (c != NIYAH_TRAIN_NO_INDEX) {
                prev[c] = p;
            }
            live -= 1U;
            if ((a != NIYAH_TRAIN_NO_INDEX && !niyah_pair_inc(&map, &heap, tok[a], output, a)) ||
                (c != NIYAH_TRAIN_NO_INDEX && !niyah_pair_inc(&map, &heap, output, tok[c], p))) {
                free(occ);
                goto done;
            }
        }
        free(occ);
        stat = niyah_pair_map_find(&map, niyah_pair_key(left, right));
        if (stat == NULL || stat->count != 0U) {
            goto done; /* a recount would show no occurrence left */
        }
    }
    result = 1;

done:
    free(heap.items);
    niyah_pair_map_free(&map);
    free(prev);
    free(next);
    free(tok);
    return result;
}

NiyahStatus niyah_tokenizer_train(const uint8_t *corpus,
                                  size_t corpus_size,
                                  const NiyahTokenizerTrainConfig *config,
                                  NiyahTokenizer **out_tokenizer)
{
    NiyahTokenizer *tokenizer = NULL;
    uint32_t *tokens = NULL;
    size_t token_bytes = 0U;
    size_t token_count;
    size_t i;
    NiyahStatus status;

    if (corpus == NULL || corpus_size == 0U || config == NULL || out_tokenizer == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    *out_tokenizer = NULL;
    if (config->target_vocab_size < NIYAH_TOKENIZER_BASE_VOCAB_SIZE ||
        config->min_pair_frequency == 0U) {
        return NIYAH_ERR_INVALID_CONFIG;
    }
    if (!niyah_size_mul_ok(corpus_size, sizeof(uint32_t), &token_bytes)) {
        return NIYAH_ERR_OVERFLOW;
    }

    status = niyah_tokenizer_alloc_base(config->target_vocab_size, &tokenizer);
    if (status != NIYAH_OK) {
        return status;
    }

    {
        const int fast = niyah_train_incremental(corpus, corpus_size, config, tokenizer);
        if (fast == 1) {
            *out_tokenizer = tokenizer;
            return NIYAH_OK;
        }
        if (fast < 0) {
            /* Start the reference trainer from a clean tokenizer. */
            niyah_tokenizer_destroy(tokenizer);
            tokenizer = NULL;
            status = niyah_tokenizer_alloc_base(config->target_vocab_size, &tokenizer);
            if (status != NIYAH_OK) {
                return status;
            }
        }
    }

    tokens = (uint32_t *)malloc(token_bytes);
    if (tokens == NULL) {
        niyah_tokenizer_destroy(tokenizer);
        return NIYAH_ERR_OUT_OF_MEMORY;
    }
    for (i = 0U; i < corpus_size; ++i) {
        tokens[i] = (uint32_t)corpus[i];
    }
    token_count = corpus_size;

    while (tokenizer->vocab_size < tokenizer->vocab_capacity && token_count > 1U) {
        uint64_t *pairs;
        size_t pair_count = token_count - 1U;
        size_t pair_bytes = 0U;
        uint64_t best_key = 0U;
        size_t best_frequency = 0U;
        size_t run_start;
        uint32_t left;
        uint32_t right;
        uint32_t output;

        if (!niyah_size_mul_ok(pair_count, sizeof(uint64_t), &pair_bytes)) {
            status = NIYAH_ERR_OVERFLOW;
            goto fail;
        }
        pairs = (uint64_t *)malloc(pair_bytes);
        if (pairs == NULL) {
            status = NIYAH_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        for (i = 0U; i < pair_count; ++i) {
            pairs[i] = niyah_pair_key(tokens[i], tokens[i + 1U]);
        }
        qsort(pairs, pair_count, sizeof(uint64_t), niyah_u64_compare);

        run_start = 0U;
        while (run_start < pair_count) {
            size_t run_end = run_start + 1U;
            size_t frequency;
            while (run_end < pair_count && pairs[run_end] == pairs[run_start]) {
                run_end += 1U;
            }
            frequency = run_end - run_start;
            if (frequency > best_frequency) {
                best_frequency = frequency;
                best_key = pairs[run_start];
            }
            run_start = run_end;
        }
        free(pairs);

        if (best_frequency < (size_t)config->min_pair_frequency) {
            break;
        }

        left = (uint32_t)(best_key >> 32U);
        right = (uint32_t)(best_key & UINT64_C(0xffffffff));
        status = niyah_tokenizer_add_merge(tokenizer, left, right, &output);
        if (status != NIYAH_OK) {
            goto fail;
        }
        niyah_apply_merge(tokens, &token_count, left, right, output);
    }

    free(tokens);
    *out_tokenizer = tokenizer;
    return NIYAH_OK;

fail:
    free(tokens);
    niyah_tokenizer_destroy(tokenizer);
    return status;
}

void niyah_tokenizer_destroy(NiyahTokenizer *tokenizer)
{
    size_t i;
    if (tokenizer == NULL) {
        return;
    }
    if (tokenizer->vocab != NULL) {
        for (i = 0U; i < tokenizer->vocab_size; ++i) {
            free(tokenizer->vocab[i].data);
        }
    }
    free(tokenizer->merges);
    free(tokenizer->vocab);
    free(tokenizer);
}

size_t niyah_tokenizer_vocab_size(const NiyahTokenizer *tokenizer)
{
    return tokenizer == NULL ? 0U : tokenizer->vocab_size;
}

size_t niyah_tokenizer_merge_count(const NiyahTokenizer *tokenizer)
{
    return tokenizer == NULL ? 0U : tokenizer->merge_count;
}

NiyahStatus niyah_tokenizer_merge_at(const NiyahTokenizer *tokenizer,
                                     size_t merge_index,
                                     uint32_t *left_token,
                                     uint32_t *right_token,
                                     uint32_t *output_token)
{
    const NiyahMerge *merge;
    if (tokenizer == NULL || left_token == NULL || right_token == NULL ||
        output_token == NULL || merge_index >= tokenizer->merge_count) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    merge = &tokenizer->merges[merge_index];
    *left_token = merge->left;
    *right_token = merge->right;
    *output_token = merge->output;
    return NIYAH_OK;
}


_Static_assert(CHAR_BIT == 8, "tokenizer v1 requires 8-bit bytes");

#define NIYAH_TOKENIZER_FILE_VERSION UINT32_C(1)
#define NIYAH_TOKENIZER_FILE_FLAGS UINT32_C(0)
#define NIYAH_TOKENIZER_FILE_RESERVED UINT32_C(0)
#define NIYAH_TOKENIZER_CHECKSUM_CRC32 UINT32_C(1)

static const unsigned char NIYAH_TOKENIZER_MAGIC[8] = {
    'N', 'I', 'Y', 'A', 'H', 'T', 'O', 'K'
};

typedef struct NiyahTokenizerCrc32 {
    uint32_t value;
    uint32_t table[256];
} NiyahTokenizerCrc32;

static FILE *niyah_tokenizer_fopen(const char *path, const char *mode)
{
    return niyah_file_open(path, mode);
}

static void niyah_tok_store_u32_le(unsigned char out[4], uint32_t value)
{
    out[0] = (unsigned char)(value & UINT32_C(0xff));
    out[1] = (unsigned char)((value >> 8) & UINT32_C(0xff));
    out[2] = (unsigned char)((value >> 16) & UINT32_C(0xff));
    out[3] = (unsigned char)((value >> 24) & UINT32_C(0xff));
}

static uint32_t niyah_tok_load_u32_le(const unsigned char in[4])
{
    return ((uint32_t)in[0]) |
           ((uint32_t)in[1] << 8) |
           ((uint32_t)in[2] << 16) |
           ((uint32_t)in[3] << 24);
}

static void niyah_tok_crc_init(NiyahTokenizerCrc32 *crc)
{
    uint32_t i;

    for (i = 0U; i < UINT32_C(256); ++i) {
        uint32_t c = i;
        unsigned bit;

        for (bit = 0U; bit < 8U; ++bit) {
            c = (c & UINT32_C(1)) != 0U
                ? UINT32_C(0xedb88320) ^ (c >> 1)
                : c >> 1;
        }
        crc->table[i] = c;
    }
    crc->value = UINT32_C(0xffffffff);
}

static void niyah_tok_crc_update(NiyahTokenizerCrc32 *crc,
                                 const unsigned char *data,
                                 size_t size)
{
    size_t i;

    for (i = 0U; i < size; ++i) {
        const uint32_t index =
            (crc->value ^ (uint32_t)data[i]) & UINT32_C(0xff);
        crc->value = crc->table[index] ^ (crc->value >> 8);
    }
}

static uint32_t niyah_tok_crc_final(const NiyahTokenizerCrc32 *crc)
{
    return crc->value ^ UINT32_C(0xffffffff);
}

static NiyahStatus niyah_tok_write(FILE *file,
                                   const void *data,
                                   size_t size,
                                   NiyahTokenizerCrc32 *crc)
{
    if (size != 0U && fwrite(data, 1U, size, file) != size) {
        return NIYAH_ERR_IO;
    }
    if (crc != NULL && size != 0U) {
        niyah_tok_crc_update(crc,
                             (const unsigned char *)data,
                             size);
    }
    return NIYAH_OK;
}

static NiyahStatus niyah_tok_write_u32(FILE *file,
                                       NiyahTokenizerCrc32 *crc,
                                       uint32_t value)
{
    unsigned char b[4];
    niyah_tok_store_u32_le(b, value);
    return niyah_tok_write(file, b, sizeof(b), crc);
}

static NiyahStatus niyah_tok_read(FILE *file,
                                  void *data,
                                  size_t size,
                                  NiyahTokenizerCrc32 *crc)
{
    const size_t got = fread(data, 1U, size, file);

    if (got != 0U && crc != NULL) {
        niyah_tok_crc_update(crc,
                             (const unsigned char *)data,
                             got);
    }

    if (got != size) {
        return ferror(file) != 0
            ? NIYAH_ERR_IO
            : NIYAH_ERR_CORRUPT_DATA;
    }
    return NIYAH_OK;
}

static NiyahStatus niyah_tok_validate(const NiyahTokenizer *tokenizer)
{
    size_t i;

    if (tokenizer == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    if (tokenizer->vocab == NULL ||
        !((tokenizer->version == 1U &&
           tokenizer->base_vocab == NIYAH_TOKENIZER_BASE_VOCAB_SIZE) ||
          (tokenizer->version == 2U &&
           tokenizer->base_vocab == NIYAH_TOKENIZER_V2_BASE_VOCAB_SIZE)) ||
        tokenizer->vocab_size <
            (size_t)tokenizer->base_vocab ||
        tokenizer->vocab_size > (size_t)UINT32_MAX ||
        tokenizer->merge_count !=
            tokenizer->vocab_size -
            (size_t)tokenizer->base_vocab ||
        tokenizer->vocab_capacity < tokenizer->vocab_size ||
        tokenizer->merge_capacity < tokenizer->merge_count ||
        (tokenizer->merge_count != 0U &&
         tokenizer->merges == NULL)) {
        return NIYAH_ERR_INVALID_CONFIG;
    }

    for (i = 0U; i < tokenizer->merge_count; ++i) {
        const NiyahMerge *m = &tokenizer->merges[i];
        const uint32_t expected =
            tokenizer->base_vocab + (uint32_t)i;
        if (m->output != expected ||
            m->left >= expected ||
            m->right >= expected ||
            niyah_tok_is_special(tokenizer->base_vocab, m->left) ||
            niyah_tok_is_special(tokenizer->base_vocab, m->right)) {
            return NIYAH_ERR_INVALID_CONFIG;
        }
    }

    return NIYAH_OK;
}


NiyahStatus niyah_tokenizer_identity_sha256(
    const NiyahTokenizer *tokenizer,
    uint8_t out_identity[NIYAH_TOKENIZER_IDENTITY_SHA256_SIZE])
{
    static const unsigned char domain[] = {
        'N','I','Y','A','H','-','T','O','K','E','N','I','Z','E','R','-','V','1'
    };
    NiyahSha256 sha;
    unsigned char u32[4];
    size_t i;
    NiyahStatus status;

    if (tokenizer == NULL || out_identity == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    status = niyah_tok_validate(tokenizer);
    if (status != NIYAH_OK) {
        return status;
    }

    niyah_sha256_init(&sha);
    if (tokenizer->version == 2U) {
        static const unsigned char domain2[] = {
            'N','I','Y','A','H','-','T','O','K','E','N','I','Z','E','R','-','V','2'
        };
        if (!niyah_sha256_update(&sha, domain2, sizeof(domain2))) {
            return NIYAH_ERR_OVERFLOW;
        }
        niyah_tok_store_u32_le(u32, tokenizer->flags);
        if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;
        niyah_tok_store_u32_le(u32, NIYAH_TOKENIZER_V2_RULES);
        if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;
    } else if (!niyah_sha256_update(&sha, domain, sizeof(domain))) {
        return NIYAH_ERR_OVERFLOW;
    }

    niyah_tok_store_u32_le(u32, tokenizer->base_vocab);
    if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;

    niyah_tok_store_u32_le(u32, (uint32_t)tokenizer->vocab_size);
    if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;

    niyah_tok_store_u32_le(u32, (uint32_t)tokenizer->merge_count);
    if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;

    for (i = 0U; i < tokenizer->merge_count; ++i) {
        const NiyahMerge *merge = &tokenizer->merges[i];

        niyah_tok_store_u32_le(u32, merge->left);
        if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;

        niyah_tok_store_u32_le(u32, merge->right);
        if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;

        niyah_tok_store_u32_le(u32, merge->output);
        if (!niyah_sha256_update(&sha, u32, sizeof(u32))) return NIYAH_ERR_OVERFLOW;
    }

    niyah_sha256_final(&sha, out_identity);
    return NIYAH_OK;
}

NiyahStatus niyah_tokenizer_save(const NiyahTokenizer *tokenizer,
                                 const char *path)
{
    FILE *file;
    NiyahTokenizerCrc32 crc;
    unsigned char footer[8];
    NiyahStatus status;
    size_t i;
    NiyahPublication stage = {0};

    if (path == NULL || path[0] == '\0') {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    status = niyah_tok_validate(tokenizer);
    if (status != NIYAH_OK) {
        return status;
    }

    file = niyah_atomic_open(path, &stage);
    if (file == NULL) {
        return NIYAH_ERR_IO;
    }

    niyah_tok_crc_init(&crc);

    status = niyah_tok_write(
        file,
        NIYAH_TOKENIZER_MAGIC,
        sizeof(NIYAH_TOKENIZER_MAGIC),
        &crc);

    if (status == NIYAH_OK)
        status = niyah_tok_write_u32(
            file, &crc, tokenizer->version);

    if (status == NIYAH_OK)
        status = niyah_tok_write_u32(
            file, &crc, tokenizer->flags);

    if (status == NIYAH_OK)
        status = niyah_tok_write_u32(
            file, &crc, tokenizer->base_vocab);

    if (status == NIYAH_OK)
        status = niyah_tok_write_u32(
            file, &crc, (uint32_t)tokenizer->vocab_size);

    if (status == NIYAH_OK)
        status = niyah_tok_write_u32(
            file, &crc, (uint32_t)tokenizer->merge_count);

    if (status == NIYAH_OK)
        status = niyah_tok_write_u32(
            file, &crc,
            tokenizer->version == 2U ? NIYAH_TOKENIZER_V2_RULES
                                     : NIYAH_TOKENIZER_FILE_RESERVED);

    for (i = 0U;
         status == NIYAH_OK && i < tokenizer->merge_count;
         ++i) {
        const NiyahMerge *m = &tokenizer->merges[i];

        status = niyah_tok_write_u32(file, &crc, m->left);
        if (status == NIYAH_OK)
            status = niyah_tok_write_u32(file, &crc, m->right);
        if (status == NIYAH_OK)
            status = niyah_tok_write_u32(file, &crc, m->output);
    }

    if (status == NIYAH_OK) {
        niyah_tok_store_u32_le(
            footer + 0U,
            NIYAH_TOKENIZER_CHECKSUM_CRC32);
        niyah_tok_store_u32_le(
            footer + 4U,
            niyah_tok_crc_final(&crc));

        status = niyah_tok_write(
            file, footer, sizeof(footer), NULL);
    }

    if (status == NIYAH_OK && fflush(file) != 0) {
        status = NIYAH_ERR_IO;
    }

    return niyah_atomic_finish(file, &stage, path, status);
}

NiyahStatus niyah_tokenizer_load(const char *path,
                                 NiyahTokenizer **out_tokenizer)
{
    FILE *file = NULL;
    NiyahTokenizer *tokenizer = NULL;
    NiyahTokenizerCrc32 crc;
    unsigned char header[32];
    unsigned char triple[12];
    unsigned char footer[8];
    unsigned char extra;
    uint32_t version;
    uint32_t flags;
    uint32_t base_vocab;
    uint32_t vocab_size;
    uint32_t merge_count;
    uint32_t reserved;
    NiyahStatus status;
    size_t i;
    int close_result;

    if (path == NULL ||
        path[0] == '\0' ||
        out_tokenizer == NULL) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    *out_tokenizer = NULL;

    file = niyah_tokenizer_fopen(path, "rb");
    if (file == NULL) {
        return NIYAH_ERR_IO;
    }

    niyah_tok_crc_init(&crc);

    status = niyah_tok_read(
        file, header, sizeof(header), &crc);

    if (status != NIYAH_OK) {
        goto done;
    }

    if (memcmp(header,
               NIYAH_TOKENIZER_MAGIC,
               sizeof(NIYAH_TOKENIZER_MAGIC)) != 0) {
        status = NIYAH_ERR_CORRUPT_DATA;
        goto done;
    }

    version = niyah_tok_load_u32_le(header + 8U);
    flags = niyah_tok_load_u32_le(header + 12U);
    base_vocab = niyah_tok_load_u32_le(header + 16U);
    vocab_size = niyah_tok_load_u32_le(header + 20U);
    merge_count = niyah_tok_load_u32_le(header + 24U);
    reserved = niyah_tok_load_u32_le(header + 28U);

    if (version != NIYAH_TOKENIZER_FILE_VERSION && version != UINT32_C(2)) {
        status = NIYAH_ERR_UNSUPPORTED_VERSION;
        goto done;
    }

    if ((version == NIYAH_TOKENIZER_FILE_VERSION &&
         (flags != NIYAH_TOKENIZER_FILE_FLAGS ||
          reserved != NIYAH_TOKENIZER_FILE_RESERVED ||
          base_vocab != NIYAH_TOKENIZER_BASE_VOCAB_SIZE)) ||
        (version == UINT32_C(2) &&
         ((flags & ~NIYAH_TOKENIZER_V2_KNOWN_FLAGS) != 0U ||
          reserved != NIYAH_TOKENIZER_V2_RULES ||
          base_vocab != NIYAH_TOKENIZER_V2_BASE_VOCAB_SIZE)) ||
        vocab_size < base_vocab ||
        merge_count != vocab_size - base_vocab) {
        status = NIYAH_ERR_CORRUPT_DATA;
        goto done;
    }

    {
        /* Size the file before trusting its counts, so a damaged or hostile
         * header cannot make us allocate gigabytes. */
        const unsigned long long expected =
            32ULL + 12ULL * (unsigned long long)merge_count + 8ULL;
        long end;
        if (fseek(file, 0L, SEEK_END) != 0 || (end = ftell(file)) < 0L ||
            (unsigned long long)end != expected ||
            fseek(file, 32L, SEEK_SET) != 0) {
            status = NIYAH_ERR_CORRUPT_DATA;
            goto done;
        }
    }
    status = niyah_tokenizer_alloc_internal(
        vocab_size, base_vocab, &tokenizer);
    if (status == NIYAH_OK) {
        tokenizer->version = version;
        tokenizer->flags = flags;
    }
    if (status != NIYAH_OK) {
        goto done;
    }

    for (i = 0U; i < (size_t)merge_count; ++i) {
        uint32_t left;
        uint32_t right;
        uint32_t output;
        uint32_t created;
        const uint32_t expected =
            base_vocab + (uint32_t)i;
        status = niyah_tok_read(
            file, triple, sizeof(triple), &crc);
        if (status != NIYAH_OK) {
            goto done;
        }

        left = niyah_tok_load_u32_le(triple + 0U);
        right = niyah_tok_load_u32_le(triple + 4U);
        output = niyah_tok_load_u32_le(triple + 8U);

        if (output != expected ||
            left >= expected ||
            right >= expected ||
            niyah_tok_is_special(base_vocab, left) ||
            niyah_tok_is_special(base_vocab, right)) {
            status = NIYAH_ERR_CORRUPT_DATA;
            goto done;
        }

        status = niyah_tokenizer_add_merge(
            tokenizer, left, right, &created);

        if (status != NIYAH_OK) {
            goto done;
        }

        if (created != output) {
            status = NIYAH_ERR_CORRUPT_DATA;
            goto done;
        }
    }

    status = niyah_tok_read(
        file, footer, sizeof(footer), NULL);

    if (status != NIYAH_OK) {
        goto done;
    }

    if (niyah_tok_load_u32_le(footer + 0U) !=
            NIYAH_TOKENIZER_CHECKSUM_CRC32 ||
        niyah_tok_load_u32_le(footer + 4U) !=
            niyah_tok_crc_final(&crc)) {
        status = NIYAH_ERR_CORRUPT_DATA;
        goto done;
    }

    if (fread(&extra, 1U, 1U, file) != 0U) {
        status = NIYAH_ERR_CORRUPT_DATA;
        goto done;
    }

    if (ferror(file) != 0) {
        status = NIYAH_ERR_IO;
        goto done;
    }

done:
    close_result = fclose(file);

    if (status == NIYAH_OK && close_result != 0) {
        status = NIYAH_ERR_IO;
    }

    if (status != NIYAH_OK) {
        niyah_tokenizer_destroy(tokenizer);
        return status;
    }

    *out_tokenizer = tokenizer;
    return NIYAH_OK;
}

/* Ranked encoder.
 *
 * The reference encoder applies merge 0 to the whole input, then merge 1, and
 * so on: O(merges * bytes). This one keeps the tokens in a linked list and a
 * min-heap of (rank, position) pairs and always merges the lowest-ranked pair,
 * leftmost first: O(bytes * log bytes).
 *
 * It produces the same tokens. A merge's output id is 258 + its rank, and a
 * merge's inputs are always smaller ids than its output, so any pair that
 * contains the output of merge r belongs to a merge ranked above r. Merging
 * rank r therefore never creates another rank-r pair: the rank-r pairs are
 * fixed when rank r starts, and taking them leftmost first, skipping the one
 * that overlaps a pair just merged, is exactly the reference pass. */

#define NIYAH_RANKED_ENCODE_MAX_BYTES ((size_t)64U * 1024U * 1024U)
#define NIYAH_NO_INDEX UINT32_MAX
#define NIYAH_DEAD_TOKEN UINT32_MAX
#define NIYAH_EMPTY_KEY UINT64_MAX

typedef struct NiyahRankEntry {
    uint32_t rank;
    uint32_t position;
} NiyahRankEntry;

typedef struct NiyahRankTable {
    uint64_t *keys;
    uint32_t *ranks;
    size_t mask;
} NiyahRankTable;

typedef struct NiyahRankHeap {
    NiyahRankEntry *items;
    size_t count;
    size_t capacity;
} NiyahRankHeap;

static size_t niyah_pair_hash(uint64_t key)
{
    key ^= key >> 33U;
    key *= UINT64_C(0xff51afd7ed558ccd);
    key ^= key >> 33U;
    return (size_t)key;
}

static int niyah_rank_table_build(const NiyahTokenizer *tokenizer, NiyahRankTable *table)
{
    size_t slots = 16U;
    size_t i;
    while (slots < tokenizer->merge_count * 2U) {
        if (slots > SIZE_MAX / 4U / sizeof(uint64_t)) {
            return 0;
        }
        slots *= 2U;
    }
    table->keys = (uint64_t *)malloc(slots * sizeof(uint64_t));
    table->ranks = (uint32_t *)malloc(slots * sizeof(uint32_t));
    if (table->keys == NULL || table->ranks == NULL) {
        free(table->keys);
        free(table->ranks);
        table->keys = NULL;
        table->ranks = NULL;
        return 0;
    }
    for (i = 0U; i < slots; ++i) {
        table->keys[i] = NIYAH_EMPTY_KEY;
    }
    table->mask = slots - 1U;
    for (i = 0U; i < tokenizer->merge_count; ++i) {
        const uint64_t key = niyah_pair_key(tokenizer->merges[i].left, tokenizer->merges[i].right);
        size_t slot = niyah_pair_hash(key) & table->mask;
        while (table->keys[slot] != NIYAH_EMPTY_KEY && table->keys[slot] != key) {
            slot = (slot + 1U) & table->mask;
        }
        if (table->keys[slot] == NIYAH_EMPTY_KEY) {
            /* Keep the first (lowest) rank if a pair ever repeats. */
            table->keys[slot] = key;
            table->ranks[slot] = (uint32_t)i;
        }
    }
    return 1;
}

static int niyah_rank_lookup(const NiyahRankTable *table, uint32_t left, uint32_t right, uint32_t *rank)
{
    const uint64_t key = niyah_pair_key(left, right);
    size_t slot = niyah_pair_hash(key) & table->mask;
    while (table->keys[slot] != NIYAH_EMPTY_KEY) {
        if (table->keys[slot] == key) {
            *rank = table->ranks[slot];
            return 1;
        }
        slot = (slot + 1U) & table->mask;
    }
    return 0;
}

static int niyah_rank_less(NiyahRankEntry a, NiyahRankEntry b)
{
    return a.rank < b.rank || (a.rank == b.rank && a.position < b.position);
}

static int niyah_heap_push(NiyahRankHeap *heap, uint32_t rank, uint32_t position)
{
    size_t child;
    if (heap->count == heap->capacity) {
        size_t grown;
        NiyahRankEntry *items;
        if (heap->capacity > SIZE_MAX / 2U / sizeof(NiyahRankEntry)) {
            return 0;
        }
        grown = heap->capacity * 2U;
        items = (NiyahRankEntry *)realloc(heap->items, grown * sizeof(NiyahRankEntry));
        if (items == NULL) {
            return 0;
        }
        heap->items = items;
        heap->capacity = grown;
    }
    child = heap->count++;
    heap->items[child].rank = rank;
    heap->items[child].position = position;
    while (child > 0U) {
        const size_t parent = (child - 1U) / 2U;
        NiyahRankEntry tmp;
        if (!niyah_rank_less(heap->items[child], heap->items[parent])) {
            break;
        }
        tmp = heap->items[parent];
        heap->items[parent] = heap->items[child];
        heap->items[child] = tmp;
        child = parent;
    }
    return 1;
}

static NiyahRankEntry niyah_heap_pop(NiyahRankHeap *heap)
{
    const NiyahRankEntry top = heap->items[0];
    size_t parent = 0U;
    heap->items[0] = heap->items[--heap->count];
    for (;;) {
        const size_t left = parent * 2U + 1U;
        const size_t right = left + 1U;
        size_t smallest = parent;
        NiyahRankEntry tmp;
        if (left < heap->count && niyah_rank_less(heap->items[left], heap->items[smallest])) {
            smallest = left;
        }
        if (right < heap->count && niyah_rank_less(heap->items[right], heap->items[smallest])) {
            smallest = right;
        }
        if (smallest == parent) {
            break;
        }
        tmp = heap->items[parent];
        heap->items[parent] = heap->items[smallest];
        heap->items[smallest] = tmp;
        parent = smallest;
    }
    return top;
}

/* Returns 1 and rewrites tokens/count on success; returns 0 without touching
 * them when the input is too large for this path or memory runs out. */
static int niyah_encode_ranked(const NiyahTokenizer *tokenizer, uint32_t *tokens, size_t *count)
{
    const size_t n = *count;
    NiyahRankTable table = {NULL, NULL, 0U};
    NiyahRankHeap heap = {NULL, 0U, 0U};
    uint32_t *next = NULL;
    uint32_t *prev = NULL;
    uint32_t *tok = NULL;
    size_t i;
    size_t write;
    uint32_t at;
    int ok = 0;

    if (tokenizer->merge_count == 0U || n < 2U) {
        return 1;
    }
    if (n > NIYAH_RANKED_ENCODE_MAX_BYTES || n >= (size_t)NIYAH_NO_INDEX) {
        return 0;
    }
    if (!niyah_rank_table_build(tokenizer, &table)) {
        return 0;
    }
    next = (uint32_t *)malloc(n * sizeof(uint32_t));
    prev = (uint32_t *)malloc(n * sizeof(uint32_t));
    tok = (uint32_t *)malloc(n * sizeof(uint32_t));
    heap.capacity = n;
    heap.items = (NiyahRankEntry *)malloc(heap.capacity * sizeof(NiyahRankEntry));
    if (next == NULL || prev == NULL || tok == NULL || heap.items == NULL) {
        goto done;
    }
    for (i = 0U; i < n; ++i) {
        tok[i] = tokens[i];
        next[i] = i + 1U < n ? (uint32_t)(i + 1U) : NIYAH_NO_INDEX;
        prev[i] = i > 0U ? (uint32_t)(i - 1U) : NIYAH_NO_INDEX;
    }
    for (i = 0U; i + 1U < n; ++i) {
        uint32_t rank;
        if (niyah_rank_lookup(&table, tok[i], tok[i + 1U], &rank) &&
            !niyah_heap_push(&heap, rank, (uint32_t)i)) {
            goto done;
        }
    }
    while (heap.count > 0U) {
        const NiyahRankEntry top = niyah_heap_pop(&heap);
        const uint32_t pos = top.position;
        const uint32_t right = next[pos];
        uint32_t rank;
        if (tok[pos] == NIYAH_DEAD_TOKEN || right == NIYAH_NO_INDEX ||
            !niyah_rank_lookup(&table, tok[pos], tok[right], &rank) || rank != top.rank) {
            continue; /* stale: this pair changed after it was queued */
        }
        tok[pos] = tokenizer->merges[rank].output;
        next[pos] = next[right];
        if (next[right] != NIYAH_NO_INDEX) {
            prev[next[right]] = pos;
        }
        tok[right] = NIYAH_DEAD_TOKEN;
        if (prev[pos] != NIYAH_NO_INDEX &&
            niyah_rank_lookup(&table, tok[prev[pos]], tok[pos], &rank) &&
            !niyah_heap_push(&heap, rank, prev[pos])) {
            goto done;
        }
        if (next[pos] != NIYAH_NO_INDEX &&
            niyah_rank_lookup(&table, tok[pos], tok[next[pos]], &rank) &&
            !niyah_heap_push(&heap, rank, pos)) {
            goto done;
        }
    }
    write = 0U;
    for (at = 0U; at != NIYAH_NO_INDEX; at = next[at]) {
        tokens[write++] = tok[at];
    }
    *count = write;
    ok = 1;
done:
    free(heap.items);
    free(tok);
    free(prev);
    free(next);
    free(table.keys);
    free(table.ranks);
    return ok;
}

NiyahStatus niyah_tokenizer_encode(const NiyahTokenizer *tokenizer,
                                   const uint8_t *input,
                                   size_t input_size,
                                   uint32_t *output_tokens,
                                   size_t output_capacity,
                                   size_t *output_count)
{
    uint32_t *work = NULL;
    size_t work_bytes = 0U;
    size_t count;
    size_t i;

    if (tokenizer == NULL || output_count == NULL || (input == NULL && input_size != 0U)) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    if (output_tokens == NULL && output_capacity != 0U) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    if (tokenizer->version == 2U) {
        return niyah_tokenizer_v2_encode(tokenizer, input, input_size,
                                         output_tokens, output_capacity,
                                         output_count);
    }
    if (input_size == 0U) {
        *output_count = 0U;
        return NIYAH_OK;
    }
    if (!niyah_size_mul_ok(input_size, sizeof(uint32_t), &work_bytes)) {
        return NIYAH_ERR_OVERFLOW;
    }
    work = (uint32_t *)malloc(work_bytes);
    if (work == NULL) {
        return NIYAH_ERR_OUT_OF_MEMORY;
    }
    for (i = 0U; i < input_size; ++i) {
        work[i] = (uint32_t)input[i];
    }
    count = input_size;
    if (!niyah_encode_ranked(tokenizer, work, &count)) {
        /* Too large for the ranked path, or out of memory for it: apply the
         * merges one pass at a time. Both paths give the same tokens. */
        for (i = 0U; i < tokenizer->merge_count; ++i) {
            const NiyahMerge *merge = &tokenizer->merges[i];
            niyah_apply_merge(work, &count, merge->left, merge->right, merge->output);
        }
    }

    *output_count = count;
    if (output_tokens == NULL) {
        free(work);
        return output_capacity == 0U ? NIYAH_OK : NIYAH_ERR_INVALID_ARGUMENT;
    }
    if (output_capacity < count) {
        free(work);
        return NIYAH_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(output_tokens, work, count * sizeof(uint32_t));
    free(work);
    return NIYAH_OK;
}

NiyahStatus niyah_tokenizer_decode(const NiyahTokenizer *tokenizer,
                                   const uint32_t *tokens,
                                   size_t token_count,
                                   uint8_t *output_bytes,
                                   size_t output_capacity,
                                   size_t *output_size)
{
    size_t required = 0U;
    size_t cursor = 0U;
    size_t i;

    if (tokenizer == NULL || output_size == NULL || (tokens == NULL && token_count != 0U)) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }
    if (output_bytes == NULL && output_capacity != 0U) {
        return NIYAH_ERR_INVALID_ARGUMENT;
    }

    for (i = 0U; i < token_count; ++i) {
        const uint32_t token = tokens[i];
        if (niyah_tok_is_special(tokenizer->base_vocab, token)) {
            continue;
        }
        if ((size_t)token >= tokenizer->vocab_size) {
            return NIYAH_ERR_INVALID_ARGUMENT;
        }
        if (!niyah_size_add_ok(required, tokenizer->vocab[token].length, &required)) {
            return NIYAH_ERR_OVERFLOW;
        }
    }

    *output_size = required;
    if (output_bytes == NULL) {
        return output_capacity == 0U ? NIYAH_OK : NIYAH_ERR_INVALID_ARGUMENT;
    }
    if (output_capacity < required) {
        return NIYAH_ERR_BUFFER_TOO_SMALL;
    }

    for (i = 0U; i < token_count; ++i) {
        const uint32_t token = tokens[i];
        const NiyahTokenBytes *token_bytes;
        if (niyah_tok_is_special(tokenizer->base_vocab, token)) {
            continue;
        }
        token_bytes = &tokenizer->vocab[token];
        memcpy(output_bytes + cursor, token_bytes->data, token_bytes->length);
        cursor += token_bytes->length;
    }
    return NIYAH_OK;
}
