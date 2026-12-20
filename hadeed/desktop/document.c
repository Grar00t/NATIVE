/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "document.h"
#include "text/utf8.h"

#define REPLACEMENT 0xfffdU

static int encode(unsigned int code, char out[4])
{
    if (code < 0x80U) { out[0] = (char)code; return 1; }
    if (code < 0x800U) {
        out[0] = (char)(0xc0U | (code >> 6));
        out[1] = (char)(0x80U | (code & 0x3fU));
        return 2;
    }
    if (code < 0x10000U) {
        out[0] = (char)(0xe0U | (code >> 12));
        out[1] = (char)(0x80U | ((code >> 6) & 0x3fU));
        out[2] = (char)(0x80U | (code & 0x3fU));
        return 3;
    }
    out[0] = (char)(0xf0U | (code >> 18));
    out[1] = (char)(0x80U | ((code >> 12) & 0x3fU));
    out[2] = (char)(0x80U | ((code >> 6) & 0x3fU));
    out[3] = (char)(0x80U | (code & 0x3fU));
    return 4;
}

static int next_code(const struct document *doc, int at)
{
    for (++at; at < doc->length && ((unsigned char)doc->text[at] & 0xc0U) == 0x80U;) ++at;
    return at;
}

static int previous_code(const struct document *doc, int at)
{
    for (--at; at > 0 && ((unsigned char)doc->text[at] & 0xc0U) == 0x80U;) --at;
    return at;
}

static unsigned int code_at(const struct document *doc, int at)
{
    const unsigned char *p = (const unsigned char *)doc->text + at;
    return utf8_decode(&p);
}

int document_insert(struct document *doc, unsigned int code)
{
    char bytes[4];
    if (code > 0x10ffffU || (code >= 0xd800U && code <= 0xdfffU)) code = REPLACEMENT;
    if ((code < 0x20U && code != '\n') || code == 0x7fU) return 0;
    const int n = encode(code, bytes);
    if (n > DOCUMENT_BYTES - doc->length) return -1;
    for (int i = doc->length; i >= doc->cursor; --i) doc->text[i + n] = doc->text[i];
    for (int i = 0; i < n; ++i) doc->text[doc->cursor + i] = bytes[i];
    doc->length += n;
    doc->cursor += n;
    return 0;
}

int document_load(struct document *doc, const unsigned char *bytes, size_t size)
{
    int cut = 0;
    doc->length = doc->cursor = doc->line_count = 0;
    doc->text[0] = '\0';
    for (size_t at = 0; at < size;) {
        /* The decoder stops at a zero byte, so give it a terminated window. */
        unsigned char window[5] = {0};
        for (size_t i = 0; i < 4U && at + i < size; ++i) window[i] = bytes[at + i];
        const unsigned char *p = window;
        unsigned int code = utf8_decode(&p);
        at += (size_t)(p - window);
        if (code == 0xfeffU) continue; /* byte order mark */
        if (code == '\t') code = ' ';
        if (document_insert(doc, code)) { cut = 1; break; }
    }
    doc->cursor = 0;
    return cut;
}

int document_insert_arabic_key(struct document *doc, char ascii)
{
    static const struct { char key; unsigned short code[2]; } keys[] = {
        {'`', {0x0630}}, {'q', {0x0636}}, {'w', {0x0635}}, {'e', {0x062b}}, {'r', {0x0642}},
        {'t', {0x0641}}, {'y', {0x063a}}, {'u', {0x0639}}, {'i', {0x0647}}, {'o', {0x062e}},
        {'p', {0x062d}}, {'[', {0x062c}}, {']', {0x062f}}, {'a', {0x0634}}, {'s', {0x0633}},
        {'d', {0x064a}}, {'f', {0x0628}}, {'g', {0x0644}}, {'h', {0x0627}}, {'j', {0x062a}},
        {'k', {0x0646}}, {'l', {0x0645}}, {';', {0x0643}}, {'\'', {0x0637}}, {'z', {0x0626}},
        {'x', {0x0621}}, {'c', {0x0624}}, {'v', {0x0631}}, {'b', {0x0644, 0x0627}},
        {'n', {0x0649}}, {'m', {0x0629}}, {',', {0x0648}}, {'.', {0x0632}}, {'/', {0x0638}},
        {'H', {0x0623}}, {'N', {0x0622}}, {'Y', {0x0625}}, {'J', {0x0640}}, {'K', {0x060c}},
        {'P', {0x061b}}, {'?', {0x061f}}, {'T', {0x0644, 0x0625}}, {'G', {0x0644, 0x0623}},
        {'B', {0x0644, 0x0622}},
    };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        if (keys[i].key != ascii) continue;
        if (!keys[i].code[1]) return document_insert(doc, keys[i].code[0]);
        if (doc->length > DOCUMENT_BYTES - 4) return -1; /* both letters or neither */
        (void)document_insert(doc, keys[i].code[0]);
        return document_insert(doc, keys[i].code[1]);
    }
    /* The other letters carry vowel marks, which the desktop does not draw. */
    if ((ascii >= 'A' && ascii <= 'Z')) return 0;
    return document_insert(doc, (unsigned char)ascii);
}

void document_backspace(struct document *doc)
{
    if (!doc->cursor) return;
    const int start = previous_code(doc, doc->cursor), n = doc->cursor - start;
    for (int i = doc->cursor; i <= doc->length; ++i) doc->text[i - n] = doc->text[i];
    doc->length -= n;
    doc->cursor = start;
}

void document_step(struct document *doc, int forward)
{
    if (forward && doc->cursor < doc->length) doc->cursor = next_code(doc, doc->cursor);
    else if (!forward && doc->cursor) doc->cursor = previous_code(doc, doc->cursor);
}

int document_codes(const struct document *doc, int start, int end)
{
    int codes = 0;
    for (; start < end; start = next_code(doc, start)) ++codes;
    return codes;
}

int document_cursor_line(const struct document *doc)
{
    int line = doc->line_count - 1;
    while (line > 0 && doc->line[line].start > doc->cursor) --line;
    return line < 0 ? 0 : line;
}

void document_step_line(struct document *doc, int down)
{
    const int from = document_cursor_line(doc), to = from + (down ? 1 : -1);
    if (to < 0 || to >= doc->line_count) return;
    int column = document_codes(doc, doc->line[from].start, doc->cursor);
    int at = doc->line[to].start, end = doc->line[to].end;
    /* The end of a wrapped line is the start of the next one. */
    if (to + 1 < doc->line_count && doc->line[to + 1].start == end && end > at)
        end = previous_code(doc, end);
    while (column-- && at < end) at = next_code(doc, at);
    doc->cursor = at;
}

/* 1 right to left, 0 left to right, -1 neither. Covers the scripts in the atlas. */
static int strong_direction(unsigned int c)
{
    if ((c >= 0x05d0U && c <= 0x05f4U) || (c >= 0x0620U && c <= 0x064aU) ||
        (c >= 0x066eU && c <= 0x06d5U) || (c >= 0xfb1dU && c <= 0xfdffU) ||
        (c >= 0xfe70U && c <= 0xfefcU) || c == 0x200fU) return 1;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == 0x200eU ||
        (c >= 0x00c0U && c <= 0x052fU && c != 0x00d7U && c != 0x00f7U)) return 0;
    return -1;
}

static int paragraph_direction(const struct document *doc, int start, int end, int neutral)
{
    for (; start < end; start = next_code(doc, start)) {
        const int direction = strong_direction(code_at(doc, start));
        if (direction >= 0) return direction;
    }
    return !!neutral;
}

/* End of the longest line that starts at start: whole words when one fits,
 * otherwise as many characters as fit, and never fewer than one. */
static int line_end(const struct document *doc, int start, int end, int width, int rtl,
                    document_measure measure, void *context)
{
    int fits = start, codes = 0, limit = start;
    for (int at = start; at < end && codes < DOCUMENT_LINE_CODES; ++codes) {
        const int next = next_code(doc, at);
        limit = next;
        if (doc->text[at] == ' ') {
            if (measure(context, doc->text + start, at - start, rtl) > width) break;
            fits = next;
        }
        at = next;
    }
    if (limit == end && measure(context, doc->text + start, end - start, rtl) <= width) return end;
    if (fits > start) return fits;
    fits = next_code(doc, start);
    while (fits < limit) {
        const int next = next_code(doc, fits);
        if (measure(context, doc->text + start, next - start, rtl) > width) break;
        fits = next;
    }
    return fits;
}

static void add_line(struct document *doc, int start, int end, int rtl)
{
    doc->line[doc->line_count++] =
        (struct document_line){(short)start, (short)end, (unsigned char)rtl};
}

void document_layout(struct document *doc, int width, int neutral_right_to_left,
                     document_measure measure, void *context)
{
    doc->line_count = 0;
    for (int start = 0;;) {
        int end = start;
        while (end < doc->length && doc->text[end] != '\n') ++end;
        const int rtl = paragraph_direction(doc, start, end, neutral_right_to_left);
        if (start == end) add_line(doc, start, end, rtl);
        while (start < end) {
            const int stop = line_end(doc, start, end, width, rtl, measure, context);
            add_line(doc, start, stop, rtl);
            start = stop;
        }
        if (end == doc->length) return;
        start = end + 1;
    }
}
