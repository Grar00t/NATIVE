/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see LICENSE.
 *
 * Lexbor's port layer (memory over the decoder arena, no file system) and the
 * one thing the Viewer asks of it: the readable text of an HTML document. */
#include "codecs.h"
#include <lexbor/core/fs.h>
#include <lexbor/dom/interfaces/text.h>
#include <lexbor/html/interfaces/document.h>
#include <lexbor/html/parser.h>
#include <lexbor/tag/const.h>

void *lexbor_malloc(size_t size) { return codec_alloc(size ? size : 1U); }
void *lexbor_realloc(void *dst, size_t size) { return codec_realloc(dst, size ? size : 1U); }

void *lexbor_calloc(size_t num, size_t size)
{
    if (size && num > CODEC_ARENA_BYTES / size) return NULL;
    const size_t total = num && size ? num * size : 1U;
    unsigned char *const p = codec_alloc(total);
    if (p)
        for (size_t i = 0; i < total; ++i) p[i] = 0;
    return p;
}

void *lexbor_free(void *dst)
{
    codec_free(dst);
    return NULL;
}

lxb_status_t lexbor_memory_setup(lexbor_memory_malloc_f new_malloc, lexbor_memory_realloc_f new_realloc,
                                 lexbor_memory_calloc_f new_calloc, lexbor_memory_free_f new_free)
{
    (void)new_malloc; (void)new_realloc; (void)new_calloc; (void)new_free;
    return LXB_STATUS_ERROR; /* the arena is the only memory there is */
}

lxb_status_t lexbor_fs_dir_read(const lxb_char_t *dirpath, lexbor_fs_dir_opt_t opt,
                                lexbor_fs_dir_file_f callback, void *ctx)
{
    (void)dirpath; (void)opt; (void)callback; (void)ctx;
    return LXB_STATUS_ERROR;
}

lexbor_fs_file_type_t lexbor_fs_file_type(const lxb_char_t *full_path)
{
    (void)full_path;
    return LEXBOR_FS_FILE_TYPE_UNDEF;
}

lxb_char_t *lexbor_fs_file_easy_read(const lxb_char_t *full_path, size_t *len)
{
    (void)full_path;
    if (len) *len = 0;
    return NULL;
}

#ifdef HADEED_FREESTANDING_LIBC
/* What the vendored libraries need of a C library and nothing else gives. */
void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    while (n--) {
        if (*p == (unsigned char)c) return (void *)(size_t)p;
        ++p;
    }
    return NULL;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; --n, ++x, ++y)
        if (*x != *y) return *x - *y;
    return 0;
}
#endif

/* ---- from a document to lines */

struct lines {
    char *out;
    size_t capacity, used;
    int open, space; /* a line is being written; a space is owed to it */
};

static void line_end(struct lines *l)
{
    if (l->open) l->out[l->used++] = '\n'; /* put() keeps one byte for it */
    l->open = l->space = 0;
}

static void put(struct lines *l, char style, unsigned char c)
{
    if (!l->open) {
        if (l->capacity - l->used < 3U) return;
        l->out[l->used++] = style;
        l->open = 1;
        l->space = 0;
    }
    if (l->space && l->capacity - l->used > 2U) l->out[l->used++] = ' ';
    l->space = 0;
    if (l->capacity - l->used > 1U) l->out[l->used++] = (char)c;
}

static int is_heading(lxb_tag_id_t tag)
{
    return tag == LXB_TAG_H1 || tag == LXB_TAG_H2 || tag == LXB_TAG_H3 || tag == LXB_TAG_H4 ||
           tag == LXB_TAG_H5 || tag == LXB_TAG_H6 || tag == LXB_TAG_TITLE;
}

static int is_block(lxb_tag_id_t tag)
{
    static const lxb_tag_id_t blocks[] = {
        LXB_TAG_P, LXB_TAG_DIV, LXB_TAG_BR, LXB_TAG_LI, LXB_TAG_UL, LXB_TAG_OL, LXB_TAG_TR,
        LXB_TAG_TABLE, LXB_TAG_SECTION, LXB_TAG_ARTICLE, LXB_TAG_HEADER, LXB_TAG_FOOTER,
        LXB_TAG_NAV, LXB_TAG_ASIDE, LXB_TAG_MAIN, LXB_TAG_BLOCKQUOTE, LXB_TAG_PRE, LXB_TAG_HR,
        LXB_TAG_DL, LXB_TAG_DT, LXB_TAG_DD, LXB_TAG_FIGURE, LXB_TAG_FIGCAPTION, LXB_TAG_FORM};
    if (is_heading(tag)) return 1;
    for (size_t i = 0; i < sizeof blocks / sizeof *blocks; ++i)
        if (tag == blocks[i]) return 1;
    return 0;
}

/* What the lines inside node look like, by its nearest styled ancestor. */
static char style_of(const lxb_dom_node_t *node)
{
    for (node = node->parent; node; node = node->parent) {
        if (node->type != LXB_DOM_NODE_TYPE_ELEMENT) continue;
        if (is_heading(node->local_name)) return 'h';
        if (node->local_name == LXB_TAG_LI) return 'l';
        if (node->local_name == LXB_TAG_PRE) return 'f';
    }
    return 'p';
}

static void text_node(struct lines *l, lxb_dom_node_t *node)
{
    const lexbor_str_t *const s = &lxb_dom_interface_text(node)->char_data.data;
    const char style = style_of(node);
    for (size_t i = 0; i < s->length; ++i) {
        const unsigned char c = s->data[i];
        if (style == 'f' && c == '\n') {
            line_end(l);
        } else if (c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f') {
            if (style == 'f') put(l, style, ' ');
            else l->space = l->open;
        } else if (c >= 0x20U && c != 0x7fU) {
            put(l, style, c);
        }
    }
}

long hadeed_html_text(const void *bytes, size_t size, char *out, size_t capacity)
{
    if (!bytes || !out || capacity < 4U) return -1;
    codec_arena_reset();
    lxb_html_document_t *const document = lxb_html_document_create();
    if (!document || lxb_html_document_parse(document, bytes, size) != LXB_STATUS_OK) return -1;

    struct lines l = {out, capacity, 0, 0, 0};
    lxb_dom_node_t *const root = lxb_dom_interface_node(document);
    /* Without recursion: nesting depth is the file's choice, the stack is not. */
    for (lxb_dom_node_t *node = root->first_child; node && node != root;) {
        int enter = 1;
        if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            const lxb_tag_id_t tag = node->local_name;
            if (tag == LXB_TAG_SCRIPT || tag == LXB_TAG_STYLE || tag == LXB_TAG_TEMPLATE) enter = 0;
            if (is_block(tag)) line_end(&l);
            if (tag == LXB_TAG_TD || tag == LXB_TAG_TH) l.space = l.open;
        } else if (node->type == LXB_DOM_NODE_TYPE_TEXT) {
            text_node(&l, node);
        }
        if (enter && node->first_child) {
            node = node->first_child;
            continue;
        }
        while (node != root) {
            if (node->type == LXB_DOM_NODE_TYPE_ELEMENT && is_block(node->local_name)) line_end(&l);
            if (node->next) {
                node = node->next;
                break;
            }
            node = node->parent;
        }
    }
    line_end(&l);
    return (long)l.used; /* the document goes with the next reset */
}
