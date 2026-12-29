/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Pipes for the terminal: splits "a | b | c > file" and runs the text
 * filters that may stand after a pipe, under their Unix and PowerShell
 * names. Filters see lines of text, not .NET objects. No allocation;
 * tests/shell_test.c runs this on the host. */
#ifndef HADEED_SHELL_TEXT_H
#define HADEED_SHELL_TEXT_H

#include <stddef.h>

#define SHELL_STAGES 8
#define SHELL_COMMAND_MAX 160
#define SHELL_TEXT_MAX 32768U
#define SHELL_LINES_MAX 2048

struct shell_pipeline {
    char text[SHELL_COMMAND_MAX + 1];
    const char *stage[SHELL_STAGES];
    int stages;
    const char *file;  /* after > or >>, or NULL */
    int append;
};

/* NULL on success, else what is wrong. Quotes ('...' and "...") protect | and
 * > and stay in the stage text. */
const char *shell_parse(const char *line, struct shell_pipeline *out);

enum shell_filter_result { SHELL_FILTER_UNKNOWN, SHELL_FILTER_OK, SHELL_FILTER_USAGE };
/* Runs one filter on text in place. text holds *length bytes and room for
 * SHELL_TEXT_MAX. On SHELL_FILTER_USAGE *message says what was wrong. */
enum shell_filter_result shell_filter(const char *command, char *text, size_t *length,
                                      const char **message);

/* The names a stage after a pipe can start with; NULL past the end. */
const char *shell_filter_name(unsigned index);

#endif
