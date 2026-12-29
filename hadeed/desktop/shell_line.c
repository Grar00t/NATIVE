/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "shell_line.h"

static int copy(char *to, const char *from)
{
    int n = 0;
    for (; from[n] && n < SHELL_LINE_MAX; ++n) to[n] = from[n];
    to[n] = '\0';
    return n;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

void shell_line_set(struct shell_line *l, const char *text)
{
    l->length = l->caret = copy(l->text, text);
}

void shell_line_clear(struct shell_line *l)
{
    shell_line_set(l, "");
    l->shown = l->entries;
}

int shell_line_insert(struct shell_line *l, char c)
{
    if (c < ' ' || c > '~' || l->length >= SHELL_LINE_MAX) return 0;
    for (int i = l->length; i >= l->caret; --i) l->text[i + 1] = l->text[i];
    l->text[l->caret++] = c;
    ++l->length;
    return 1;
}

void shell_line_delete(struct shell_line *l)
{
    if (l->caret >= l->length) return;
    for (int i = l->caret; i < l->length; ++i) l->text[i] = l->text[i + 1];
    --l->length;
}

void shell_line_backspace(struct shell_line *l)
{
    if (!l->caret) return;
    --l->caret;
    shell_line_delete(l);
}

void shell_line_cut_end(struct shell_line *l)
{
    l->length = l->caret;
    l->text[l->length] = '\0';
}

static void show(struct shell_line *l, int entry)
{
    if (entry < 0 || entry > l->entries || entry == l->shown) return;
    if (l->shown == l->entries) (void)copy(l->typed, l->text);
    l->shown = entry;
    shell_line_set(l, entry == l->entries ? l->typed : l->history[entry]);
}

void shell_line_move(struct shell_line *l, enum shell_move move)
{
    switch (move) {
    case SHELL_LEFT: if (l->caret) --l->caret; break;
    case SHELL_RIGHT: if (l->caret < l->length) ++l->caret; break;
    case SHELL_WORD_LEFT:
        while (l->caret && l->text[l->caret - 1] == ' ') --l->caret;
        while (l->caret && l->text[l->caret - 1] != ' ') --l->caret;
        break;
    case SHELL_WORD_RIGHT:
        while (l->caret < l->length && l->text[l->caret] != ' ') ++l->caret;
        while (l->caret < l->length && l->text[l->caret] == ' ') ++l->caret;
        break;
    case SHELL_HOME: l->caret = 0; break;
    case SHELL_END: l->caret = l->length; break;
    case SHELL_OLDER: show(l, l->shown - 1); break;
    case SHELL_NEWER: show(l, l->shown + 1); break;
    }
}

int shell_line_search(struct shell_line *l)
{
    const char *want = l->shown == l->entries ? l->text : l->typed;
    for (int entry = l->shown - 1; entry >= 0; --entry)
        for (const char *at = l->history[entry]; *at; ++at) {
            int n = 0;
            while (want[n] && at[n] == want[n]) ++n;
            if (!want[n]) { show(l, entry); return 1; }
        }
    return 0;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

int shell_line_word(const struct shell_line *l, enum shell_word *kind)
{
    int start = l->caret;
    while (start && l->text[start - 1] != ' ' && l->text[start - 1] != '|' && l->text[start - 1] != '>') --start;
    int before = start;
    while (before && l->text[before - 1] == ' ') --before;
    *kind = !before ? SHELL_WORD_COMMAND
          : l->text[before - 1] == '|' ? SHELL_WORD_FILTER : SHELL_WORD_ARGUMENT;
    return start;
}

void shell_match(struct shell_matches *m, const char *name)
{
    int n = 0, used = 0;
    for (; m->want[n]; ++n) if (lower(name[n]) != lower(m->want[n])) return;
    if (!m->count++) (void)copy(m->common, name);
    else {
        for (n = 0; m->common[n] && lower(m->common[n]) == lower(name[n]); ++n) {}
        m->common[n] = '\0';
    }
    while (m->list[used]) ++used;
    int size = 0;
    while (name[size]) ++size;
    if (used + size + 2 > SHELL_LINE_MAX) return;
    if (used) { m->list[used++] = ' '; m->list[used++] = ' '; }
    (void)copy(m->list + used, name);
}

int shell_line_replace(struct shell_line *l, int start, const char *text)
{
    const int old = l->caret - start;
    int size = 0;
    while (text[size]) {
        if ((unsigned char)text[size] < ' ' || (unsigned char)text[size] > '~') return 0;
        ++size;
    }
    if (l->length - old + size > SHELL_LINE_MAX) return 0;
    while (l->caret > start) shell_line_backspace(l);
    for (int i = 0; i < size; ++i) if (!shell_line_insert(l, text[i])) return 0;
    return 1;
}

void shell_line_remember(struct shell_line *l)
{
    int blank = 1;
    for (int i = 0; i < l->length; ++i) blank &= l->text[i] == ' ';
    if (!blank && !(l->entries && same(l->history[l->entries - 1], l->text))) {
        if (l->entries == SHELL_HISTORY) {
            for (int i = 1; i < SHELL_HISTORY; ++i) (void)copy(l->history[i - 1], l->history[i]);
            --l->entries;
        }
        (void)copy(l->history[l->entries++], l->text);
    }
    l->shown = l->entries;
}
