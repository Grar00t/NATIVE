/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "shell_line.h"
#include "shell_text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

static char text[SHELL_TEXT_MAX + 1];
static size_t length;
static const char *message;

/* Runs filters one after another on in; 1 when the result is want. */
static int gives(const char *in, const char *filter, const char *want)
{
    length = strlen(in);
    memcpy(text, in, length);
    const enum shell_filter_result rc = shell_filter(filter, text, &length, &message);
    text[length] = '\0';
    if (rc == SHELL_FILTER_OK && !strcmp(text, want)) return 1;
    fprintf(stderr, "%s -> rc %d \"%s\"\n", filter, rc, text);
    return 0;
}

static enum shell_filter_result result(const char *filter)
{
    length = 4;
    memcpy(text, "a\nb\n", 4);
    return shell_filter(filter, text, &length, &message);
}

static void type(struct shell_line *l, const char *s) { while (*s) CHECK(shell_line_insert(l, *s++)); }

int main(void)
{
    struct shell_pipeline p;
    CHECK(!shell_parse("ls", &p) && p.stages == 1 && !p.file && !strcmp(p.stage[0], "ls"));
    CHECK(!shell_parse(" ls D:\\ | grep -i txt|  sort -r >> out.txt ", &p) && p.stages == 3);
    CHECK(!strcmp(p.stage[0], "ls D:\\") && !strcmp(p.stage[1], "grep -i txt") && !strcmp(p.stage[2], "sort -r"));
    CHECK(p.file && !strcmp(p.file, "out.txt") && p.append);
    CHECK(!shell_parse("mem>m", &p) && p.stages == 1 && !strcmp(p.file, "m") && !p.append);
    CHECK(!shell_parse("echo 'a|b' \"c>d\"", &p) && p.stages == 1 && !p.file);
    static const char *const bad[] = {"", "|", "ls |", "| ls", "ls || sort", "ls >", "ls >>", "ls > a > b",
                                      "ls > a | sort", "echo 'x", "a|b|c|d|e|f|g|h|i"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) CHECK(shell_parse(bad[i], &p) != NULL);

    static const char in[] = "pear\nApple\nfig\napple\nfig\n";
    CHECK(gives(in, "grep apple", "apple\n") && gives(in, "grep -i apple", "Apple\napple\n"));
    CHECK(gives(in, "grep -v -i APPLE", "pear\nfig\nfig\n") && gives(in, "grep zzz", ""));
    CHECK(gives(in, "Select-String apple", "Apple\napple\n") && gives("a b\nab\n", "grep 'a b'", "a b\n"));
    CHECK(gives(in, "select-string -Pattern apple -CaseSensitive", "apple\n"));
    CHECK(gives(in, "sort", "Apple\napple\nfig\nfig\npear\n"));
    CHECK(gives(in, "sort -r", "pear\nfig\nfig\napple\nApple\n"));
    CHECK(gives("b\nB\na\n", "Sort-Object", "a\nb\nB\n") && gives("ab\na\n", "sort", "a\nab\n"));
    CHECK(gives("x\nx\ny\nx\n", "uniq", "x\ny\nx\n") && gives(in, "Out-Null", ""));
    CHECK(gives(in, "head 2", "pear\nApple\n") && gives(in, "head -n 1", "pear\n") && gives(in, "head -0", ""));
    CHECK(gives(in, "tail -2", "apple\nfig\n") && gives(in, "tail", in) && gives(in, "head 99", in));
    CHECK(gives(in, "Select-Object -Skip 1 -First 2", "Apple\nfig\n"));
    CHECK(gives(in, "Select-Object -Last 1", "fig\n") && gives(in, "Select-Object -Skip 9", ""));
    CHECK(gives(in, "wc", "5 5 25\n") && gives(in, "wc -l", "5\n") && gives("", "wc", "0 0 0\n"));
    CHECK(gives(in, "Measure-Object", "Count : 5\n") && gives("no newline", "wc -l", "1\n"));
    CHECK(gives("\n\n", "wc", "2 0 2\n") && gives("a\n\nb", "grep -v a", "\nb\n"));
    CHECK(result("ls") == SHELL_FILTER_UNKNOWN && length == 4 && result("") == SHELL_FILTER_UNKNOWN);
    static const char *const wrong[] = {"grep", "grep a b", "sort x", "uniq -c", "head x", "head -n", "tail 1 2 3",
                                        "Select-Object", "Select-Object -First", "Select-Object -First x",
                                        "Select-Object -Odd 1", "wc -w", "head 99999999999", "grep a b c d e f"};
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; ++i) {
        message = NULL;
        CHECK(result(wrong[i]) == SHELL_FILTER_USAGE && message);
    }
    /* A full buffer without a last newline stays inside it. */
    memset(text, 'q', SHELL_TEXT_MAX);
    length = SHELL_TEXT_MAX;
    CHECK(shell_filter("sort", text, &length, &message) == SHELL_FILTER_OK && length == SHELL_TEXT_MAX);
    memset(text, '\n', SHELL_TEXT_MAX);
    CHECK(shell_filter("sort", text, &length, &message) == SHELL_FILTER_USAGE);

    static struct shell_line l;
    shell_line_clear(&l);
    type(&l, "helo world");
    shell_line_move(&l, SHELL_HOME);
    for (int i = 0; i < 3; ++i) shell_line_move(&l, SHELL_RIGHT);
    type(&l, "l");
    CHECK(!strcmp(l.text, "hello world") && l.caret == 4);
    shell_line_move(&l, SHELL_WORD_RIGHT); CHECK(l.caret == 6);
    shell_line_cut_end(&l); CHECK(!strcmp(l.text, "hello ") && l.length == 6);
    shell_line_move(&l, SHELL_WORD_LEFT); CHECK(l.caret == 0);
    shell_line_backspace(&l); shell_line_move(&l, SHELL_LEFT); CHECK(l.caret == 0 && l.length == 6);
    shell_line_delete(&l); CHECK(!strcmp(l.text, "ello "));
    shell_line_move(&l, SHELL_END); shell_line_delete(&l); shell_line_backspace(&l);
    CHECK(!strcmp(l.text, "ello") && !shell_line_insert(&l, '\n') && !shell_line_insert(&l, (char)0xd8));
    shell_line_clear(&l);
    for (int i = 0; i < SHELL_LINE_MAX; ++i) CHECK(shell_line_insert(&l, 'x'));
    CHECK(!shell_line_insert(&l, 'y') && l.length == SHELL_LINE_MAX && !l.text[SHELL_LINE_MAX]);

    static const char *const typed[] = {"one", "two", "two", "   ", "three"};
    for (unsigned i = 0; i < 5; ++i) { shell_line_clear(&l); type(&l, typed[i]); shell_line_remember(&l); }
    shell_line_clear(&l);
    CHECK(l.entries == 3);
    type(&l, "dra");
    shell_line_move(&l, SHELL_OLDER); CHECK(!strcmp(l.text, "three") && l.caret == 5);
    shell_line_move(&l, SHELL_OLDER); shell_line_move(&l, SHELL_OLDER); shell_line_move(&l, SHELL_OLDER);
    CHECK(!strcmp(l.text, "one"));
    for (int i = 0; i < 5; ++i) shell_line_move(&l, SHELL_NEWER);
    CHECK(!strcmp(l.text, "dra"));
    for (int i = 0; i < 40; ++i) {
        char n[16];
        snprintf(n, sizeof n, "n%d", i);
        shell_line_clear(&l); type(&l, n); shell_line_remember(&l);
    }
    CHECK(l.entries == SHELL_HISTORY && !strcmp(l.history[0], "n8") && !strcmp(l.history[31], "n39"));
    /* Ctrl+R: older entries that hold the typed text, newest first. */
    shell_line_clear(&l); type(&l, "n3");
    CHECK(shell_line_search(&l) && !strcmp(l.text, "n39") && shell_line_search(&l) && !strcmp(l.text, "n38"));
    for (int i = 0; i < 8; ++i) CHECK(shell_line_search(&l));
    CHECK(!strcmp(l.text, "n30") && !shell_line_search(&l) && !strcmp(l.text, "n30"));
    for (int i = 0; i < 20; ++i) shell_line_move(&l, SHELL_NEWER);
    CHECK(!strcmp(l.text, "n3"));

    static const struct { const char *line; int start; enum shell_word kind; } words[] = {
        {"", 0, SHELL_WORD_COMMAND}, {"pi", 0, SHELL_WORD_COMMAND}, {" pi", 1, SHELL_WORD_COMMAND},
        {"cat no", 4, SHELL_WORD_ARGUMENT}, {"ls | gr", 5, SHELL_WORD_FILTER}, {"ls|gr", 3, SHELL_WORD_FILTER},
        {"ls |", 4, SHELL_WORD_FILTER}, {"mem > o", 6, SHELL_WORD_ARGUMENT}, {"ls | grep x", 10, SHELL_WORD_ARGUMENT}};
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i) {
        enum shell_word kind;
        shell_line_set(&l, words[i].line);
        CHECK(shell_line_word(&l, &kind) == words[i].start && kind == words[i].kind);
    }
    struct shell_matches m = {.want = "te"};
    static const char *const files[] = {"TEST.EXE", "TESLA", "NOTE.TXT", "T"};
    for (unsigned i = 0; i < 4; ++i) shell_match(&m, files[i]);
    CHECK(m.count == 2 && !strcmp(m.common, "TES") && !strcmp(m.list, "TEST.EXE  TESLA"));
    shell_line_set(&l, "cat te | wc");
    l.caret = 6;
    CHECK(shell_line_replace(&l, 4, "TES") && !strcmp(l.text, "cat TES | wc") && l.caret == 7);
    memset(text, 'z', 200); text[200] = '\0';
    CHECK(!shell_line_replace(&l, 4, text) && !strcmp(l.text, "cat TES | wc"));
    m = (struct shell_matches){.want = ""};
    for (int i = 0; i < 100; ++i) shell_match(&m, "NAME.TXT");
    CHECK(m.count == 100 && strlen(m.list) <= SHELL_LINE_MAX);
    printf("shell-test: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
