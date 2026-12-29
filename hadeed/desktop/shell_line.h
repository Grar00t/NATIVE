/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * The terminal's input line: a caret that moves, and the lines entered
 * before. ASCII only, no allocation; tests/shell_test.c runs it on the host. */
#ifndef HADEED_SHELL_LINE_H
#define HADEED_SHELL_LINE_H

#define SHELL_LINE_MAX 128
#define SHELL_HISTORY 32

struct shell_line {
    char text[SHELL_LINE_MAX + 1];
    int length, caret;
    char history[SHELL_HISTORY][SHELL_LINE_MAX + 1];
    int entries;                     /* history[entries - 1] is the newest */
    int shown;                       /* entries: the line being typed */
    char typed[SHELL_LINE_MAX + 1];  /* that line, while history shows */
};

enum shell_move {
    SHELL_LEFT, SHELL_RIGHT, SHELL_WORD_LEFT, SHELL_WORD_RIGHT, SHELL_HOME, SHELL_END,
    SHELL_OLDER, SHELL_NEWER
};

void shell_line_clear(struct shell_line *l);
void shell_line_set(struct shell_line *l, const char *text);
/* 1 when the character fitted. */
int shell_line_insert(struct shell_line *l, char c);
void shell_line_backspace(struct shell_line *l);
void shell_line_delete(struct shell_line *l);
/* Drops everything from the caret to the end. */
void shell_line_cut_end(struct shell_line *l);
void shell_line_move(struct shell_line *l, enum shell_move move);
/* Shows the next older entry that holds the text typed. 1 when there is one. */
int shell_line_search(struct shell_line *l);
/* Adds the line to the history unless it is blank or repeats the newest. */
void shell_line_remember(struct shell_line *l);

/* Completion. The word before the caret starts at the returned index; *kind
 * says what can stand there. */
enum shell_word { SHELL_WORD_COMMAND, SHELL_WORD_FILTER, SHELL_WORD_ARGUMENT };
int shell_line_word(const struct shell_line *l, enum shell_word *kind);

struct shell_matches {
    const char *want;                /* what the names have to start with */
    int count;
    char common[SHELL_LINE_MAX + 1]; /* the start all matches share */
    char list[SHELL_LINE_MAX + 1];   /* their names, as many as fit */
};
/* Counts name in when it starts with want, whatever the case. */
void shell_match(struct shell_matches *m, const char *name);
/* Puts text in place of what stands from start to the caret. */
int shell_line_replace(struct shell_line *l, int start, const char *text);

#endif
