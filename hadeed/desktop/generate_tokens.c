/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 * Generates build/desktop/c11_tokens.h from DTCG c11.tokens.json. */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TOKEN_FILE (1024U * 1024U)
#define MAX_ALIAS_DEPTH 8
#define MAX_JSON_DEPTH 32

enum jtype { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

struct jval {
    enum jtype type;
    char *str;
    struct {
        char **keys;
        struct jval **vals;
        size_t len, cap;
    } obj;
    struct {
        struct jval **items;
        size_t len, cap;
    } arr;
};

struct parser {
    const char *src;
    size_t pos, len;
    int depth;
};

static char *xstrndup(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1U);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void jfree(struct jval *v)
{
    if (!v) return;
    free(v->str);
    if (v->type == J_OBJ) {
        for (size_t i = 0; i < v->obj.len; ++i) {
            free(v->obj.keys[i]);
            jfree(v->obj.vals[i]);
        }
        free(v->obj.keys);
        free(v->obj.vals);
    } else if (v->type == J_ARR) {
        for (size_t i = 0; i < v->arr.len; ++i) jfree(v->arr.items[i]);
        free(v->arr.items);
    }
    free(v);
}

static void skip_ws(struct parser *p)
{
    while (p->pos < p->len) {
        const char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++p->pos;
        else break;
    }
}

static char *parse_raw_string(struct parser *p)
{
    if (p->pos >= p->len || p->src[p->pos] != '"') return NULL;
    ++p->pos;
    size_t cap = 64, n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;

    while (p->pos < p->len) {
        char c = p->src[p->pos++];
        if (c == '"') {
            buf[n] = '\0';
            return buf;
        }
        if (c == '\\') {
            if (p->pos >= p->len) { free(buf); return NULL; }
            const char e = p->src[p->pos++];
            switch (e) {
            case '"': case '\\': case '/': c = e; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u':
                if (p->pos + 4U > p->len) { free(buf); return NULL; }
                p->pos += 4U;
                c = '?';
                break;
            default: free(buf); return NULL;
            }
        }
        if (n + 2U > cap) {
            cap *= 2U;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        buf[n++] = c;
    }
    free(buf);
    return NULL;
}

static struct jval *parse_val(struct parser *p);

static struct jval *parse_obj(struct parser *p)
{
    ++p->pos;
    struct jval *v = (struct jval *)calloc(1U, sizeof *v);
    if (!v) return NULL;
    v->type = J_OBJ;

    skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') { ++p->pos; return v; }

    for (;;) {
        skip_ws(p);
        char *key = parse_raw_string(p);
        if (!key) { jfree(v); return NULL; }
        skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            free(key); jfree(v); return NULL;
        }
        ++p->pos;
        struct jval *child = parse_val(p);
        if (!child) { free(key); jfree(v); return NULL; }

        if (v->obj.len == v->obj.cap) {
            const size_t ncap = v->obj.cap ? v->obj.cap * 2U : 8U;
            char **nk = (char **)realloc(v->obj.keys, ncap * sizeof *nk);
            struct jval **nv = (struct jval **)realloc(v->obj.vals, ncap * sizeof *nv);
            if (!nk || !nv) {
                free(nk ? nk : v->obj.keys);
                free(nv ? nv : v->obj.vals);
                free(key); jfree(child);
                v->obj.keys = NULL; v->obj.vals = NULL; v->obj.len = 0;
                jfree(v);
                return NULL;
            }
            v->obj.keys = nk;
            v->obj.vals = nv;
            v->obj.cap = ncap;
        }
        v->obj.keys[v->obj.len] = key;
        v->obj.vals[v->obj.len] = child;
        ++v->obj.len;

        skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') { ++p->pos; continue; }
        if (p->pos < p->len && p->src[p->pos] == '}') { ++p->pos; return v; }
        jfree(v);
        return NULL;
    }
}

static struct jval *parse_arr(struct parser *p)
{
    ++p->pos;
    struct jval *v = (struct jval *)calloc(1U, sizeof *v);
    if (!v) return NULL;
    v->type = J_ARR;

    skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') { ++p->pos; return v; }

    for (;;) {
        struct jval *item = parse_val(p);
        if (!item) { jfree(v); return NULL; }
        if (v->arr.len == v->arr.cap) {
            const size_t ncap = v->arr.cap ? v->arr.cap * 2U : 8U;
            struct jval **ni = (struct jval **)realloc(v->arr.items, ncap * sizeof *ni);
            if (!ni) { jfree(item); jfree(v); return NULL; }
            v->arr.items = ni;
            v->arr.cap = ncap;
        }
        v->arr.items[v->arr.len++] = item;

        skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') { ++p->pos; continue; }
        if (p->pos < p->len && p->src[p->pos] == ']') { ++p->pos; return v; }
        jfree(v);
        return NULL;
    }
}

static struct jval *parse_val(struct parser *p)
{
    if (p->depth >= MAX_JSON_DEPTH) return NULL;
    skip_ws(p);
    if (p->pos >= p->len) return NULL;
    const char c = p->src[p->pos];

    if (c == '{') {
        ++p->depth;
        struct jval *v = parse_obj(p);
        --p->depth;
        return v;
    }
    if (c == '[') {
        ++p->depth;
        struct jval *v = parse_arr(p);
        --p->depth;
        return v;
    }
    if (c == '"') {
        char *s = parse_raw_string(p);
        if (!s) return NULL;
        struct jval *v = (struct jval *)calloc(1U, sizeof *v);
        if (!v) { free(s); return NULL; }
        v->type = J_STR;
        v->str = s;
        return v;
    }
    if (c == 't' && p->pos + 4U <= p->len && memcmp(p->src + p->pos, "true", 4U) == 0) {
        p->pos += 4U;
        struct jval *v = (struct jval *)calloc(1U, sizeof *v);
        if (v) v->type = J_BOOL;
        return v;
    }
    if (c == 'f' && p->pos + 5U <= p->len && memcmp(p->src + p->pos, "false", 5U) == 0) {
        p->pos += 5U;
        struct jval *v = (struct jval *)calloc(1U, sizeof *v);
        if (v) v->type = J_BOOL;
        return v;
    }
    if (c == 'n' && p->pos + 4U <= p->len && memcmp(p->src + p->pos, "null", 4U) == 0) {
        p->pos += 4U;
        struct jval *v = (struct jval *)calloc(1U, sizeof *v);
        if (v) v->type = J_NULL;
        return v;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        const size_t start = p->pos;
        if (p->src[p->pos] == '-') ++p->pos;
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) ++p->pos;
        if (p->pos < p->len && p->src[p->pos] == '.') {
            ++p->pos;
            while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) ++p->pos;
        }
        if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
            ++p->pos;
            if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) ++p->pos;
            while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) ++p->pos;
        }
        char *s = xstrndup(p->src + start, p->pos - start);
        if (!s) return NULL;
        struct jval *v = (struct jval *)calloc(1U, sizeof *v);
        if (!v) { free(s); return NULL; }
        v->type = J_NUM;
        v->str = s;
        return v;
    }
    return NULL;
}

static struct jval *jgetn(const struct jval *obj, const char *key, size_t n)
{
    if (!obj || obj->type != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->obj.len; ++i) {
        if (strlen(obj->obj.keys[i]) == n && memcmp(obj->obj.keys[i], key, n) == 0)
            return obj->obj.vals[i];
    }
    return NULL;
}

static struct jval *jget(const struct jval *obj, const char *key)
{
    return jgetn(obj, key, strlen(key));
}

static struct jval *walk_path(struct jval *root, const char *path)
{
    struct jval *cur = root;
    const char *p = path;
    while (cur && *p) {
        const char *dot = strchr(p, '.');
        const size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (!len) return NULL;
        cur = jgetn(cur, p, len);
        if (!dot) break;
        p = dot + 1;
    }
    return cur;
}

struct rgb {
    unsigned r, g, b;
};

static int parse_hex_byte(const char *s, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 2; ++i) {
        const unsigned char c = (unsigned char)s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static int parse_hex_color(const char *hex, struct rgb *out)
{
    if (!hex || hex[0] != '#' || strlen(hex) != 7) return -1;
    if (parse_hex_byte(hex + 1, &out->r) != 0) return -1;
    if (parse_hex_byte(hex + 3, &out->g) != 0) return -1;
    if (parse_hex_byte(hex + 5, &out->b) != 0) return -1;
    return 0;
}

static int resolve_color(struct jval *root, const char *path, struct rgb *out)
{
    char ref[256];
    if (strlen(path) >= sizeof ref) return -1;
    strcpy(ref, path);

    for (int depth = 0; depth < MAX_ALIAS_DEPTH; ++depth) {
        struct jval *node = walk_path(root, ref);
        struct jval *val = jget(node, "$value");
        if (!val) return -1;
        if (val->type == J_STR) {
            const char *s = val->str;
            const size_t n = strlen(s);
            if (n < 3 || s[0] != '{' || s[n - 1] != '}' || n - 2 >= sizeof ref)
                return -1;
            memcpy(ref, s + 1, n - 2);
            ref[n - 2] = '\0';
            continue;
        }
        if (val->type == J_OBJ) {
            struct jval *hex = jget(val, "hex");
            if (!hex || hex->type != J_STR) return -1;
            return parse_hex_color(hex->str, out);
        }
        return -1;
    }
    return -1;
}

static int resolve_dimension(struct jval *root, const char *path, int *out)
{
    struct jval *node = walk_path(root, path);
    struct jval *val = jget(node, "$value");
    struct jval *num = jget(val, "value");
    if (!num || num->type != J_NUM) return -1;
    char *end = NULL;
    const long v = strtol(num->str, &end, 10);
    if (!end || *end != '\0') return -1;
    *out = (int)v;
    return 0;
}

static struct jval *load_json(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "generate-tokens: cannot open %s\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    const long sz = ftell(f);
    if (sz <= 0 || (unsigned long)sz > MAX_TOKEN_FILE) { fclose(f); return NULL; }
    rewind(f);

    char *buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(f); return NULL; }
    const size_t got = fread(buf, 1U, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }
    buf[sz] = '\0';

    struct parser p = {buf, 0, (size_t)sz, 0};
    struct jval *root = parse_val(&p);
    skip_ws(&p);
    if (!root || p.pos != p.len) {
        jfree(root);
        free(buf);
        fprintf(stderr, "generate-tokens: invalid JSON in %s\n", path);
        return NULL;
    }
    free(buf);
    return root;
}

/* WCAG 2.x relative luminance and contrast ratio of two opaque sRGB colours. */
static double luminance(struct rgb c)
{
    const unsigned raw[3] = {c.r, c.g, c.b};
    double lin[3];
    for (int i = 0; i < 3; ++i) {
        const double v = raw[i] / 255.0;
        lin[i] = v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2];
}

static double contrast_ratio(struct rgb a, struct rgb b)
{
    const double la = luminance(a), lb = luminance(b);
    return la > lb ? (la + 0.05) / (lb + 0.05) : (lb + 0.05) / (la + 0.05);
}

/* Every pair declared in sa.c11.contrastPairs must resolve and meet its minimum.
 * A missing or empty list is a failure. */
static int check_contrast(struct jval *root, size_t *checked)
{
    const struct jval *pairs = jget(jget(root, "$extensions"), "sa.c11.contrastPairs");
    if (!pairs || pairs->type != J_ARR || !pairs->arr.len) {
        fprintf(stderr, "generate-tokens: sa.c11.contrastPairs is missing or empty\n");
        return 1;
    }
    int failed = 0;
    for (size_t i = 0; i < pairs->arr.len; ++i) {
        const struct jval *pair = pairs->arr.items[i];
        const struct jval *fg = jget(pair, "fg"), *bg = jget(pair, "bg");
        const struct jval *min = jget(pair, "min");
        struct rgb f, b;
        if (!fg || fg->type != J_STR || !bg || bg->type != J_STR ||
            !min || min->type != J_NUM ||
            resolve_color(root, fg->str, &f) != 0 || resolve_color(root, bg->str, &b) != 0) {
            fprintf(stderr, "generate-tokens: contrast pair %zu is malformed\n", i);
            return 1;
        }
        const double need = strtod(min->str, NULL), got = contrast_ratio(f, b);
        if (!(need >= 1.0 && need <= 21.0)) {
            fprintf(stderr, "generate-tokens: contrast pair %zu has min %s\n", i, min->str);
            return 1;
        }
        if (got < need) {
            fprintf(stderr, "generate-tokens: %s on %s is %.2f:1, needs %.1f:1\n",
                    fg->str, bg->str, got, need);
            failed = 1;
        }
    }
    if (checked) *checked = pairs->arr.len;
    return failed;
}

static int contrast_self_test(void)
{
    const struct rgb black = {0, 0, 0}, white = {255, 255, 255};
    const struct rgb pass = {0x76, 0x76, 0x76}, fail = {0x77, 0x77, 0x77};
    if (fabs(contrast_ratio(black, white) - 21.0) > 0.001 ||
        contrast_ratio(pass, white) < 4.5 || contrast_ratio(fail, white) >= 4.5) {
        fprintf(stderr, "generate-tokens: contrast formula is wrong\n");
        return 1;
    }
    return 0;
}

struct color_entry {
    const char *macro;
    const char *path;
};

static const struct color_entry color_table[] = {
    {"C11_LIGHT_SURFACE",        "color.theme.light.surface"},
    {"C11_LIGHT_SURFACE_RAISED", "color.theme.light.surfaceRaised"},
    {"C11_LIGHT_BORDER",         "color.theme.light.border"},
    {"C11_LIGHT_BORDER_STRONG",  "color.theme.light.borderStrong"},
    {"C11_LIGHT_TEXT",           "color.theme.light.text"},
    {"C11_LIGHT_TEXT_MUTED",     "color.theme.light.textMuted"},
    {"C11_LIGHT_ACCENT",         "color.theme.light.accent"},
    {"C11_LIGHT_ACCENT_TEXT",    "color.theme.light.accentText"},
    {"C11_LIGHT_ON_ACCENT",      "color.theme.light.onAccent"},
    {"C11_LIGHT_FOCUS_RING",     "color.theme.light.focusRing"},
    {"C11_LIGHT_METER_TRACK",    "color.theme.light.meterTrack"},
    {"C11_LIGHT_METER_FILL",     "color.theme.light.meterFill"},
    {"C11_DARK_SURFACE",         "color.theme.dark.surface"},
    {"C11_DARK_SURFACE_RAISED",  "color.theme.dark.surfaceRaised"},
    {"C11_DARK_BORDER",          "color.theme.dark.border"},
    {"C11_DARK_BORDER_STRONG",   "color.theme.dark.borderStrong"},
    {"C11_DARK_TEXT",            "color.theme.dark.text"},
    {"C11_DARK_TEXT_MUTED",      "color.theme.dark.textMuted"},
    {"C11_DARK_ACCENT",          "color.theme.dark.accent"},
    {"C11_DARK_ACCENT_TEXT",     "color.theme.dark.accentText"},
    {"C11_DARK_ON_ACCENT",       "color.theme.dark.onAccent"},
    {"C11_DARK_FOCUS_RING",      "color.theme.dark.focusRing"},
    {"C11_DARK_METER_TRACK",     "color.theme.dark.meterTrack"},
    {"C11_DARK_METER_FILL",      "color.theme.dark.meterFill"},
    {"C11_EMBER_300",            "color.primitive.ember.300"},
    {"C11_EMBER_500",            "color.primitive.ember.500"},
    {"C11_EMBER_600",            "color.primitive.ember.600"},
    {"C11_EMBER_700",            "color.primitive.ember.700"},
    {"C11_EMBER_800",            "color.primitive.ember.800"},
    {"C11_SAND_50",              "color.primitive.sand.50"},
    {"C11_SAND_100",             "color.primitive.sand.100"},
    {"C11_SAND_200",             "color.primitive.sand.200"},
    {"C11_SAND_600",             "color.primitive.sand.600"},
    {"C11_INK_900",              "color.primitive.ink.900"},
    {"C11_INK_600",              "color.primitive.ink.600"},
    {"C11_CHARCOAL_950",         "color.primitive.charcoal.950"},
    {"C11_CHARCOAL_800",         "color.primitive.charcoal.800"},
    {"C11_SILVER_400",           "color.primitive.silver.400"},
};

struct dim_entry {
    const char *macro;
    const char *path;
};

static const struct dim_entry dim_table[] = {
    {"C11_SPACE_1",   "space.1"},
    {"C11_SPACE_2",   "space.2"},
    {"C11_SPACE_3",   "space.3"},
    {"C11_SPACE_4",   "space.4"},
    {"C11_SPACE_6",   "space.6"},
    {"C11_SPACE_8",   "space.8"},
    {"C11_RADIUS_SM", "radius.sm"},
    {"C11_RADIUS_MD", "radius.md"},
    {"C11_RADIUS_LG", "radius.lg"},
};

/* The runtime shell palettes: one struct member and one token name per colour. */
static const struct {
    const char *member;
    const char *token;
} shell_table[] = {
    {"bg_desktop", "bgDesktop"},       {"grid", "grid"},
    {"bg_surface", "bgSurface"},       {"bg_panel", "bgPanel"},
    {"text_primary", "textPrimary"},   {"text_muted", "textMuted"},
    {"border_subtle", "borderSubtle"}, {"border_control", "borderControl"},
    {"accent", "accent"},              {"accent_text", "accentText"},
    {"term_bg", "termBg"},             {"term_fg", "termFg"},
    {"term_prompt", "termPrompt"},     {"cursor_edge", "cursorEdge"},
    {"cursor_fill", "cursorFill"},
};
#define SHELL_COLORS (sizeof shell_table / sizeof shell_table[0])

static const char *const theme_names[] = {"light", "dark"};
#define THEME_NAMES (sizeof theme_names / sizeof theme_names[0])

static int resolve_shell(struct jval *root, const char *theme, const char *token, struct rgb *out)
{
    char path[128];
    const int n = snprintf(path, sizeof path, "color.shell.%s.%s", theme, token);
    if (n < 0 || (size_t)n >= sizeof path || resolve_color(root, path, out) != 0) {
        fprintf(stderr, "generate-tokens: unresolved color.shell.%s.%s\n", theme, token);
        return 1;
    }
    return 0;
}

static int check_shell(struct jval *root)
{
    struct rgb c;
    for (size_t t = 0; t < THEME_NAMES; ++t)
        for (size_t i = 0; i < SHELL_COLORS; ++i)
            if (resolve_shell(root, theme_names[t], shell_table[i].token, &c) != 0) return 1;
    return 0;
}

static int emit_palettes(struct jval *root, FILE *out)
{
    fprintf(out, "\nenum { THEME_LIGHT, THEME_DARK, THEME_COUNT };\n\nstruct palette {\n");
    for (size_t i = 0; i < SHELL_COLORS; ++i) fprintf(out, "    u32 %s;\n", shell_table[i].member);
    fprintf(out, "};\n\nstatic const struct palette palette[THEME_COUNT] = {\n");
    for (size_t t = 0; t < THEME_NAMES; ++t) {
        fprintf(out, "    { /* %s */\n", theme_names[t]);
        for (size_t i = 0; i < SHELL_COLORS; ++i) {
            struct rgb c;
            if (resolve_shell(root, theme_names[t], shell_table[i].token, &c) != 0) return 1;
            fprintf(out, "        .%s = THEME_RGB(%uU, %uU, %uU),\n",
                    shell_table[i].member, c.r, c.g, c.b);
        }
        fprintf(out, "    },\n");
    }
    fprintf(out, "};\n");
    return 0;
}

static int run_test(struct jval *root)
{
    struct rgb c;
    int d = 0;
    for (size_t i = 0; i < sizeof color_table / sizeof color_table[0]; ++i) {
        if (resolve_color(root, color_table[i].path, &c) != 0) {
            fprintf(stderr, "generate-tokens: unresolved color %s\n", color_table[i].path);
            return 1;
        }
    }
    for (size_t i = 0; i < sizeof dim_table / sizeof dim_table[0]; ++i) {
        if (resolve_dimension(root, dim_table[i].path, &d) != 0) {
            fprintf(stderr, "generate-tokens: unresolved dimension %s\n", dim_table[i].path);
            return 1;
        }
    }
    if (resolve_color(root, "color.theme.light.surface", &c) != 0 ||
        c.r != 0xFFU || c.g != 0xF6U || c.b != 0xEEU) {
        fprintf(stderr, "generate-tokens: unexpected light.surface\n");
        return 1;
    }
    if (resolve_color(root, "color.theme.light.accent", &c) != 0 ||
        c.r != 0xFAU || c.g != 0x7AU || c.b != 0x0AU) {
        fprintf(stderr, "generate-tokens: unexpected light.accent\n");
        return 1;
    }
    size_t pairs = 0;
    if (check_shell(root) != 0) return 1;
    if (contrast_self_test() != 0 || check_contrast(root, &pairs) != 0) return 1;
    printf("C11_CONTRAST_TEST=PASS pairs=%zu\n", pairs);
    printf("C11_TOKENS_TEST=PASS count=%zu\n",
           (sizeof color_table / sizeof color_table[0]) +
           (sizeof dim_table / sizeof dim_table[0]));
    return 0;
}

static int emit_header(struct jval *root, const char *out_path)
{
    if (check_contrast(root, NULL) != 0) return 1;
    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "generate-tokens: cannot write %s\n", out_path);
        return 1;
    }
    fprintf(out, "/* Generated from c11.tokens.json; do not edit by hand. */\n"
                 "#ifndef HADEED_C11_TOKENS_H\n"
                 "#define HADEED_C11_TOKENS_H\n\n");
    for (size_t i = 0; i < sizeof color_table / sizeof color_table[0]; ++i) {
        struct rgb c;
        if (resolve_color(root, color_table[i].path, &c) != 0) {
            fclose(out);
            fprintf(stderr, "generate-tokens: failed on %s\n", color_table[i].path);
            return 1;
        }
        fprintf(out, "#define %-26s THEME_RGB(%uU, %uU, %uU)\n",
                color_table[i].macro, c.r, c.g, c.b);
    }
    fprintf(out, "\n");
    for (size_t i = 0; i < sizeof dim_table / sizeof dim_table[0]; ++i) {
        int val = 0;
        if (resolve_dimension(root, dim_table[i].path, &val) != 0) {
            fclose(out);
            fprintf(stderr, "generate-tokens: failed on %s\n", dim_table[i].path);
            return 1;
        }
        fprintf(out, "#define %-26s %d\n", dim_table[i].macro, val);
    }
    if (emit_palettes(root, out) != 0) {
        fclose(out);
        return 1;
    }
    fprintf(out, "\n#endif\n");
    if (fclose(out) != 0) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    const int test_mode = (argc == 3 && strcmp(argv[1], "--test") == 0);
    if (!test_mode && argc != 3) {
        fprintf(stderr, "usage: generate-tokens [--test] INPUT.json [OUTPUT.h]\n");
        return 2;
    }
    const char *in_path = test_mode ? argv[2] : argv[1];
    struct jval *root = load_json(in_path);
    if (!root) return 1;
    const int rc = test_mode ? run_test(root) : emit_header(root, argv[2]);
    jfree(root);
    return rc;
}
