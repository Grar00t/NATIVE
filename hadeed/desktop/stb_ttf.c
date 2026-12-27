/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Freestanding stb_truetype.h wrapper for crisp runtime Arabic and English
 * TrueType glyph rasterization over codec_arena. */
#include "stb_ttf.h"
#include "codecs.h"
#include "text/arabic_forms.h"
#include "text/utf8.h"

/* Freestanding math helpers required by stb_truetype.h (no libm dependency). */
static double ttf_fabs(double x) { return x < 0.0 ? -x : x; }

static double ttf_floor(double x)
{
    if (x >= 4503599627370496.0 || x <= -4503599627370496.0) return x;
    long long i = (long long)x;
    if ((double)i > x) --i;
    return (double)i;
}

static double ttf_ceil(double x)
{
    if (x >= 4503599627370496.0 || x <= -4503599627370496.0) return x;
    long long i = (long long)x;
    if ((double)i < x) ++i;
    return (double)i;
}

static double ttf_sqrt(double x)
{
    if (x <= 0.0) return 0.0;
    double g = x;
    for (int i = 0; i < 24; ++i) g = 0.5 * (g + x / g);
    return g;
}

static double ttf_fmod(double x, double y)
{
    if (y == 0.0) return 0.0;
    const double q = (double)(long long)(x / y);
    return x - q * y;
}

static double ttf_cos(double x)
{
    /* Reduce to [-pi, pi] and evaluate degree-10 Taylor polynomial. */
    const double pi = 3.14159265358979323846;
    const double twopi = 6.28318530717958647692;
    x = ttf_fmod(x, twopi);
    if (x > pi) x -= twopi;
    if (x < -pi) x += twopi;
    const double x2 = x * x;
    return 1.0 - x2 * (0.5 - x2 * (1.0 / 24.0 - x2 * (1.0 / 720.0 - x2 * (1.0 / 40320.0 - x2 / 3628800.0))));
}

static double ttf_acos(double x)
{
    if (x <= -1.0) return 3.14159265358979323846;
    if (x >= 1.0) return 0.0;
    /* Abramowitz & Stegun fast approximation accurate to ~1e-4 (sufficient for cubic curves). */
    const double neg = (x < 0.0) ? 1.0 : 0.0;
    const double ax = ttf_fabs(x);
    double r = -0.0187293;
    r = r * ax + 0.0742610;
    r = r * ax - 0.2121144;
    r = r * ax + 1.5707288;
    r = r * ttf_sqrt(1.0 - ax);
    return neg * (3.14159265358979323846 - 2.0 * r) + r;
}

static double ttf_pow(double base, double exp)
{
    /* stb_truetype only uses pow(x, 1/3) for cubic roots; handle general small exp cleanly. */
    if (base <= 0.0) return 0.0;
    if (ttf_fabs(exp - (1.0 / 3.0)) < 1e-6) {
        double g = base > 1.0 ? base / 3.0 : 1.0;
        for (int i = 0; i < 24; ++i) g = (2.0 * g + base / (g * g)) / 3.0;
        return g;
    }
    return ttf_sqrt(base);
}

static size_t ttf_strlen(const char *s)
{
    size_t n = 0U;
    while (s && s[n]) ++n;
    return n;
}

static void *ttf_memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0U; i < n; ++i) d[i] = s[i];
    return dst;
}

static void *ttf_memset(void *dst, int c, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    for (size_t i = 0U; i < n; ++i) d[i] = (unsigned char)c;
    return dst;
}

static void *ttf_malloc(size_t sz, void *user) { (void)user; return codec_alloc(sz); }
static void ttf_free(void *ptr, void *user) { (void)user; codec_free(ptr); }

#define STBTT_ifloor(x)   ((int)ttf_floor(x))
#define STBTT_iceil(x)    ((int)ttf_ceil(x))
#define STBTT_sqrt(x)     ttf_sqrt(x)
#define STBTT_pow(x, y)   ttf_pow(x, y)
#define STBTT_fmod(x, y)  ttf_fmod(x, y)
#define STBTT_cos(x)      ttf_cos(x)
#define STBTT_acos(x)     ttf_acos(x)
#define STBTT_fabs(x)     ttf_fabs(x)
#define STBTT_malloc(x, u) ttf_malloc((x), (u))
#define STBTT_free(x, u)   ttf_free((x), (u))
#define STBTT_assert(x)    ((void)(x))
#define STBTT_strlen(x)    ttf_strlen(x)
#define STBTT_memcpy       ttf_memcpy
#define STBTT_memset       ttf_memset
#define memcpy             ttf_memcpy
#define memset             ttf_memset

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
#undef memcpy
#undef memset

static int ttf_setup_info(const hadeed_ttf_font_t *font, stbtt_fontinfo *info)
{
    if (!font || !font->valid || !font->data || font->size < 16U) return -1;
    if (!stbtt_InitFont(info, font->data, font->font_offset)) return -1;
    return 0;
}

int hadeed_ttf_init(hadeed_ttf_font_t *font, const unsigned char *ttf_bytes, size_t size)
{
    if (!font || !ttf_bytes || size < 16U) return -1;
    ttf_memset(font, 0, sizeof(*font));
    const int offset = stbtt_GetFontOffsetForIndex(ttf_bytes, 0);
    if (offset < 0 || (size_t)offset >= size) return -1;
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, ttf_bytes, offset)) return -1;
    font->data = ttf_bytes;
    font->size = size;
    font->font_offset = offset;
    stbtt_GetFontVMetrics(&info, &font->ascent, &font->descent, &font->line_gap);
    font->valid = 1;
    return 0;
}

int hadeed_ttf_rasterize_glyph(const hadeed_ttf_font_t *font, uint32_t codepoint,
                               int pixel_height, uint8_t *alpha_out, size_t alpha_cap,
                               hadeed_ttf_glyph_t *out_metrics)
{
    if (!font || !font->valid || pixel_height <= 0 || pixel_height > 256 || !out_metrics)
        return -1;
    stbtt_fontinfo info;
    if (ttf_setup_info(font, &info) != 0) return -1;

    const int glyph = stbtt_FindGlyphIndex(&info, (int)codepoint);
    if (glyph == 0) return -1;

    const float scale = stbtt_ScaleForPixelHeight(&info, (float)pixel_height);
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&info, glyph, &adv, &lsb);

    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBox(&info, glyph, scale, scale, &x0, &y0, &x1, &y1);
    const int gw = x1 - x0;
    const int gh = y1 - y0;

    out_metrics->width = gw > 0 ? gw : 0;
    out_metrics->height = gh > 0 ? gh : 0;
    out_metrics->left = x0;
    out_metrics->top = -y0;
    out_metrics->advance = (int)ttf_floor((double)adv * (double)scale + 0.5);

    if (gw <= 0 || gh <= 0) return 0;
    const size_t need = (size_t)gw * (size_t)gh;
    if (!alpha_out || need > alpha_cap) return -2;

    codec_arena_reset();
    stbtt_MakeGlyphBitmap(&info, alpha_out, gw, gh, gw, scale, scale, glyph);
    return 0;
}

/* Arabic contextual shaping helpers (same Unicode joining rules as desktop/text/text.c). */
static int ttf_is_arabic_mark(uint32_t c)
{
    return (c >= 0x0610U && c <= 0x061AU) || (c >= 0x064BU && c <= 0x065FU) || c == 0x0670U ||
           (c >= 0x06D6U && c <= 0x06DCU) || (c >= 0x06DFU && c <= 0x06E4U) ||
           c == 0x06E7U || c == 0x06E8U || (c >= 0x06EAU && c <= 0x06EDU);
}

static const struct arabic_letter *ttf_arabic_letter(uint32_t c)
{
    int lo = 0, hi = ARABIC_LETTER_COUNT - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (arabic_letters[mid].code == c) return &arabic_letters[mid];
        if (arabic_letters[mid].code < c) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static int ttf_joins_fwd(uint32_t c)
{
    const struct arabic_letter *l = ttf_arabic_letter(c);
    return c == 0x0640U || c == 0x200DU || (l && l->initial);
}

static int ttf_joins_bwd(uint32_t c)
{
    const struct arabic_letter *l = ttf_arabic_letter(c);
    return c == 0x0640U || c == 0x200DU || (l && l->final);
}

static uint32_t ttf_lam_alef(uint32_t alef, int joined)
{
    const uint32_t base = alef == 0x0622U ? 0xFEF5U : alef == 0x0623U ? 0xFEF7U
                        : alef == 0x0625U ? 0xFEF9U : alef == 0x0627U ? 0xFEFBU : 0U;
    return base ? base + (joined ? 1U : 0U) : 0U;
}

static int ttf_is_arabic_cp(uint32_t c)
{
    return (c >= 0x0600U && c <= 0x06FFU) || (c >= 0xFB50U && c <= 0xFDFFU) ||
           (c >= 0xFE70U && c <= 0xFEFFU);
}

int hadeed_ttf_draw_utf8(const hadeed_ttf_font_t *latin_font,
                         const hadeed_ttf_font_t *arabic_font,
                         const char *utf8, int pixel_height, int rtl,
                         int x, int baseline,
                         void (*plot)(void *ctx, int px, int py, unsigned alpha),
                         void *ctx)
{
    if (!utf8 || pixel_height <= 0 || pixel_height > 128) return -1;
    if ((!latin_font || !latin_font->valid) && (!arabic_font || !arabic_font->valid)) return -1;

    uint32_t cps[256];
    uint32_t shaped[256];
    int count = 0;
    for (const unsigned char *p = (const unsigned char *)utf8; *p && count < 256; ) {
        cps[count++] = utf8_decode(&p);
    }
    if (count == 0) return 0;

    int prev = -1;
    for (int i = 0; i < count; ++i) {
        const uint32_t c = cps[i];
        if (ttf_is_arabic_mark(c)) { shaped[i] = 0U; continue; }
        int next = i + 1;
        while (next < count && ttf_is_arabic_mark(cps[next])) ++next;
        const int before = prev >= 0 && ttf_joins_fwd(cps[prev]) && ttf_joins_bwd(c);
        if (c == 0x0644U && next < count) {
            const uint32_t lig = ttf_lam_alef(cps[next], before);
            if (lig) {
                shaped[i] = lig;
                for (int j = i + 1; j <= next; ++j) shaped[j] = 0U;
                prev = next;
                i = next;
                continue;
            }
        }
        const int after = next < count && ttf_joins_fwd(c) && ttf_joins_bwd(cps[next]);
        const struct arabic_letter *l = ttf_arabic_letter(c);
        uint32_t form = c;
        if (l) {
            form = before && after ? l->medial : before ? l->final
                 : after ? l->initial : l->isolated;
            if (!form) form = c;
        }
        shaped[i] = (c == 0x200CU || c == 0x200DU) ? 0U : form;
        prev = i;
    }

    uint8_t glyph_buf[128U * 128U];
    int pen_x = 0;
    for (int idx = 0; idx < count; ++idx) {
        const int k = rtl ? (count - 1 - idx) : idx;
        const uint32_t c = shaped[k];
        if (c == 0U) continue;

        const hadeed_ttf_font_t *primary = ttf_is_arabic_cp(c) ? arabic_font : latin_font;
        const hadeed_ttf_font_t *secondary = ttf_is_arabic_cp(c) ? latin_font : arabic_font;
        hadeed_ttf_glyph_t gm;
        int rc = -1;
        if (primary && primary->valid) {
            rc = hadeed_ttf_rasterize_glyph(primary, c, pixel_height, glyph_buf, sizeof(glyph_buf), &gm);
        }
        if (rc != 0 && secondary && secondary->valid) {
            rc = hadeed_ttf_rasterize_glyph(secondary, c, pixel_height, glyph_buf, sizeof(glyph_buf), &gm);
        }
        if (rc != 0) continue;

        if (plot && gm.width > 0 && gm.height > 0) {
            const int gx = x + pen_x + gm.left;
            const int gy = baseline - gm.top;
            for (int row = 0; row < gm.height; ++row) {
                for (int col = 0; col < gm.width; ++col) {
                    const uint8_t a = glyph_buf[(size_t)row * (size_t)gm.width + (size_t)col];
                    if (a != 0U) plot(ctx, gx + col, gy + row, (unsigned)a);
                }
            }
        }
        pen_x += gm.advance;
    }
    return pen_x;
}
