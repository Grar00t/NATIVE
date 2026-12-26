/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * The answer guard: the stop vectors of Niyah's engine/tests/test_shared_guard.c
 * (same constants, same expected stop and period), legitimate repeats that
 * must not stop, and how much text is shown for each stop. */
#include "../desktop/ai_guard.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("%s=%s\n", what, ok ? "PASS" : "FAIL");
    if (!ok) ++failures;
}

static struct ai_guard g;

static void feed(const int *t, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) (void)ai_guard_token(&g, t[i]);
}

int main(void)
{
    unsigned i, p;

    /* period 1: the same token 8 times stops on the 8th (Niyah "single") */
    ai_guard_init(&g, 64);
    for (i = 0; i < 7; ++i) (void)ai_guard_token(&g, 7);
    check(g.stop == AI_STOP_NONE, "period1_seven_is_not_a_loop");
    (void)ai_guard_token(&g, 7);
    check(g.stop == AI_STOP_SINGLE_TOKEN_LOOP && g.generated == 8 && g.period == 1, "period1_stops_at_8");
    check(ai_guard_token(&g, 9) == AI_STOP_SINGLE_TOKEN_LOOP && g.generated == 8, "stop_is_sticky");

    /* periods 2..8: four copies stop on the last token of the fourth */
    for (p = 2; p <= 8; ++p) {
        ai_guard_init(&g, 64);
        for (i = 0; i + 1 < p * 4; ++i) (void)ai_guard_token(&g, (int)(i % p));
        const int before = g.stop == AI_STOP_NONE;
        (void)ai_guard_token(&g, (int)(i % p));
        char name[40];
        snprintf(name, sizeof name, "period%u_stops_at_%u", p, p * 4);
        check(before && g.stop == AI_STOP_MULTI_TOKEN_LOOP && g.period == p && g.generated == p * 4, name);
    }

    /* Niyah "prefix_ring_wrap": 40 distinct tokens, then a period-3 loop */
    ai_guard_init(&g, 64);
    for (i = 0; i < 40; ++i) (void)ai_guard_token(&g, 1000 + (int)i);
    for (i = 0; i < 12; ++i) (void)ai_guard_token(&g, (int)(i % 3));
    check(g.stop == AI_STOP_MULTI_TOKEN_LOOP && g.period == 3, "prefix_ring_wrap");

    /* legitimate repeats that must not stop */
    {
        static const int twice[] = {10, 11, 10, 11};                       /* "a b a b" */
        static const int thrice[] = {10, 11, 10, 11, 10, 11};              /* three copies */
        static const int phrase[] = {5, 6, 7, 5, 6, 7, 8, 5, 6, 7};        /* broken by 8 */
        ai_guard_init(&g, 64); feed(twice, 4);
        check(g.stop == AI_STOP_NONE, "double_repeat_does_not_stop");
        ai_guard_init(&g, 64); feed(thrice, 6);
        check(g.stop == AI_STOP_NONE, "triple_repeat_does_not_stop");
        ai_guard_init(&g, 64); feed(phrase, 10);
        check(g.stop == AI_STOP_NONE, "interrupted_repeat_does_not_stop");
        ai_guard_init(&g, 64);
        for (i = 0; i < 7; ++i) (void)ai_guard_token(&g, 3);
        (void)ai_guard_token(&g, 4);
        check(g.stop == AI_STOP_NONE, "seven_same_then_other_does_not_stop");
    }

    /* Niyah "diverse" and "budget" */
    ai_guard_init(&g, 64);
    for (i = 0; i < 63; ++i) (void)ai_guard_token(&g, (int)i);
    check(g.stop == AI_STOP_NONE, "diverse_63");
    check(ai_guard_token(&g, 63) == AI_STOP_MAX_TOKENS && g.generated == 64, "max_tokens_at_64");

    /* what is shown */
    {
        int dots;
        /* "ab ab ab ab" as 2-token cycles: tokens "a","b " -> keep one cycle */
        const char text[] = "ab ab ab ab ";
        size_t ends[8];
        for (i = 0; i < 8; ++i) ends[i] = (i / 2) * 3 + (i % 2 ? 3 : 1);
        ai_guard_init(&g, 64);
        for (i = 0; i < 8; ++i) (void)ai_guard_token(&g, (int)(i % 2));
        check(g.stop == AI_STOP_MULTI_TOKEN_LOOP, "shown_loop_setup");
        check(ai_shown(&g, text, ends, 8, &dots) == 3 && !dots, "loop_keeps_first_cycle");

        /* the screenshot case: the token cycle ["bc", " a"] starts inside a
         * word, so its first copy ends in "a", the start of the next word */
        {
            const char mid[] = "x abc abc abc abc a";
            const size_t mends[] = {3, 5, 7, 9, 11, 13, 15, 17, 19};
            const int mt[] = {1, 2, 3, 2, 3, 2, 3, 2, 3};
            ai_guard_init(&g, 64);
            for (i = 0; i < 9; ++i) (void)ai_guard_token(&g, mt[i]);
            check(g.stop == AI_STOP_MULTI_TOKEN_LOOP && g.period == 2 && g.generated == 9, "midword_setup");
            check(ai_shown(&g, mid, mends, 9, &dots) == 5 && !dots, "loop_cut_never_ends_mid_word");
        }

        const char words[] = "one two thr";
        const size_t wends[] = {4, 8, 11};
        ai_guard_init(&g, 3);
        (void)ai_guard_token(&g, 1); (void)ai_guard_token(&g, 2); (void)ai_guard_token(&g, 3);
        check(g.stop == AI_STOP_MAX_TOKENS, "shown_limit_setup");
        check(ai_shown(&g, words, wends, 3, &dots) == 7 && dots, "limit_cuts_at_last_space_with_dots");

        const char solid[] = "abcdef";
        const size_t sends[] = {3, 6};
        ai_guard_init(&g, 2);
        (void)ai_guard_token(&g, 1); (void)ai_guard_token(&g, 2);
        check(ai_shown(&g, solid, sends, 2, &dots) == 6 && dots, "limit_without_space_keeps_all");

        ai_guard_init(&g, 64);
        (void)ai_guard_token(&g, 1);
        g.stop = AI_STOP_EOS;
        check(ai_shown(&g, words, wends, 3, &dots) == 11 && !dots, "eos_unchanged");
    }

    check(!strcmp(ai_stop_name(AI_STOP_MULTI_TOKEN_LOOP), "MULTI_TOKEN_LOOP"), "reason_name");
    printf("ai-guard-test: %d failures\n", failures);
    return failures != 0;
}
