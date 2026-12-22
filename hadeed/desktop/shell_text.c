/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "shell_text.h"

#define WORDS 6
#define NUMBER_MAX 1000000U

static char scratch[SHELL_TEXT_MAX];
static struct line { const char *text; size_t length; } lines[SHELL_LINES_MAX];

/* ---- parsing */

static char *trim(char *s)
{
    while (*s == ' ') ++s;
    size_t n = 0;
    while (s[n]) ++n;
    while (n && s[n - 1U] == ' ') s[--n] = '\0';
    return s;
}

const char *shell_parse(const char *line, struct shell_pipeline *out)
{
    size_t n = 0;
    char quote = 0;
    char *start = out->text;
    out->stages = 0;
    out->file = NULL;
    out->append = 0;
    for (; line[n]; ++n) {
        if (n == SHELL_COMMAND_MAX) return "the line is too long";
        out->text[n] = line[n];
    }
    out->text[n] = '\0';
    for (size_t i = 0;; ++i) {
        const char c = out->text[i];
        if (quote) {
            if (!c) return "a quote is not closed";
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c && c != '|' && c != '>') continue;
        out->text[i] = '\0';
        char *part = trim(start);
        if (out->file || (c != '>' && out->append)) {
            /* The part just ended is the file name: it has to be last. */
            if (c) return "nothing may follow the file name";
            if (!*part) return "a file name is missing after >";
            out->file = part;
            return NULL;
        }
        if (!*part) return "a command is missing";
        if (out->stages == SHELL_STAGES) return "too many commands in one pipe";
        out->stage[out->stages++] = part;
        if (!c) return NULL;
        start = out->text + i + 1U;
        if (c == '>') {
            if (*start == '>') { out->append = 1; ++start; ++i; }
            out->file = start;
        }
    }
}

/* ---- words */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* PowerShell names and options ignore case; so do these. */
static int is(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) { ++a; ++b; }
    return lower(*a) == lower(*b);
}

/* Splits a command into words, dropping quotes. The count, or -1. */
static int split(const char *command, char *store, size_t size, const char *words[WORDS])
{
    int count = 0;
    size_t used = 0;
    while (*command) {
        while (*command == ' ') ++command;
        if (!*command) break;
        if (count == WORDS) return -1;
        words[count++] = store + used;
        for (char quote = 0; *command && (quote || *command != ' '); ++command) {
            if (quote ? *command == quote : (*command == '"' || *command == '\'')) {
                quote = quote ? 0 : *command;
                continue;
            }
            if (used + 1U >= size) return -1;
            store[used++] = *command;
        }
        if (used + 1U >= size) return -1;
        store[used++] = '\0';
    }
    return count;
}

static int number(const char *s, size_t *out)
{
    size_t v = 0;
    if (!*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10U + (size_t)(*s - '0');
        if (v > NUMBER_MAX) return 0;
    }
    *out = v;
    return 1;
}

/* ---- lines */

static int find_lines(const char *text, size_t length)
{
    int count = 0;
    for (size_t at = 0; at < length;) {
        if (count == SHELL_LINES_MAX) return -1;
        size_t n = 0;
        while (at + n < length && text[at + n] != '\n') ++n;
        lines[count++] = (struct line){text + at, n};
        at += n + 1U;
    }
    return count;
}

/* Writes lines [from, to) back to text, each ending in a newline. */
static void put_lines(char *text, size_t *length, int from, int to)
{
    size_t used = 0;
    for (int i = from; i < to; ++i) {
        for (size_t k = 0; k < lines[i].length && used < sizeof scratch; ++k)
            scratch[used++] = lines[i].text[k];
        if (used < sizeof scratch) scratch[used++] = '\n';
    }
    for (size_t i = 0; i < used; ++i) text[i] = scratch[i];
    *length = used;
}

static int compare(const struct line *a, const struct line *b, int fold)
{
    for (size_t i = 0; i < a->length && i < b->length; ++i) {
        const unsigned char x = (unsigned char)(fold ? lower(a->text[i]) : a->text[i]);
        const unsigned char y = (unsigned char)(fold ? lower(b->text[i]) : b->text[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a->length == b->length ? 0 : a->length < b->length ? -1 : 1;
}

static int holds(const struct line *l, const char *what, int fold)
{
    size_t n = 0;
    while (what[n]) ++n;
    for (size_t at = 0; at + n <= l->length; ++at) {
        size_t k = 0;
        while (k < n && (fold ? lower(l->text[at + k]) == lower(what[k])
                              : l->text[at + k] == what[k])) ++k;
        if (k == n) return 1;
    }
    return 0;
}

static size_t put_number(char *out, size_t v)
{
    char digits[20];
    size_t n = 0, used = 0;
    do { digits[n++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (n) out[used++] = digits[--n];
    return used;
}

static size_t put_text(char *out, const char *s)
{
    size_t n = 0;
    for (; s[n]; ++n) out[n] = s[n];
    return n;
}

/* ---- filters */

static const char *const names[] = {
    "grep", "findstr", "Select-String", "sort", "Sort-Object", "uniq", "Get-Unique",
    "head", "tail", "Select-Object", "wc", "Measure-Object", "Out-Null", NULL};

const char *shell_filter_name(unsigned index)
{
    return index < sizeof names / sizeof names[0] ? names[index] : NULL;
}

static enum shell_filter_result usage(const char **message, const char *text)
{
    *message = text;
    return SHELL_FILTER_USAGE;
}

enum shell_filter_result shell_filter(const char *command, char *text, size_t *length,
                                      const char **message)
{
    static char store[SHELL_COMMAND_MAX + WORDS + 1];
    const char *w[WORDS];
    const int count = split(command, store, sizeof store, w);
    if (count < 0) return usage(message, "too many words");
    if (!count) return SHELL_FILTER_UNKNOWN;
    const int cmdlet = is(w[0], "Select-String") || is(w[0], "Sort-Object") ||
                       is(w[0], "Select-Object") || is(w[0], "Measure-Object");
    int known = 0;
    for (unsigned i = 0; names[i]; ++i) known |= is(w[0], names[i]);
    if (!known) return SHELL_FILTER_UNKNOWN;
    const int total = find_lines(text, *length);
    if (total < 0) return usage(message, "more than 2048 lines");

    if (is(w[0], "grep") || is(w[0], "findstr") || is(w[0], "Select-String")) {
        int fold = cmdlet, invert = 0, kept = 0;
        const char *pattern = NULL;
        for (int i = 1; i < count; ++i) {
            if (is(w[i], "-i")) fold = 1;
            else if (is(w[i], "-v") || is(w[i], "-NotMatch")) invert = 1;
            else if (cmdlet && is(w[i], "-CaseSensitive")) fold = 0;
            else if (cmdlet && is(w[i], "-Pattern")) continue;
            else if (!pattern) pattern = w[i];
            else return usage(message, "one pattern; quote it if it has spaces");
        }
        if (!pattern) return usage(message, "a pattern is missing");
        for (int i = 0; i < total; ++i)
            if (holds(&lines[i], pattern, fold) != invert) lines[kept++] = lines[i];
        put_lines(text, length, 0, kept);
    } else if (is(w[0], "sort") || is(w[0], "Sort-Object")) {
        int down = 0;
        for (int i = 1; i < count; ++i) {
            if (is(w[i], "-r") || is(w[i], "-Descending")) down = 1;
            else return usage(message, "takes only -r or -Descending");
        }
        /* Insertion sort: stable, and short enough for 2048 lines. */
        for (int i = 1; i < total; ++i) {
            const struct line l = lines[i];
            int k = i;
            for (; k; --k) {
                const int order = compare(&lines[k - 1], &l, cmdlet);
                if (down ? order >= 0 : order <= 0) break;
                lines[k] = lines[k - 1];
            }
            lines[k] = l;
        }
        put_lines(text, length, 0, total);
    } else if (is(w[0], "uniq") || is(w[0], "Get-Unique")) {
        int kept = 0;
        if (count > 1) return usage(message, "takes no options");
        for (int i = 0; i < total; ++i)
            if (!kept || compare(&lines[kept - 1], &lines[i], 0)) lines[kept++] = lines[i];
        put_lines(text, length, 0, kept);
    } else if (is(w[0], "head") || is(w[0], "tail")) {
        size_t n = 10;
        const char *given = count == 3 && is(w[1], "-n") ? w[2]
                          : count == 2 ? w[1] + (w[1][0] == '-') : "10";
        if (count > 3 || (count == 3 && !is(w[1], "-n")) || !number(given, &n))
            return usage(message, "takes a number of lines");
        const int take = n < (size_t)total ? (int)n : total;
        if (is(w[0], "head")) put_lines(text, length, 0, take);
        else put_lines(text, length, total - take, total);
    } else if (is(w[0], "Select-Object")) {
        int from = 0, to = total;
        if (count < 3 || count % 2 == 0) return usage(message, "takes -First N, -Last N or -Skip N");
        for (int i = 1; i + 1 < count; i += 2) {
            size_t n;
            if (!number(w[i + 1], &n)) return usage(message, "a number is missing");
            const int left = to - from, take = n < (size_t)left ? (int)n : left;
            if (is(w[i], "-First")) to = from + take;
            else if (is(w[i], "-Last")) from = to - take;
            else if (is(w[i], "-Skip")) from += take;
            else return usage(message, "takes -First N, -Last N or -Skip N");
        }
        put_lines(text, length, from, to);
    } else if (is(w[0], "wc") || is(w[0], "Measure-Object")) {
        size_t words = 0, used = 0;
        const size_t bytes = *length;
        const int only_lines = count == 2 && (is(w[1], "-l") || is(w[1], "-Line"));
        if (count > 1 && !only_lines) return usage(message, "takes only -l or -Line");
        for (size_t i = 0; i < bytes; ++i)
            words += text[i] > ' ' && (i == 0 || text[i - 1U] <= ' ');
        if (cmdlet) used += put_text(text + used, "Count : ");
        used += put_number(text + used, (size_t)total);
        if (!only_lines && !cmdlet) {
            text[used++] = ' ';
            used += put_number(text + used, words);
            text[used++] = ' ';
            used += put_number(text + used, bytes);
        }
        text[used++] = '\n';
        *length = used;
    } else {
        *length = 0; /* Out-Null */
    }
    return SHELL_FILTER_OK;
}
