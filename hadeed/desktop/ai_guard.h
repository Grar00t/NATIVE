/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * Stops a generation that repeats itself, and decides how much of its text
 * to show. The stop rule and its constants are Niyah's generator's
 * (engine/include/niyah/shared_guard.h, set in engine/src/niyah_generate.c),
 * written again here so the kernel stays MIT:
 *   - the same token 8 times in a row          -> SINGLE_TOKEN_LOOP
 *   - a block of 2..8 tokens 4 times in a row  -> MULTI_TOKEN_LOOP
 * Only generated tokens are counted, never the prompt. The end token is not
 * fed to the guard (the caller stops on it first, as Niyah does).
 * No floating point, no C library, no allocation. */
#ifndef HADEED_AI_GUARD_H
#define HADEED_AI_GUARD_H

#include <stddef.h>

#define AI_SAME_LIMIT 8U /* Niyah: gc.same_limit */
#define AI_MAX_PERIOD 8U /* Niyah: gc.max_period */
#define AI_CYCLES 4U     /* Niyah: gc.cycles */
#define AI_GUARD_RING 32U

enum ai_stop {
    AI_STOP_NONE, AI_STOP_EOS, AI_STOP_MAX_TOKENS, AI_STOP_SINGLE_TOKEN_LOOP,
    AI_STOP_MULTI_TOKEN_LOOP, AI_STOP_CONTEXT_FULL,
};

struct ai_guard {
    int ring[AI_GUARD_RING], last;
    unsigned next, used, same_run, generated, max_tokens, period;
    enum ai_stop stop;
};

static inline void ai_guard_init(struct ai_guard *g, unsigned max_tokens)
{
    for (unsigned i = 0; i < AI_GUARD_RING; ++i) g->ring[i] = 0;
    g->last = 0;
    g->next = g->used = g->same_run = g->generated = g->period = 0;
    g->max_tokens = max_tokens;
    g->stop = max_tokens ? AI_STOP_NONE : AI_STOP_MAX_TOKENS;
}

/* The token `back` places before the newest (0 = newest). */
static inline int ai_guard_back(const struct ai_guard *g, unsigned back)
{
    return g->ring[(g->next + AI_GUARD_RING - 1U - back) % AI_GUARD_RING];
}

/* Records one generated token; the reason to stop after it, or NONE. Once a
 * reason is set it stays and later tokens are not counted. */
static inline enum ai_stop ai_guard_token(struct ai_guard *g, int token)
{
    if (g->stop != AI_STOP_NONE) return g->stop;
    g->same_run = g->generated && token == g->last ? g->same_run + 1U : 1U;
    g->last = token;
    ++g->generated;
    g->ring[g->next] = token;
    g->next = (g->next + 1U) % AI_GUARD_RING;
    if (g->used < AI_GUARD_RING) ++g->used;
    if (g->same_run >= AI_SAME_LIMIT) {
        g->period = 1U;
        g->stop = AI_STOP_SINGLE_TOKEN_LOOP;
    } else {
        for (unsigned period = 2U; period <= AI_MAX_PERIOD; ++period) {
            const unsigned span = period * AI_CYCLES;
            if (g->used < span) continue;
            unsigned j = period;
            while (j < span && ai_guard_back(g, j) == ai_guard_back(g, j % period)) ++j;
            if (j == span) { g->period = period; g->stop = AI_STOP_MULTI_TOKEN_LOOP; break; }
        }
    }
    if (g->stop == AI_STOP_NONE && g->generated >= g->max_tokens) g->stop = AI_STOP_MAX_TOKENS;
    return g->stop;
}

static inline const char *ai_stop_name(enum ai_stop s)
{
    switch (s) {
    case AI_STOP_EOS: return "EOS";
    case AI_STOP_MAX_TOKENS: return "MAX_TOKENS";
    case AI_STOP_SINGLE_TOKEN_LOOP: return "SINGLE_TOKEN_LOOP";
    case AI_STOP_MULTI_TOKEN_LOOP: return "MULTI_TOKEN_LOOP";
    case AI_STOP_CONTEXT_FULL: return "CONTEXT_FULL";
    default: return "NONE";
    }
}

/* How many bytes of the generated text to show, and whether "..." follows.
 * text holds every generated token's bytes; ends[i] is where token i ends.
 *   loop:  the repeats are cut, the first copy of the cycle stays, and
 *          if that ends inside a word, the cut moves back to a space;
 *   limit: cut back to the last space (trailing spaces too) and add "...";
 *          with no space at all the text stays whole, still with "...";
 *   EOS (and anything else): unchanged. */
static inline size_t ai_shown(const struct ai_guard *g, const char *text, const size_t *ends,
                              unsigned count, int *ellipsis)
{
    size_t n = count ? ends[count - 1U] : 0U;
    *ellipsis = 0;
    if (g->stop == AI_STOP_SINGLE_TOKEN_LOOP || g->stop == AI_STOP_MULTI_TOKEN_LOOP) {
        const unsigned copies = g->stop == AI_STOP_SINGLE_TOKEN_LOOP ? AI_SAME_LIMIT : AI_CYCLES;
        const unsigned extra = (copies - 1U) * g->period;
        const unsigned keep = count > extra ? count - extra : 0U;
        size_t cut = keep ? ends[keep - 1U] : 0U;
        /* A cycle found on token ids can start inside a word; never end the
         * shown text inside one. Cut back to the last space before it. */
        if (cut && cut < n && text[cut] != ' ' && text[cut - 1U] != ' ') {
            size_t back = cut;
            while (back && text[back - 1U] != ' ') --back;
            while (back && text[back - 1U] == ' ') --back;
            if (back) cut = back;
        }
        return cut;
    }
    if (g->stop == AI_STOP_MAX_TOKENS || g->stop == AI_STOP_CONTEXT_FULL) {
        *ellipsis = 1;
        size_t cut = n;
        while (cut && text[cut - 1U] != ' ') --cut;
        if (!cut) return n; /* a space never sits inside a UTF-8 sequence */
        while (cut && text[cut - 1U] == ' ') --cut;
        return cut;
    }
    return n;
}

#endif
