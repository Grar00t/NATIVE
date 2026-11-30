/* Copyright (c) 2026 Suliman Alshammari. MIT; see ../../LICENSE. */
#include "text.h"

#include <SheenBidi/SheenBidi.h>

#include "arabic_forms.h"

#define ARENA_BYTES 32768U

/* SheenBidi is compiled with malloc, realloc and free renamed to these. A
 * layout starts with an empty arena, so nothing is returned block by block. */
static union { unsigned char byte[ARENA_BYTES]; long double align; } arena;
static size_t arena_used, arena_high;

void *text_arena_malloc(size_t size);
void *text_arena_realloc(void *pointer, size_t size);
void text_arena_free(void *pointer);

void *text_arena_malloc(size_t size)
{
    /* A 16 byte header keeps the block size for realloc. */
    if (size > ARENA_BYTES) return NULL;
    const size_t total = 16U + ((size + 15U) & ~(size_t)15U);
    if (total > ARENA_BYTES - arena_used) return NULL;
    unsigned char *block = arena.byte + arena_used;
    *(size_t *)(void *)block = size;
    arena_used += total;
    if (arena_used > arena_high) arena_high = arena_used;
    return block + 16;
}

void *text_arena_realloc(void *pointer, size_t size)
{
    if (!pointer) return text_arena_malloc(size);
    const unsigned char *old = pointer;
    const size_t old_size = *(const size_t *)(const void *)(old - 16);
    unsigned char *fresh = text_arena_malloc(size);
    if (!fresh) return NULL;
    for (size_t i = 0; i < old_size && i < size; ++i) fresh[i] = old[i];
    return fresh;
}

void text_arena_free(void *pointer)
{
    (void)pointer;
}

size_t text_arena_peak(void)
{
    return arena_high;
}

/* Strict UTF-8: overlong forms, surrogates and truncated or stray bytes become
 * U+FFFD, one per rejected byte. */
static unsigned int decode(const unsigned char **cursor)
{
    const unsigned char *p = *cursor;
    unsigned int c = *p, minimum;
    int more;
    if (c < 0x80U) { *cursor = p + 1; return c; }
    if ((c & 0xe0U) == 0xc0U) { c &= 0x1fU; more = 1; minimum = 0x80U; }
    else if ((c & 0xf0U) == 0xe0U) { c &= 0x0fU; more = 2; minimum = 0x800U; }
    else if ((c & 0xf8U) == 0xf0U) { c &= 0x07U; more = 3; minimum = 0x10000U; }
    else { *cursor = p + 1; return 0xfffdU; }
    for (int i = 1; i <= more; ++i) {
        if ((p[i] & 0xc0U) != 0x80U) { *cursor = p + 1; return 0xfffdU; }
        c = (c << 6) | (p[i] & 0x3fU);
    }
    if (c < minimum || c > 0x10ffffU || (c >= 0xd800U && c <= 0xdfffU)) {
        *cursor = p + 1;
        return 0xfffdU;
    }
    *cursor = p + more + 1;
    return c;
}

/* Arabic combining marks: transparent to joining. This layout does not
 * position marks, so they are not drawn. */
static int arabic_mark(unsigned int c)
{
    return (c >= 0x0610U && c <= 0x061aU) || (c >= 0x064bU && c <= 0x065fU) || c == 0x0670U ||
           (c >= 0x06d6U && c <= 0x06dcU) || (c >= 0x06dfU && c <= 0x06e4U) ||
           c == 0x06e7U || c == 0x06e8U || (c >= 0x06eaU && c <= 0x06edU);
}

/* Direction marks, embeddings, isolates and join controls draw nothing. */
static int invisible(unsigned int c)
{
    return (c >= 0x200bU && c <= 0x200fU) || (c >= 0x202aU && c <= 0x202eU) ||
           (c >= 0x2066U && c <= 0x2069U) || c == 0x061cU || c == 0xfeffU;
}

static const struct arabic_letter *letter(unsigned int c)
{
    int low = 0, high = ARABIC_LETTER_COUNT - 1;
    while (low <= high) {
        const int middle = (low + high) / 2;
        if (arabic_letters[middle].code == c) return &arabic_letters[middle];
        if (arabic_letters[middle].code < c) low = middle + 1;
        else high = middle - 1;
    }
    return NULL;
}

/* Joining looks past marks and past format characters other than the zero
 * width non-joiner and joiner. */
static int transparent(unsigned int c)
{
    return arabic_mark(c) || (invisible(c) && c != 0x200cU && c != 0x200dU);
}

/* Can the character connect to the one that follows it in logical order? */
static int joins_forward(unsigned int c)
{
    const struct arabic_letter *l = letter(c);
    return c == 0x0640U || c == 0x200dU || (l && l->initial);
}

/* Can it connect to the one before it? */
static int joins_backward(unsigned int c)
{
    const struct arabic_letter *l = letter(c);
    return c == 0x0640U || c == 0x200dU || (l && l->final);
}

static unsigned int lam_alef(unsigned int alef, int joined)
{
    const unsigned int base = alef == 0x0622U ? 0xfef5U : alef == 0x0623U ? 0xfef7U
                            : alef == 0x0625U ? 0xfef9U : alef == 0x0627U ? 0xfefbU : 0U;
    return base ? base + (joined ? 1U : 0U) : 0U;
}

/* Replaces letters by their contextual forms, in logical order. A shaped entry
 * of zero draws nothing: a mark, a format character, or the alef inside a
 * lam-alef ligature. */
static void shape(const unsigned int *text, int count, unsigned int *shaped)
{
    int previous = -1; /* last character that is not a mark */
    for (int i = 0; i < count; ++i) {
        const unsigned int c = text[i];
        if (transparent(c)) { shaped[i] = 0; continue; }
        int next = i + 1;
        while (next < count && transparent(text[next])) ++next;
        const int before = previous >= 0 && joins_forward(text[previous]) && joins_backward(c);
        if (c == 0x0644U && next < count) {
            const unsigned int ligature = lam_alef(text[next], before);
            if (ligature) {
                shaped[i] = ligature;
                for (int j = i + 1; j <= next; ++j) shaped[j] = 0;
                previous = next; /* an alef never joins forward */
                i = next;
                continue;
            }
        }
        const int after = next < count && joins_forward(c) && joins_backward(text[next]);
        const struct arabic_letter *l = letter(c);
        unsigned int form = c;
        if (l) {
            form = before && after ? l->medial : before ? l->final
                 : after ? l->initial : l->isolated;
            if (!form) form = c;
        }
        shaped[i] = invisible(c) ? 0 : form;
        previous = i;
    }
}

static const struct text_glyph *find(const struct text_face *face, unsigned int c)
{
    int low = 0, high = face->count - 1;
    while (low <= high) {
        const int middle = (low + high) / 2;
        if (face->glyphs[middle].code == c) return &face->glyphs[middle];
        if (face->glyphs[middle].code < c) low = middle + 1;
        else high = middle - 1;
    }
    return NULL;
}

static void place(const struct text_face *face, unsigned int c, struct text_line *line)
{
    const struct text_glyph *glyph = find(face, c);
    if (!glyph) {
        ++line->missing;
        c = '?';
        glyph = find(face, c);
        if (!glyph) return;
    }
    line->item[line->count].code = c;
    line->item[line->count].glyph = glyph;
    line->item[line->count].x = line->width;
    ++line->count;
    line->width += glyph->advance;
}

int text_layout(const struct text_face *face, const char *utf8,
                enum text_direction direction, struct text_line *line)
{
    static unsigned int text[TEXT_MAX], shaped[TEXT_MAX], mirrored[TEXT_MAX];
    if (!face || !utf8 || !line) return -1;
    line->count = line->width = line->missing = 0;
    int count = 0;
    for (const unsigned char *p = (const unsigned char *)utf8; *p;) {
        if (count == TEXT_MAX) return -1;
        unsigned int c = decode(&p);
        /* One line: paragraph separators and tabs are spaces. */
        if (c == '\n' || c == '\r' || c == '\t' || c == 0x2028U || c == 0x2029U ||
            c == 0x85U || (c >= 0x1cU && c <= 0x1eU)) c = ' ';
        text[count++] = c;
    }
    if (!count) return 0;
    shape(text, count, shaped);
    for (int i = 0; i < count; ++i) mirrored[i] = 0;

    arena_used = 0;
    const SBCodepointSequence sequence = {SBStringEncodingUTF32, text, (SBUInteger)count};
    const SBLevel base = direction == TEXT_LTR ? 0 : direction == TEXT_RTL ? 1
                                                                          : SBLevelDefaultLTR;
    int result = -1;
    SBAlgorithmRef algorithm = SBAlgorithmCreate(&sequence);
    SBParagraphRef paragraph = algorithm
        ? SBAlgorithmCreateParagraph(algorithm, 0, (SBUInteger)count, base) : NULL;
    SBLineRef visual = paragraph
        ? SBParagraphCreateLine(paragraph, 0, SBParagraphGetLength(paragraph)) : NULL;
    SBMirrorLocatorRef locator = visual ? SBMirrorLocatorCreate() : NULL;
    if (locator) {
        SBMirrorLocatorLoadLine(locator, visual, text);
        const SBMirrorAgent *agent = SBMirrorLocatorGetAgent(locator);
        while (SBMirrorLocatorMoveNext(locator))
            if (agent->index < (SBUInteger)count) mirrored[agent->index] = agent->mirror;
        const SBRun *runs = SBLineGetRunsPtr(visual);
        const SBUInteger run_count = SBLineGetRunCount(visual);
        for (SBUInteger r = 0; r < run_count; ++r) {
            const int right_to_left = runs[r].level & 1;
            for (SBUInteger k = 0; k < runs[r].length; ++k) {
                const SBUInteger i = runs[r].offset +
                    (right_to_left ? runs[r].length - 1 - k : k);
                const unsigned int c = mirrored[i] ? mirrored[i] : shaped[i];
                if (c) place(face, c, line);
            }
        }
        result = 0;
        SBMirrorLocatorRelease(locator);
    }
    if (visual) SBLineRelease(visual);
    if (paragraph) SBParagraphRelease(paragraph);
    if (algorithm) SBAlgorithmRelease(algorithm);
    return result;
}

void text_render(const struct text_face *face, const struct text_line *line, int x, int baseline,
                 void (*plot)(void *context, int x, int y, unsigned alpha), void *context)
{
    for (int i = 0; i < line->count; ++i) {
        const struct text_glyph *g = line->item[i].glyph;
        const int left = x + line->item[i].x + g->left, top = baseline - g->top;
        for (int row = 0; row < g->height; ++row)
            for (int col = 0; col < g->width; ++col) {
                const unsigned int index = (unsigned)row * g->width + (unsigned)col;
                const unsigned int packed = face->alpha4[g->offset + (index >> 1)];
                const unsigned int alpha = (index & 1U) ? packed & 15U : packed >> 4;
                if (alpha) plot(context, left + col, top + row, alpha * 17U);
            }
    }
}
