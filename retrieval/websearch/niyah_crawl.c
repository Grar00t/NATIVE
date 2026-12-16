/* niyah_crawl.c - polite, event-driven web crawler. C11 + libcurl (multi interface).
 *
 * One thread drives hundreds of transfers through curl_multi, so a slow host or a slow
 * DNS lookup never blocks the others (the threaded resolver runs DNS off the loop).
 *
 *  - one connection per host, a delay between requests to the same host, robots.txt
 *    (RFC 9309, via niyah_robots_path_allowed) and its Crawl-delay
 *  - https first, falls back to http once per host when TLS/connect fails
 *  - stops reading non-HTML bodies at the header, caps body size, gzip/br/zstd accepted
 *  - SSRF guard: never connects to private, loopback or link-local addresses
 *  - link filter: media/binary extensions, social/tracker hosts, login/cart traps,
 *    overlong or repetitive URLs; per-host page cap and depth limit
 *  - scope "arabic" (default): drops hosts whose first page is not Arabic and only
 *    follows external links from Arabic pages or into Arab ccTLDs
 *  - windows-1256 / iso-8859-6 pages are converted to UTF-8 (iconv)
 *  - JSONL out: url, final_url, status, depth, lang, title, description, arabic ratio, text
 *
 * Build: cc -std=c11 -O2 -Wall -Wextra -o niyah_crawl niyah_crawl.c niyah_url.c niyah_crawler.c -lcurl
 */
#define _GNU_SOURCE /* strcasestr */
#include "niyah_crawler.h"
#include "niyah_url.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <iconv.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ options */

typedef enum { SCOPE_ARABIC = 0, SCOPE_SAME_HOST = 1, SCOPE_ANY = 2 } Scope;

static struct {
    const char *seeds_path, *out_path, *user_agent, *robots_token;
    long concurrency, delay_ms, connect_ms, timeout_ms, report_sec;
    long max_per_host, max_depth, max_text, dns_concurrency;
    size_t max_bytes;
    uint64_t limit;
    Scope scope;
    bool store_text;
    double keep_arabic;       /* 0 keeps every page */
} O = {
    .seeds_path = NULL, .out_path = "crawl.jsonl",
    .user_agent = "NiyahBot/1.0 (+https://github.com/Grar00t/NATIVE/blob/main/docs/crawl-policy.md)", .robots_token = "NiyahBot",
    .concurrency = 256, .delay_ms = 1000, .connect_ms = 4000, .timeout_ms = 12000, .report_sec = 5,
    .max_per_host = 100, .max_depth = 3, .max_text = 20000, .dns_concurrency = 24,
    .max_bytes = 2u * 1024u * 1024u, .limit = 1000000, .scope = SCOPE_ARABIC, .store_text = true,
};

/* ------------------------------------------------------------------ small utils */

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint64_t fnv1a(const void *p, size_t n) {
    const unsigned char *s = p;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= s[i]; h *= 1099511628211ull; }
    return h ? h : 1;
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) { fputs("out of memory\n", stderr); exit(2); }
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) { fputs("out of memory\n", stderr); exit(2); }
    return p;
}
static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = xmalloc(n);
    memcpy(d, s, n);
    return d;
}

typedef struct { char *p; size_t n, cap; } Buf;

static void buf_put(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n + 1) c *= 2;
        b->p = xrealloc(b->p, c);
        b->cap = c;
    }
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void buf_putc(Buf *b, char c) { buf_put(b, &c, 1); }
static void buf_free(Buf *b) { free(b->p); b->p = NULL; b->n = b->cap = 0; }

/* hash set of 64-bit fingerprints (0 is the empty slot) */
typedef struct { uint64_t *s; size_t cap, n; } HSet;

static bool hset_add(HSet *h, uint64_t k) {
    if ((h->n + 1) * 10 > h->cap * 7) {
        size_t nc = h->cap ? h->cap * 2 : 1u << 16;
        uint64_t *ns = calloc(nc, sizeof *ns);
        if (!ns) { fputs("out of memory\n", stderr); exit(2); }
        for (size_t i = 0; i < h->cap; i++)
            if (h->s[i]) {
                size_t j = h->s[i] & (nc - 1);
                while (ns[j]) j = (j + 1) & (nc - 1);
                ns[j] = h->s[i];
            }
        free(h->s);
        h->s = ns;
        h->cap = nc;
    }
    size_t j = k & (h->cap - 1);
    while (h->s[j]) {
        if (h->s[j] == k) return false;
        j = (j + 1) & (h->cap - 1);
    }
    h->s[j] = k;
    h->n++;
    return true;
}

/* ------------------------------------------------------------------ URL helpers */

/* host[:port] of a canonical absolute URL, lowercased by canonicalize */
static bool url_authority(const char *url, char *out, size_t n) {
    const char *p = strstr(url, "://");
    if (!p) return false;
    p += 3;
    size_t i = 0;
    while (p[i] && p[i] != '/' && p[i] != '?' && p[i] != '#') i++;
    if (i == 0 || i >= n) return false;
    memcpy(out, p, i);
    out[i] = 0;
    return true;
}

static const char *url_path(const char *url) {
    const char *p = strstr(url, "://");
    if (!p) return "/";
    p = strpbrk(p + 3, "/?");
    return p && *p == '/' ? p : "/";
}

static const char *strip_www(const char *h) { return strncmp(h, "www.", 4) == 0 ? h + 4 : h; }

static bool host_has_suffix(const char *host, const char *suffix) {
    char h[300];
    size_t n = 0;
    while (host[n] && host[n] != ':' && n < sizeof h - 1) { h[n] = host[n]; n++; }
    h[n] = 0;
    size_t s = strlen(suffix);
    if (n < s) return false;
    if (strcmp(h + n - s, suffix) != 0) return false;
    return n == s || h[n - s - 1] == '.';
}

static bool host_is_arab_cctld(const char *host) {
    static const char *t[] = {"sa", "ae", "kw", "qa", "bh", "om", "ye", "iq", "jo", "lb", "sy", "ps",
                              "eg", "sd", "ly", "tn", "dz", "ma", "mr", "so", "dj", "km", NULL};
    for (int i = 0; t[i]; i++) if (host_has_suffix(host, t[i])) return true;
    return false;
}

static bool host_is_skipped(const char *host) {
    static const char *t[] = {
        "facebook.com", "fb.com", "twitter.com", "x.com", "instagram.com", "tiktok.com", "youtube.com",
        "youtu.be", "linkedin.com", "pinterest.com", "snapchat.com", "wa.me", "whatsapp.com", "t.me",
        "telegram.me", "play.google.com", "apps.apple.com", "accounts.google.com", "doubleclick.net",
        "googletagmanager.com", "google-analytics.com", "googlesyndication.com", "addthis.com",
        "sharethis.com", "bit.ly", "goo.gl", NULL};
    for (int i = 0; t[i]; i++) if (host_has_suffix(host, t[i])) return true;
    return false;
}

static bool path_is_skipped(const char *url) {
    const char *path = url_path(url);
    size_t plen = strcspn(path, "?#");
    if (strlen(url) > 512) return true;
    const char *q = strchr(path, '?');
    if (q && strlen(q) > 200) return true;

    /* extension of the last path segment */
    const char *dot = NULL;
    for (size_t i = 0; i < plen; i++) {
        if (path[i] == '/') dot = NULL;
        else if (path[i] == '.') dot = path + i;
    }
    if (dot) {
        static const char *ext[] = {
            "jpg", "jpeg", "png", "gif", "webp", "svg", "ico", "bmp", "tif", "tiff", "avif", "heic",
            "css", "js", "mjs", "json", "xml", "rss", "atom", "pdf", "doc", "docx", "xls", "xlsx",
            "ppt", "pptx", "zip", "rar", "7z", "gz", "tgz", "tar", "bz2", "xz", "mp3", "mp4", "m4a",
            "m4v", "wav", "ogg", "oga", "flac", "aac", "avi", "mov", "mkv", "webm", "wmv", "flv",
            "woff", "woff2", "ttf", "otf", "eot", "exe", "msi", "apk", "dmg", "iso", "bin", "deb",
            "rpm", "csv", "txt", "swf", NULL};
        size_t el = (size_t)(path + plen - dot - 1);
        for (int i = 0; ext[i]; i++)
            if (strlen(ext[i]) == el && strncasecmp(dot + 1, ext[i], el) == 0) return true;
    }

    static const char *trap[] = {"/login", "/signin", "/sign-in", "/logout", "/register", "/signup",
                                 "/cart", "/checkout", "/wp-admin", "/wp-login", "/wp-json", "/feed",
                                 "/print/", "replytocom=", "/cdn-cgi/", "/share?", "/sharer", "add-to-cart",
                                 "sessionid=", "phpsessid=", "/calendar", "/search?", NULL};
    for (int i = 0; trap[i]; i++) if (strcasestr(path, trap[i])) return true;

    /* too many segments, or segments that repeat (calendar and relative-link traps) */
    const char *seg[16];
    size_t seglen[16];
    int segs = 0, repeats = 0;
    for (const char *s = path; s < path + plen;) {
        while (s < path + plen && *s == '/') s++;
        const char *e = s;
        while (e < path + plen && *e != '/') e++;
        if (e > s) {
            for (int k = 0; k < segs && k < 16; k++)
                if (seglen[k] == (size_t)(e - s) && strncmp(seg[k], s, seglen[k]) == 0) { repeats++; break; }
            if (segs < 16) { seg[segs] = s; seglen[segs] = (size_t)(e - s); }
            segs++;
        }
        s = e;
    }
    return segs > 12 || repeats >= 3;
}

/* ------------------------------------------------------------------ SSRF guard */

static bool ipv4_public(uint32_t a) {
    unsigned o1 = a >> 24 & 255u, o2 = a >> 16 & 255u, o3 = a >> 8 & 255u;
    if (o1 == 0 || o1 == 10 || o1 == 127 || o1 >= 224) return false;
    if (o1 == 100 && o2 >= 64 && o2 <= 127) return false;
    if (o1 == 169 && o2 == 254) return false;
    if (o1 == 172 && o2 >= 16 && o2 <= 31) return false;
    if (o1 == 192 && o2 == 168) return false;
    if (o1 == 192 && o2 == 0 && (o3 == 0 || o3 == 2)) return false;
    if (o1 == 192 && o2 == 88 && o3 == 99) return false;
    if (o1 == 198 && (o2 == 18 || o2 == 19)) return false;
    if (o1 == 198 && o2 == 51 && o3 == 100) return false;
    if (o1 == 203 && o2 == 0 && o3 == 113) return false;
    return true;
}

static bool ipv6_public(const uint8_t *b) {
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(b, mapped, 12) == 0)
        return ipv4_public((uint32_t)b[12] << 24 | (uint32_t)b[13] << 16 | (uint32_t)b[14] << 8 | b[15]);
    if ((b[0] & 0xe0u) != 0x20u) return false;             /* only global unicast 2000::/3 */
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8) return false; /* documentation */
    if (b[0] == 0x20 && b[1] == 0x02)                       /* 6to4 wraps an IPv4 address */
        return ipv4_public((uint32_t)b[2] << 24 | (uint32_t)b[3] << 16 | (uint32_t)b[4] << 8 | b[5]);
    return true;
}

static curl_socket_t guarded_socket(void *clientp, curlsocktype purpose, struct curl_sockaddr *a) {
    (void)clientp;
    (void)purpose;
    bool ok = false;
    if (a && a->family == AF_INET)
        ok = ipv4_public(ntohl(((struct sockaddr_in *)&a->addr)->sin_addr.s_addr));
    else if (a && a->family == AF_INET6)
        ok = ipv6_public(((struct sockaddr_in6 *)&a->addr)->sin6_addr.s6_addr);
    if (!ok) return CURL_SOCKET_BAD;
    int fd = socket(a->family, a->socktype, a->protocol);
    return fd < 0 ? CURL_SOCKET_BAD : (curl_socket_t)fd;
}

/* ------------------------------------------------------------------ text: entities, UTF-8, Arabic */

static void put_utf8(Buf *b, uint32_t cp) {
    char t[4];
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) { t[0] = (char)cp; buf_put(b, t, 1); }
    else if (cp < 0x800) { t[0] = (char)(0xC0 | cp >> 6); t[1] = (char)(0x80 | (cp & 63)); buf_put(b, t, 2); }
    else if (cp < 0x10000) {
        t[0] = (char)(0xE0 | cp >> 12); t[1] = (char)(0x80 | (cp >> 6 & 63)); t[2] = (char)(0x80 | (cp & 63));
        buf_put(b, t, 3);
    } else {
        t[0] = (char)(0xF0 | cp >> 18); t[1] = (char)(0x80 | (cp >> 12 & 63));
        t[2] = (char)(0x80 | (cp >> 6 & 63)); t[3] = (char)(0x80 | (cp & 63));
        buf_put(b, t, 4);
    }
}

/* decode one entity at s ('&'); returns bytes consumed, 0 if it is not an entity */
static size_t decode_entity(const char *s, const char *end, Buf *out) {
    static const struct { const char *n; uint32_t cp; } named[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '},
        {"rlm", 0x200F}, {"lrm", 0x200E}, {"zwnj", 0x200C}, {"zwj", 0x200D}, {"hellip", 0x2026},
        {"mdash", 0x2014}, {"ndash", 0x2013}, {"laquo", 0xAB}, {"raquo", 0xBB}, {"copy", 0xA9},
        {"reg", 0xAE}, {"middot", 0xB7}, {"rsquo", 0x2019}, {"lsquo", 0x2018}, {"rdquo", 0x201D},
        {"ldquo", 0x201C}, {NULL, 0}};
    const char *p = s + 1;
    if (p < end && *p == '#') {
        p++;
        int base = 10;
        if (p < end && (*p == 'x' || *p == 'X')) { base = 16; p++; }
        uint32_t v = 0;
        const char *d = p;
        while (p < end && p - d < 8 && (base == 16 ? isxdigit((unsigned char)*p) : isdigit((unsigned char)*p))) {
            v = v * (uint32_t)base + (uint32_t)(isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10));
            p++;
        }
        if (p == d) return 0;
        if (p < end && *p == ';') p++;
        put_utf8(out, v == 0xA0 ? ' ' : v);
        return (size_t)(p - s);
    }
    for (int i = 0; named[i].n; i++) {
        size_t n = strlen(named[i].n);
        if (p + n <= end && strncmp(p, named[i].n, n) == 0) {
            p += n;
            if (p < end && *p == ';') p++;
            put_utf8(out, named[i].cp);
            return (size_t)(p - s);
        }
    }
    return 0;
}

/* append text, decoding entities and collapsing whitespace */
static void put_text(Buf *b, const char *s, const char *end) {
    while (s < end) {
        unsigned char c = (unsigned char)*s;
        if (c == '&') {
            size_t k = decode_entity(s, end, b);
            if (k) { s += k; continue; }
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
            if (b->n && b->p[b->n - 1] != ' ' && b->p[b->n - 1] != '\n') buf_putc(b, ' ');
            s++;
            continue;
        }
        buf_putc(b, (char)c);
        s++;
    }
}

/* next UTF-8 code point; invalid bytes come back as U+FFFD with *len = 1 */
static uint32_t utf8_next(const unsigned char *s, size_t n, size_t *len) {
    if (s[0] < 0x80) { *len = 1; return s[0]; }
    int need = s[0] >= 0xF0 && s[0] <= 0xF4 ? 3 : s[0] >= 0xE0 ? 2 : s[0] >= 0xC2 && s[0] < 0xE0 ? 1 : -1;
    if (need < 0 || (size_t)need >= n) { *len = 1; return 0xFFFD; }
    uint32_t cp = s[0] & (0x3F >> need);
    for (int i = 1; i <= need; i++) {
        if ((s[i] & 0xC0) != 0x80) { *len = 1; return 0xFFFD; }
        cp = cp << 6 | (s[i] & 0x3F);
    }
    if ((need == 2 && cp < 0x800) || (need == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF)) { *len = 1; return 0xFFFD; }
    *len = (size_t)need + 1;
    return cp;
}

static bool is_arabic_cp(uint32_t cp) {
    return (cp >= 0x0600 && cp <= 0x06FF) || (cp >= 0x0750 && cp <= 0x077F) ||
           (cp >= 0x08A0 && cp <= 0x08FF) || (cp >= 0xFB50 && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF);
}

/* share of letters that are Arabic (ASCII letters and Arabic letters counted) */
static double arabic_ratio(const char *s, size_t n) {
    size_t ar = 0, letters = 0, i = 0, len;
    while (i < n) {
        uint32_t cp = utf8_next((const unsigned char *)s + i, n - i, &len);
        if (is_arabic_cp(cp) && !(cp >= 0x0660 && cp <= 0x0669)) { ar++; letters++; }
        else if (cp < 0x80 && isalpha((int)cp)) letters++;
        i += len;
    }
    return letters ? (double)ar / (double)letters : 0.0;
}

/* JSON string with invalid UTF-8 replaced, cut at max bytes on a code point boundary */
static void json_str(FILE *f, const char *s, size_t n, size_t max) {
    fputc('"', f);
    size_t i = 0, len, out = 0;
    while (i < n && out < max) {
        uint32_t cp = utf8_next((const unsigned char *)s + i, n - i, &len);
        if (cp == '"') fputs("\\\"", f);
        else if (cp == '\\') fputs("\\\\", f);
        else if (cp == '\n') fputs("\\n", f);
        else if (cp < 0x20) fprintf(f, "\\u%04x", (unsigned)cp);
        else if (cp == 0xFFFD && len == 1) fputs("\\ufffd", f);
        else fwrite(s + i, 1, len, f);
        i += len;
        out += len;
    }
    fputc('"', f);
}

/* ------------------------------------------------------------------ HTML extraction */

typedef struct {
    Buf title, text, desc;
    char lang[24], base[2048];
    char **links;
    size_t nlinks, caplinks;
} Page;

static void page_free(Page *p) {
    buf_free(&p->title); buf_free(&p->text); buf_free(&p->desc);
    for (size_t i = 0; i < p->nlinks; i++) free(p->links[i]);
    free(p->links);
    memset(p, 0, sizeof *p);
}

/* value of attribute `name` inside tag text [a, e); decoded into out. */
static bool tag_attr(const char *a, const char *e, const char *name, Buf *out) {
    buf_put(out, "", 0); /* an empty value is "", never NULL */
    size_t nl = strlen(name);
    for (const char *p = a; p + nl < e; p++) {
        if (strncasecmp(p, name, nl) != 0) continue;
        if (p > a && !isspace((unsigned char)p[-1]) && p[-1] != '"' && p[-1] != '\'') continue;
        const char *q = p + nl;
        while (q < e && isspace((unsigned char)*q)) q++;
        if (q >= e || *q != '=') continue;
        q++;
        while (q < e && isspace((unsigned char)*q)) q++;
        const char *v = q, *ve;
        if (q < e && (*q == '"' || *q == '\'')) {
            char quote = *q;
            v = ++q;
            while (q < e && *q != quote) q++;
            ve = q;
        } else {
            while (q < e && !isspace((unsigned char)*q) && *q != '>') q++;
            ve = q;
        }
        out->n = 0;
        if (out->p) out->p[0] = 0;
        put_text(out, v, ve);
        while (out->n && out->p[out->n - 1] == ' ') out->p[--out->n] = 0;
        return true;
    }
    return false;
}

static const char *find_ci(const char *s, const char *end, const char *needle) {
    size_t n = strlen(needle);
    for (; s + n <= end; s++) if (strncasecmp(s, needle, n) == 0) return s;
    return NULL;
}

static bool is_block(const char *t) {
    static const char *b[] = {"p", "div", "br", "li", "ul", "ol", "h1", "h2", "h3", "h4", "h5", "h6", "tr",
                              "td", "th", "table", "section", "article", "header", "footer", "nav",
                              "blockquote", "pre", "hr", "dd", "dt", "dl", "form", "main", "aside",
                              "figure", "figcaption", NULL};
    for (int i = 0; b[i]; i++) if (strcmp(t, b[i]) == 0) return true;
    return false;
}

/* Menus, headers, footers and controls repeat on every page of a site. */
static bool is_chrome(const char *t) {
    static const char *c[] = {"nav", "header", "footer", "aside", "button", "select", "menu", NULL};
    for (int i = 0; c[i]; i++) if (strcmp(t, c[i]) == 0) return true;
    return false;
}

static bool is_body(const char *t) { return !strcmp(t, "main") || !strcmp(t, "article"); }

static void tidy(Buf *in) {
    Buf t = {0};
    for (size_t i = 0; i < in->n; i++) {
        char c = in->p[i];
        if (c == ' ' && (t.n == 0 || t.p[t.n - 1] == '\n')) continue;
        if (c == '\n') {
            while (t.n && t.p[t.n - 1] == ' ') t.n--;
            if (t.n == 0 || (t.n >= 1 && t.p[t.n - 1] == '\n')) continue;
        }
        buf_putc(&t, c);
    }
    while (t.n && (t.p[t.n - 1] == '\n' || t.p[t.n - 1] == ' ')) t.p[--t.n] = 0;
    buf_free(in);
    *in = t;
}

static void extract_html(const char *s, size_t n, Page *pg) {
    const char *end = s + n, *p = s, *run = s;
    Buf attr = {0}, plain = {0}, core = {0};
    int chrome = 0, body = 0;
#define EMIT(from, to) do { put_text(&pg->text, from, to); if (!chrome) put_text(&plain, from, to); \
                            if (body && !chrome) put_text(&core, from, to); } while (0)
#define BREAK() do { buf_putc(&pg->text, '\n'); buf_putc(&plain, '\n'); buf_putc(&core, '\n'); } while (0)
    while (p < end) {
        if (*p != '<') { p++; continue; }
        if (p > run) EMIT(run, p);
        if (p + 4 <= end && strncmp(p, "<!--", 4) == 0) {
            const char *c = find_ci(p + 4, end, "-->");
            p = run = c ? c + 3 : end;
            continue;
        }
        const char *t = p + 1;
        bool closing = t < end && *t == '/';
        if (closing) t++;
        if (t >= end || !isalpha((unsigned char)*t)) {      /* a bare '<' is text */
            p++;
            run = p - 1;
            continue;
        }
        char name[16];
        size_t k = 0;
        while (t < end && (isalnum((unsigned char)*t) || *t == '-') && k < sizeof name - 1)
            name[k++] = (char)tolower((unsigned char)*t++);
        name[k] = 0;
        const char *q = t;                                  /* end of tag, quotes respected */
        char quote = 0;
        while (q < end && (quote || *q != '>')) {
            if (quote) { if (*q == quote) quote = 0; }
            else if (*q == '"' || *q == '\'') quote = *q;
            q++;
        }
        const char *tag_end = q;
        p = run = q < end ? q + 1 : end;

        if (closing) {
            if (is_block(name)) BREAK();
            if (is_chrome(name) && chrome) chrome--;
            if (is_body(name) && body) body--;
            continue;
        }
        if (is_chrome(name)) chrome++;
        if (is_body(name)) body++;
        if (!strcmp(name, "script") || !strcmp(name, "style") || !strcmp(name, "noscript") ||
            !strcmp(name, "svg") || !strcmp(name, "template") || !strcmp(name, "iframe") ||
            !strcmp(name, "object") || !strcmp(name, "canvas")) {
            char close[24];
            snprintf(close, sizeof close, "</%s", name);
            const char *c = find_ci(p, end, close);
            const char *gt = c ? memchr(c, '>', (size_t)(end - c)) : NULL;
            p = run = gt ? gt + 1 : end;
            continue;
        }
        if (!strcmp(name, "title") && pg->title.n == 0) {
            const char *c = find_ci(p, end, "</title");
            if (c) { put_text(&pg->title, p, c); const char *gt = memchr(c, '>', (size_t)(end - c)); p = run = gt ? gt + 1 : end; }
            continue;
        }
        if (!strcmp(name, "a") || !strcmp(name, "area")) {
            if (tag_attr(t, tag_end, "href", &attr) && attr.n) {
                const char *rel = NULL;
                Buf r = {0};
                if (tag_attr(t, tag_end, "rel", &r) && r.p && strcasestr(r.p, "nofollow")) rel = "nofollow";
                buf_free(&r);
                if (!rel) {
                    if (pg->nlinks == pg->caplinks) {
                        pg->caplinks = pg->caplinks ? pg->caplinks * 2 : 64;
                        pg->links = xrealloc(pg->links, pg->caplinks * sizeof *pg->links);
                    }
                    pg->links[pg->nlinks++] = xstrdup(attr.p);
                }
            }
        } else if (!strcmp(name, "base")) {
            if (tag_attr(t, tag_end, "href", &attr) && attr.n < sizeof pg->base) memcpy(pg->base, attr.p, attr.n + 1);
        } else if (!strcmp(name, "html")) {
            if (tag_attr(t, tag_end, "lang", &attr) && attr.n < sizeof pg->lang) memcpy(pg->lang, attr.p, attr.n + 1);
        } else if (!strcmp(name, "meta")) {
            Buf nm = {0};
            if (tag_attr(t, tag_end, "name", &nm) && nm.p &&
                (!strcasecmp(nm.p, "description") || !strcasecmp(nm.p, "og:description")) &&
                pg->desc.n == 0 && tag_attr(t, tag_end, "content", &attr))
                buf_put(&pg->desc, attr.p, attr.n);
            buf_free(&nm);
        } else if (is_block(name)) {
            BREAK();
        }
    }
    if (end > run) EMIT(run, end);
#undef EMIT
#undef BREAK
    buf_free(&attr);
    tidy(&core);
    tidy(&plain);
    if (core.n >= 200 || plain.n >= 200) {      /* else keep everything: tags may be unbalanced */
        Buf *best = core.n >= 200 ? &core : &plain;
        buf_free(&pg->text);
        pg->text = *best;
        best->p = NULL;
        best->n = best->cap = 0;
        buf_free(&core);
        buf_free(&plain);
        return;
    }
    buf_free(&core);
    buf_free(&plain);

    tidy(&pg->text);
}

/* charset from a Content-Type value or an early <meta>; true when it is a legacy Arabic one */
static bool legacy_arabic_charset(const char *content_type, const char *body, size_t n) {
    char cs[40] = {0};
    const char *c = content_type ? strcasestr(content_type, "charset=") : NULL;
    if (!c) {
        size_t scan = n < 4096 ? n : 4096;
        char head[4097];
        memcpy(head, body, scan);
        head[scan] = 0;
        c = strcasestr(head, "charset=");
        if (c) {
            c += 8;
            while (*c == '"' || *c == '\'' || *c == ' ') c++;
            size_t i = 0;
            while (c[i] && (isalnum((unsigned char)c[i]) || c[i] == '-' || c[i] == '_') && i < sizeof cs - 1) { cs[i] = c[i]; i++; }
        }
    } else {
        c += 8;
        while (*c == '"' || *c == ' ') c++;
        size_t i = 0;
        while (c[i] && (isalnum((unsigned char)c[i]) || c[i] == '-' || c[i] == '_') && i < sizeof cs - 1) { cs[i] = c[i]; i++; }
    }
    return !strcasecmp(cs, "windows-1256") || !strcasecmp(cs, "cp1256") ||
           !strcasecmp(cs, "iso-8859-6") || !strcasecmp(cs, "iso8859-6");
}

static bool to_utf8(const char *from_cs, const char *in, size_t n, Buf *out) {
    iconv_t cd = iconv_open("UTF-8//TRANSLIT", from_cs);
    if (cd == (iconv_t)-1) return false;
    out->n = 0;
    buf_put(out, "", 0);
    char *src = (char *)in;
    size_t left = n;
    while (left) {
        char tmp[8192], *dst = tmp;
        size_t room = sizeof tmp;
        size_t r = iconv(cd, &src, &left, &dst, &room);
        buf_put(out, tmp, sizeof tmp - room);
        if (r == (size_t)-1 && errno != E2BIG) { src++; left--; }  /* skip a bad byte */
    }
    iconv_close(cd);
    return true;
}

/* ------------------------------------------------------------------ hosts and frontier */

typedef struct { char *url; uint16_t depth; uint8_t retries; } Item;

enum { ROBOTS_NONE, ROBOTS_FETCHING, ROBOTS_READY };

typedef struct {
    char *name;               /* host[:port] */
    char *robots;             /* robots.txt body, "" = allow all */
    uint64_t next_ok;         /* earliest time for the next request */
    long crawl_delay;         /* ms */
    Item *q;
    size_t qh, qn, qcap;
    uint32_t accepted, pages_ok, fails;
    uint8_t robots_tries;
    uint8_t robots_state;
    bool inflight, in_ring, dead, use_http, tried_http, non_arabic;
} Host;

static struct {
    Host *h;
    size_t n, cap;
    uint32_t *map;            /* open addressing, index + 1 */
    size_t mapcap;
    uint32_t *ring;
    size_t ring_n, ring_cap, cursor;
} H;

static uint32_t host_get(const char *name, bool create) {
    if (H.mapcap == 0) { H.mapcap = 1u << 16; H.map = calloc(H.mapcap, sizeof *H.map); }
    uint64_t hv = fnv1a(name, strlen(name));
    size_t j = hv & (H.mapcap - 1);
    while (H.map[j]) {
        if (strcmp(H.h[H.map[j] - 1].name, name) == 0) return H.map[j] - 1;
        j = (j + 1) & (H.mapcap - 1);
    }
    if (!create) return UINT32_MAX;
    if (H.n == H.cap) {
        H.cap = H.cap ? H.cap * 2 : 1024;
        H.h = xrealloc(H.h, H.cap * sizeof *H.h);
    }
    Host *h = &H.h[H.n];
    memset(h, 0, sizeof *h);
    h->name = xstrdup(name);
    H.map[j] = (uint32_t)(H.n + 1);
    uint32_t idx = (uint32_t)H.n++;
    if (H.n * 10 > H.mapcap * 6) {                       /* grow and rehash */
        size_t nc = H.mapcap * 2;
        uint32_t *nm = calloc(nc, sizeof *nm);
        if (!nm) { fputs("out of memory\n", stderr); exit(2); }
        for (size_t i = 0; i < H.n; i++) {
            size_t k = fnv1a(H.h[i].name, strlen(H.h[i].name)) & (nc - 1);
            while (nm[k]) k = (k + 1) & (nc - 1);
            nm[k] = (uint32_t)(i + 1);
        }
        free(H.map);
        H.map = nm;
        H.mapcap = nc;
    }
    return idx;
}

static void ring_add(uint32_t hi) {
    if (H.h[hi].in_ring) return;
    if (H.ring_n == H.ring_cap) {
        H.ring_cap = H.ring_cap ? H.ring_cap * 2 : 1024;
        H.ring = xrealloc(H.ring, H.ring_cap * sizeof *H.ring);
    }
    H.ring[H.ring_n++] = hi;
    H.h[hi].in_ring = true;
}

static void host_push(Host *h, Item it, bool front) {
    if (h->qh == h->qn) h->qh = h->qn = 0;
    if (h->qn == h->qcap) {
        if (h->qh > 0) {                                  /* reclaim popped slots first */
            memmove(h->q, h->q + h->qh, (h->qn - h->qh) * sizeof *h->q);
            h->qn -= h->qh;
            h->qh = 0;
        }
        if (h->qn == h->qcap) {
            h->qcap = h->qcap ? h->qcap * 2 : 8;
            h->q = xrealloc(h->q, h->qcap * sizeof *h->q);
        }
    }
    if (front && h->qh > 0) h->q[--h->qh] = it;
    else if (front) {
        memmove(h->q + 1, h->q, h->qn * sizeof *h->q);
        h->q[0] = it;
        h->qn++;
    } else h->q[h->qn++] = it;
}

static void host_drop_queue(Host *h);

/* ------------------------------------------------------------------ stats */

static struct {
    uint64_t started_ms, attempted, ok_html, arabic, bytes, links_seen, links_kept, queued;
    uint64_t e_dns, e_connect, e_timeout, e_tls, e_4xx, e_5xx, e_robots, e_nothtml, e_redirect,
             e_other, e_429, dup_content, hosts_dead, hosts_non_arabic, http_fallbacks, e_dns_timeout;
} S;

static HSet seen_urls, seen_content;
static volatile sig_atomic_t stop_flag = 0;
static void on_sigint(int sig) { (void)sig; stop_flag = 1; }

/* ------------------------------------------------------------------ enqueue with filters */

static bool enqueue(const char *raw, uint32_t depth, const char *from_host, bool from_arabic) {
    char url[2048], auth[300];
    if (!niyah_url_canonicalize(raw, url, sizeof url)) return false;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return false;
    if (!url_authority(url, auth, sizeof auth)) return false;
    if (host_is_skipped(auth) || path_is_skipped(url)) return false;

    if (from_host) {                                      /* scope rules for discovered links */
        bool same = strcmp(strip_www(auth), strip_www(from_host)) == 0;
        if (O.scope == SCOPE_SAME_HOST && !same) return false;
        if (O.scope == SCOPE_ARABIC && !same && !from_arabic && !host_is_arab_cctld(auth)) return false;
        if ((long)depth > O.max_depth) return false;
    }
    /* scheme-free key: http and https copies of a page are the same page */
    const char *key = strstr(url, "://") + 3;
    if (!hset_add(&seen_urls, fnv1a(key, strlen(key)))) return false;

    uint32_t hi = host_get(auth, true);
    Host *h = &H.h[hi];
    if (h->dead || h->non_arabic || (long)h->accepted >= O.max_per_host) return false;
    h->accepted++;
    Item it = {xstrdup(url), (uint16_t)depth, 0};
    host_push(h, it, false);
    S.queued++;
    ring_add(hi);
    return true;
}

static void host_drop_queue(Host *h) {
    for (size_t i = h->qh; i < h->qn; i++) free(h->q[i].url);
    S.queued -= h->qn - h->qh;
    h->qh = h->qn = 0;
    free(h->robots);
    h->robots = NULL;
}

/* ------------------------------------------------------------------ transfers */

typedef enum { T_ROBOTS, T_PAGE } Kind;

typedef struct {
    CURL *e;
    Kind kind;
    uint32_t host;
    Item item;
    Buf body;
    char content_type[128];
    long status_seen;
    bool not_html, truncated;
    char err[CURL_ERROR_SIZE];
} Transfer;

static CURLM *M;
static struct curl_slist *req_headers;
static long inflight, inflight_new_hosts;  /* new hosts = DNS lookups in flight */
static FILE *out;

static size_t on_header(char *b, size_t sz, size_t nm, void *ud) {
    Transfer *t = ud;
    size_t n = sz * nm;
    if (n > 5 && strncmp(b, "HTTP/", 5) == 0) {          /* new response (redirects reset) */
        const char *sp = memchr(b, ' ', n);
        t->status_seen = sp ? strtol(sp + 1, NULL, 10) : 0;
        t->content_type[0] = 0;
    } else if (n > 13 && strncasecmp(b, "content-type:", 13) == 0) {
        size_t k = n - 13;
        const char *v = b + 13;
        while (k && (*v == ' ' || *v == '\t')) { v++; k--; }
        while (k && (v[k - 1] == '\r' || v[k - 1] == '\n')) k--;
        if (k >= sizeof t->content_type) k = sizeof t->content_type - 1;
        memcpy(t->content_type, v, k);
        t->content_type[k] = 0;
        if (t->kind == T_PAGE && t->status_seen >= 200 && t->status_seen < 300 &&
            !strcasestr(t->content_type, "text/html") && !strcasestr(t->content_type, "application/xhtml")) {
            t->not_html = true;
            return 0;                                     /* abort: no body download */
        }
    }
    return n;
}

static size_t on_body(char *b, size_t sz, size_t nm, void *ud) {
    Transfer *t = ud;
    size_t n = sz * nm;
    size_t cap = t->kind == T_ROBOTS ? 512u * 1024u : O.max_bytes;
    if (t->body.n + n > cap) {
        buf_put(&t->body, b, cap > t->body.n ? cap - t->body.n : 0);
        t->truncated = true;
        return 0;                                         /* stop reading; keep what we have */
    }
    buf_put(&t->body, b, n);
    return n;
}

static void start_transfer(uint32_t hi, Kind kind, Item item) {
    Host *h = &H.h[hi];
    Transfer *t = calloc(1, sizeof *t);
    if (!t) { fputs("out of memory\n", stderr); exit(2); }
    t->kind = kind;
    t->host = hi;
    t->item = item;
    char url[2100];
    if (kind == T_ROBOTS) snprintf(url, sizeof url, "%s://%s/robots.txt", h->use_http ? "http" : "https", h->name);
    else snprintf(url, sizeof url, "%s", item.url);

    CURL *e = curl_easy_init();
    t->e = e;
    curl_easy_setopt(e, CURLOPT_URL, url);
    curl_easy_setopt(e, CURLOPT_PRIVATE, t);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_DNS_CACHE_TIMEOUT, 600L);  /* one lookup per host per crawl */
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT_MS, O.connect_ms);
    curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, O.timeout_ms);
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_LIMIT, 256L);
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_TIME, 6L);
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(e, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(e, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(e, CURLOPT_USERAGENT, O.user_agent);
    curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, req_headers);
    curl_easy_setopt(e, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(e, CURLOPT_OPENSOCKETFUNCTION, guarded_socket);
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, t);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, t);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, t->err);
    curl_multi_add_handle(M, e);
    inflight++;
    h->inflight = true;
    if (kind == T_ROBOTS) { h->robots_state = ROBOTS_FETCHING; inflight_new_hosts++; }
    else S.attempted++;
}

static void schedule(uint64_t now) {
    size_t scanned = 0;
    while (inflight < O.concurrency && H.ring_n && scanned < H.ring_n && !stop_flag) {
        size_t pos = H.cursor % H.ring_n;
        uint32_t hi = H.ring[pos];
        Host *h = &H.h[hi];
        if (h->dead || h->qh == h->qn) {                  /* nothing to do: leave the ring */
            H.ring[pos] = H.ring[--H.ring_n];
            h->in_ring = false;
            continue;
        }
        H.cursor = pos + 1;
        scanned++;
        if (h->inflight || now < h->next_ok) continue;
        if (h->robots_state == ROBOTS_NONE) {
            /* bound fresh DNS lookups so the local resolver is never flooded */
            if (inflight_new_hosts < O.dns_concurrency) start_transfer(hi, T_ROBOTS, (Item){0});
            continue;
        }
        if (h->robots_state != ROBOTS_READY) continue;
        if (S.attempted >= O.limit) return;
        Item it = h->q[h->qh++];
        S.queued--;
        if (h->robots[0] && !niyah_robots_path_allowed(url_path(it.url), h->robots, O.robots_token)) {
            S.e_robots++;
            free(it.url);
            continue;
        }
        if (h->use_http && strncmp(it.url, "https://", 8) == 0) {   /* host only answers on http */
            char *u = xmalloc(strlen(it.url));
            sprintf(u, "http://%s", it.url + 8);
            free(it.url);
            it.url = u;
        }
        start_transfer(hi, T_PAGE, it);
    }
}

static bool tls_or_connect_error(CURLcode rc) {
    return rc == CURLE_SSL_CONNECT_ERROR || rc == CURLE_PEER_FAILED_VERIFICATION ||
           rc == CURLE_SSL_CERTPROBLEM || rc == CURLE_SSL_CIPHER || rc == CURLE_COULDNT_CONNECT ||
           rc == CURLE_GOT_NOTHING || rc == CURLE_RECV_ERROR || rc == CURLE_SEND_ERROR;
}

static void count_error(CURLcode rc) {
    switch (rc) {
    case CURLE_COULDNT_RESOLVE_HOST: S.e_dns++; break;
    case CURLE_COULDNT_CONNECT: S.e_connect++; break;
    case CURLE_OPERATION_TIMEDOUT: S.e_timeout++; break;
    case CURLE_SSL_CONNECT_ERROR: case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CERTPROBLEM: case CURLE_SSL_CIPHER: S.e_tls++; break;
    case CURLE_TOO_MANY_REDIRECTS: S.e_redirect++; break;
    default: S.e_other++;
    }
}

/* Crawl-delay for our token or '*' (first value seen), clamped to [delay, 10 s] */
static long robots_crawl_delay(const char *body) {
    const char *p = body;
    while ((p = strcasestr(p, "crawl-delay")) != NULL) {
        const char *c = strchr(p, ':');
        if (!c) break;
        double v = strtod(c + 1, NULL);
        if (v > 0) {
            long ms = (long)(v * 1000.0);
            return ms < O.delay_ms ? O.delay_ms : ms > 10000 ? 10000 : ms;
        }
        p = c + 1;
    }
    return O.delay_ms;
}

/* With a minimum set, a page is kept when it is Arabic enough or on an Arab ccTLD,
 * so a very large run over mixed seeds does not fill the disk with other pages. */
static bool keep_page(double ar, const char *auth) {
    return O.keep_arabic <= 0 || ar >= O.keep_arabic || host_is_arab_cctld(auth);
}

static void on_page_done(Transfer *t, Host *h, long status) {
    char *eff = NULL;
    curl_easy_getinfo(t->e, CURLINFO_EFFECTIVE_URL, &eff);
    const char *final_url = eff ? eff : t->item.url;

    Buf conv = {0};
    const char *body = t->body.p ? t->body.p : "";
    size_t blen = t->body.n;
    if (legacy_arabic_charset(t->content_type, body, blen) && to_utf8("WINDOWS-1256", body, blen, &conv)) {
        body = conv.p;
        blen = conv.n;
    }
    Page pg = {0};
    extract_html(body, blen, &pg);
    double ar = arabic_ratio(pg.text.p ? pg.text.p : "", pg.text.n) * 0.8 +
                arabic_ratio(pg.title.p ? pg.title.p : "", pg.title.n) * 0.2;
    bool is_ar = ar >= 0.3;
    h->pages_ok++;
    h->fails = 0;
    S.ok_html++;
    S.bytes += t->body.n;
    if (is_ar) S.arabic++;

    if (O.scope == SCOPE_ARABIC && h->pages_ok == 1 && ar < 0.15) {   /* not an Arabic site */
        h->non_arabic = true;
        S.hosts_non_arabic++;
        host_drop_queue(h);
    }

    bool dup = pg.text.n > 200 && !hset_add(&seen_content, fnv1a(pg.text.p, pg.text.n));
    if (dup) S.dup_content++;

    /* links: resolve against <base> or the final URL */
    char auth[300] = "";
    url_authority(final_url, auth, sizeof auth);
    const char *base = pg.base[0] ? pg.base : final_url;
    S.links_seen += pg.nlinks;
    const bool skip_links = h->non_arabic; /* enqueue() may move H.h: do not use h below */
    for (size_t i = 0; i < pg.nlinks && !skip_links; i++) {
        char abs[2048];
        if (niyah_url_resolve(base, pg.links[i], abs, sizeof abs) &&
            enqueue(abs, t->item.depth + 1u, auth, is_ar))
            S.links_kept++;
    }

    if (out && !dup && pg.text.n > 0 && keep_page(ar, auth)) {
        fputs("{\"url\":", out);
        json_str(out, t->item.url, strlen(t->item.url), 4096);
        fputs(",\"final_url\":", out);
        json_str(out, final_url, strlen(final_url), 4096);
        fprintf(out, ",\"status\":%ld,\"depth\":%u,\"lang\":", status, (unsigned)t->item.depth);
        json_str(out, pg.lang, strlen(pg.lang), 24);
        fputs(",\"title\":", out);
        json_str(out, pg.title.p ? pg.title.p : "", pg.title.n, 512);
        fputs(",\"description\":", out);
        json_str(out, pg.desc.p ? pg.desc.p : "", pg.desc.n, 1024);
        fprintf(out, ",\"arabic\":%.3f,\"text_len\":%zu,\"links\":%zu,\"truncated\":%s",
                ar, pg.text.n, pg.nlinks, t->truncated ? "true" : "false");
        if (O.store_text) {
            fputs(",\"text\":", out);
            json_str(out, pg.text.p ? pg.text.p : "", pg.text.n, (size_t)O.max_text);
        }
        fputs("}\n", out);
    }
    page_free(&pg);
    buf_free(&conv);
}

static void finish(Transfer *t, CURLcode rc, uint64_t now) {
    Host *h = &H.h[t->host];
    long status = 0;
    curl_easy_getinfo(t->e, CURLINFO_RESPONSE_CODE, &status);
    h->inflight = false;
    h->next_ok = now + (uint64_t)(h->crawl_delay ? h->crawl_delay : O.delay_ms);
    bool body_ok = rc == CURLE_OK || (rc == CURLE_WRITE_ERROR && t->truncated);

    if (t->kind == T_ROBOTS) {
        inflight_new_hosts--;
        if (body_ok && status >= 200 && status < 300) {
            buf_put(&t->body, "", 0);
            h->robots = xstrdup(t->body.p ? t->body.p : "");
            h->crawl_delay = robots_crawl_delay(h->robots);
            h->robots_state = ROBOTS_READY;
        } else if (body_ok && status >= 400 && status < 500) {   /* RFC 9309: unavailable = allow */
            h->robots = xstrdup("");
            h->robots_state = ROBOTS_READY;
        } else if (body_ok) {                                    /* 5xx: unreachable = disallow, retry later */
            h->robots_state = ROBOTS_NONE;
            h->next_ok = now + 60000;
            if (++h->fails >= 3) { h->dead = true; S.hosts_dead++; host_drop_queue(h); }
        } else if (!h->tried_http && tls_or_connect_error(rc)) { /* try plain http once */
            h->tried_http = h->use_http = true;
            h->robots_state = ROBOTS_NONE;
            h->next_ok = now;
            S.http_fallbacks++;
        } else if (rc == CURLE_OPERATION_TIMEDOUT && ++h->robots_tries < 3) {  /* retry with backoff */
            h->robots_state = ROBOTS_NONE;
            h->next_ok = now + 15000u * h->robots_tries;
        } else {
            curl_off_t dns_us = 0;
            curl_easy_getinfo(t->e, CURLINFO_NAMELOOKUP_TIME_T, &dns_us);
            if (rc == CURLE_OPERATION_TIMEDOUT && dns_us == 0) S.e_dns_timeout++;
            else count_error(rc);
            h->dead = true;
            S.hosts_dead++;
            host_drop_queue(h);
        }
        return;
    }

    if (body_ok && status >= 200 && status < 300) {
        on_page_done(t, h, status);
        h = &H.h[t->host]; /* the host table may have moved */
    } else if (rc == CURLE_WRITE_ERROR && t->not_html) {
        S.e_nothtml++;
    } else if (body_ok && (status == 429 || status == 503)) {
        S.e_429++;
        double ra = 0;
        curl_off_t retry_after = 0;
        if (curl_easy_getinfo(t->e, CURLINFO_RETRY_AFTER, &retry_after) == CURLE_OK) ra = (double)retry_after;
        h->next_ok = now + (uint64_t)((ra > 0 && ra < 300 ? ra : 30) * 1000.0);
        if (t->item.retries < 2) {
            t->item.retries++;
            host_push(h, t->item, true);
            S.queued++;
            S.attempted--;
            ring_add(t->host);
            t->item.url = NULL;                           /* ownership moved back to the queue */
        }
    } else if (body_ok && status >= 400 && status < 500) {
        S.e_4xx++;
    } else if (body_ok && status >= 500) {
        S.e_5xx++;
        if (++h->fails >= 3) { h->dead = true; S.hosts_dead++; host_drop_queue(h); }
    } else {
        count_error(rc);
        if (++h->fails >= 3 || rc == CURLE_COULDNT_RESOLVE_HOST) {
            h->dead = true;
            S.hosts_dead++;
            host_drop_queue(h);
        }
    }
}

/* ------------------------------------------------------------------ seeds and report */

static FILE *seeds;
static bool seeds_eof;

static void feed_seeds(void) {
    char line[2048];
    while (!seeds_eof && H.ring_n < (size_t)O.concurrency * 4) {
        if (!fgets(line, sizeof line, seeds)) { seeds_eof = true; break; }
        line[strcspn(line, "\r\n")] = 0;
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#') continue;
        char *comma = strchr(s, ',');                     /* tranco "rank,domain" lines */
        if (comma && !strstr(s, "://")) s = comma + 1;
        char url[2100];
        if (strstr(s, "://")) {                           /* prefer https for plain http seeds */
            if (strncmp(s, "http://", 7) == 0) snprintf(url, sizeof url, "https://%s", s + 7);
            else snprintf(url, sizeof url, "%s", s);
        } else snprintf(url, sizeof url, "https://%s/", s);
        enqueue(url, 0, NULL, false);
    }
}

static void report(uint64_t now, bool final) {
    double secs = (double)(now - S.started_ms) / 1000.0;
    if (secs <= 0) secs = 0.001;
    uint64_t errs = S.e_dns + S.e_connect + S.e_timeout + S.e_tls + S.e_4xx + S.e_5xx + S.e_redirect + S.e_other;
    fprintf(stderr,
            "%s t=%.0fs pages=%llu ok_html=%llu (%.0f%%) arabic=%llu rps=%.1f inflight=%ld hosts=%zu queued=%llu "
            "| dns=%llu dns_timeout=%llu conn=%llu timeout=%llu tls=%llu 4xx=%llu 5xx=%llu 429=%llu not_html=%llu robots=%llu "
            "dup=%llu other=%llu | dead_hosts=%llu non_arabic_hosts=%llu http_fallback=%llu links=%llu/%llu\n",
            final ? "[DONE]" : "[NIYAH]", secs, (unsigned long long)S.attempted, (unsigned long long)S.ok_html,
            S.attempted ? 100.0 * (double)S.ok_html / (double)S.attempted : 0.0, (unsigned long long)S.arabic,
            (double)S.attempted / secs, inflight, H.n, (unsigned long long)S.queued,
            (unsigned long long)S.e_dns, (unsigned long long)S.e_dns_timeout, (unsigned long long)S.e_connect, (unsigned long long)S.e_timeout,
            (unsigned long long)S.e_tls, (unsigned long long)S.e_4xx, (unsigned long long)S.e_5xx,
            (unsigned long long)S.e_429, (unsigned long long)S.e_nothtml, (unsigned long long)S.e_robots,
            (unsigned long long)S.dup_content, (unsigned long long)S.e_other, (unsigned long long)S.hosts_dead,
            (unsigned long long)S.hosts_non_arabic, (unsigned long long)S.http_fallbacks,
            (unsigned long long)S.links_kept, (unsigned long long)S.links_seen);
    (void)errs;
}

/* ------------------------------------------------------------------ self-test */

static int selftest(void) {
    int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
    const char *html =
        "<html lang=\"ar\"><head><title>السلام &amp; عليكم</title>"
        "<meta name=\"description\" content=\"وصف &quot;قصير&quot;\"><style>.x{color:red}</style>"
        "<script>var a='<a href=\"/js\">';</script></head><body><!-- <a href=\"/c\"> -->"
        "<h1>مرحبا</h1><p>نص&nbsp;عربي &#1606;&#x064A;&#1577;</p>"
        "<a href='/one'>1</a><a HREF=\"two.html\">2</a><a href=\"/x\" rel=\"nofollow\">n</a>"
        "<a href=\"https://facebook.com/p\">f</a> 3 < 5</body></html>";
    Page pg = {0};
    extract_html(html, strlen(html), &pg);
    CHECK(strcmp(pg.title.p, "السلام & عليكم") == 0);
    CHECK(strcmp(pg.lang, "ar") == 0);
    CHECK(strcmp(pg.desc.p, "وصف \"قصير\"") == 0);
    CHECK(strstr(pg.text.p, "نص عربي نية") != NULL);
    CHECK(strstr(pg.text.p, "color") == NULL && strstr(pg.text.p, "var a") == NULL);
    CHECK(strstr(pg.text.p, "3 < 5") != NULL);
    CHECK(pg.nlinks == 3);                                /* nofollow and the commented/script links skipped */
    CHECK(pg.nlinks >= 2 && strcmp(pg.links[0], "/one") == 0 && strcmp(pg.links[1], "two.html") == 0);
    CHECK(arabic_ratio(pg.text.p, pg.text.n) > 0.8);   /* link labels n, f are Latin */
    page_free(&pg);

    O.keep_arabic = 0.15;
    CHECK(keep_page(0.9, "example.com") && keep_page(0.0, "moe.gov.sa") && !keep_page(0.05, "example.com"));
    O.keep_arabic = 0;
    CHECK(keep_page(0.0, "example.com"));
    CHECK(path_is_skipped("https://a.com/img/logo.PNG"));
    CHECK(path_is_skipped("https://a.com/wp-login.php"));
    CHECK(path_is_skipped("https://a.com/a/b/a/b/a/b"));
    CHECK(!path_is_skipped("https://a.com/news/2026/12/article-1"));
    CHECK(!path_is_skipped("https://a.com/page.html"));
    CHECK(!path_is_skipped("https://a.com/ar/news/ar"));
    CHECK(host_is_skipped("m.facebook.com") && !host_is_skipped("notfacebook.com"));
    CHECK(host_is_arab_cctld("www.moe.gov.sa") && host_is_arab_cctld("x.com.sa") && !host_is_arab_cctld("usa.com"));

    /* windows-1256: "سلام" = d3 e1 c7 e3 */
    Buf u = {0};
    CHECK(legacy_arabic_charset("text/html; charset=windows-1256", "", 0));
    CHECK(legacy_arabic_charset(NULL, "<meta charset=\"windows-1256\">", 30));
    CHECK(to_utf8("WINDOWS-1256", "\xd3\xe1\xc7\xe3", 4, &u) && u.p && strcmp(u.p, "سلام") == 0);
    buf_free(&u);

    char a[300];
    CHECK(url_authority("https://www.Example.com:8080/x?y", a, sizeof a) && strcmp(a, "www.Example.com:8080") == 0);
    CHECK(strcmp(url_path("https://e.com/a/b?c=1"), "/a/b?c=1") == 0 && strcmp(url_path("https://e.com"), "/") == 0);
    CHECK(!ipv4_public(0x7f000001) && !ipv4_public(0xc0a80101) && !ipv4_public(0xa9fea9fe) && ipv4_public(0x08080808));

    HSet hs = {0};
    CHECK(hset_add(&hs, 42) && !hset_add(&hs, 42));
    for (uint64_t i = 1; i < 200000; i++) hset_add(&hs, i * 2654435761u);
    CHECK(!hset_add(&hs, 2654435761u));
    free(hs.s);

    /* Regression: links to many new hosts grow H.h while a page is processed,
     * so no Host pointer may be used across enqueue(). */
    {
        Buf page = {0};
        const char *head = "<html><head><base href=\"https://seed.example/\"></head><body>"
                           "السلام عليكم ورحمة الله وبركاته";
        buf_put(&page, head, strlen(head));
        for (int i = 0; i < 2500; i++) {
            char link[96];
            int n = snprintf(link, sizeof link, " <a href=\"https://h%d.example.sa/\">رابط</a>", i);
            buf_put(&page, link, (size_t)n);
        }
        uint32_t seed = host_get("seed.example", true);
        size_t before = H.n;
        Transfer t = {0};
        t.e = curl_easy_init();
        t.host = seed;
        t.item.url = (char *)"https://seed.example/";
        t.body = page;
        on_page_done(&t, &H.h[seed], 200);
        CHECK(H.n > before + 2000);
        curl_easy_cleanup(t.e);
        buf_free(&page);
    }
    {
        Page m = {0};
        char h[1400], word[260];
        memset(word, 'w', 240);
        word[240] = 0;
        snprintf(h, sizeof h, "<body><nav>MENUWORD <a href=\"/x\">x</a></nav><main><p>%s</p></main>"
                 "<footer>FOOTWORD</footer></body>", word);
        extract_html(h, strlen(h), &m);
        CHECK(strstr(m.text.p, "www") && !strstr(m.text.p, "MENUWORD") && !strstr(m.text.p, "FOOTWORD"));
        CHECK(m.nlinks == 1);                    /* menu links are still followed */
        page_free(&m);
    }
    {
        Page e = {0};
        const char *h = "<html lang=\"\"><head><base href=\"\"></head></html>";
        extract_html(h, strlen(h), &e);
        CHECK(e.lang[0] == 0 && e.base[0] == 0);
        page_free(&e);
    }

    fprintf(stderr, fails ? "SELFTEST FAILED (%d)\n" : "SELFTEST OK\n", fails);
    return fails ? 1 : 0;
}

/* ------------------------------------------------------------------ main */

static void usage(const char *a0) {
    fprintf(stderr,
            "usage: %s --seeds FILE [--out crawl.jsonl] [--limit N] [--concurrency 256]\n"
            "          [--scope arabic|same-host|any] [--max-per-host 100] [--max-depth 3]\n"
            "          [--delay-ms 1000] [--connect-ms 4000] [--timeout-ms 12000] [--max-bytes 2097152]\n"
            "          [--max-text 20000] [--no-text] [--user-agent UA] [--robots-token NiyahBot]\n"
            "          [--report-sec 5] [--dns-concurrency 24]\n"
            "       %s --selftest\n"
            "seeds: one domain, URL or tranco 'rank,domain' per line\n", a0, a0);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define OPT(name) (strcmp(a, name) == 0 && v && (i++, 1))
        if (strcmp(a, "--selftest") == 0) return selftest();
        else if (strcmp(a, "--no-text") == 0) O.store_text = false;
        else if (OPT("--seeds")) O.seeds_path = v;
        else if (OPT("--out")) O.out_path = v;
        else if (OPT("--limit")) O.limit = strtoull(v, NULL, 10);
        else if (OPT("--concurrency")) O.concurrency = strtol(v, NULL, 10);
        else if (OPT("--workers")) O.concurrency = strtol(v, NULL, 10);   /* old crawler's flag */
        else if (OPT("--max-per-host")) O.max_per_host = strtol(v, NULL, 10);
        else if (OPT("--max-depth")) O.max_depth = strtol(v, NULL, 10);
        else if (OPT("--delay-ms")) O.delay_ms = strtol(v, NULL, 10);
        else if (OPT("--connect-ms")) O.connect_ms = strtol(v, NULL, 10);
        else if (OPT("--timeout-ms")) O.timeout_ms = strtol(v, NULL, 10);
        else if (OPT("--max-bytes")) O.max_bytes = (size_t)strtoull(v, NULL, 10);
        else if (OPT("--keep-min-arabic")) O.keep_arabic = strtod(v, NULL);
        else if (OPT("--max-text")) O.max_text = strtol(v, NULL, 10);
        else if (OPT("--user-agent")) O.user_agent = v;
        else if (OPT("--robots-token")) O.robots_token = v;
        else if (OPT("--report-sec")) O.report_sec = strtol(v, NULL, 10);
        else if (OPT("--dns-concurrency")) O.dns_concurrency = strtol(v, NULL, 10);
        else if (OPT("--scope")) {
            if (!strcmp(v, "arabic")) O.scope = SCOPE_ARABIC;
            else if (!strcmp(v, "same-host")) O.scope = SCOPE_SAME_HOST;
            else if (!strcmp(v, "any")) O.scope = SCOPE_ANY;
            else { usage(argv[0]); return 2; }
        } else { usage(argv[0]); return 2; }
    }
    if (!O.seeds_path || O.concurrency < 1 || O.delay_ms < 0 || O.dns_concurrency < 1) { usage(argv[0]); return 2; }
    if (O.connect_ms < 500) O.connect_ms = 500;
    if (O.timeout_ms < O.connect_ms) O.timeout_ms = O.connect_ms + 2000;

    seeds = strcmp(O.seeds_path, "-") == 0 ? stdin : fopen(O.seeds_path, "r");
    if (!seeds) { perror(O.seeds_path); return 2; }
    out = strcmp(O.out_path, "-") == 0 ? stdout : fopen(O.out_path, "w");
    if (!out) { perror(O.out_path); return 2; }

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) { fputs("curl_global_init failed\n", stderr); return 2; }
    M = curl_multi_init();
    curl_multi_setopt(M, CURLMOPT_MAX_TOTAL_CONNECTIONS, O.concurrency);
    curl_multi_setopt(M, CURLMOPT_MAX_HOST_CONNECTIONS, 2L);
    curl_multi_setopt(M, CURLMOPT_MAXCONNECTS, O.concurrency);
    req_headers = curl_slist_append(NULL, "Accept: text/html,application/xhtml+xml;q=0.9,*/*;q=0.1");
    req_headers = curl_slist_append(req_headers, "Accept-Language: ar,en;q=0.7");

    struct sigaction sa = {0};
    sa.sa_handler = on_sigint;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    S.started_ms = now_ms();
    uint64_t next_report = S.started_ms + (uint64_t)O.report_sec * 1000u;
    for (;;) {
        uint64_t now = now_ms();
        if (!stop_flag && S.attempted < O.limit) { feed_seeds(); schedule(now); }
        int running = 0;
        curl_multi_perform(M, &running);
        CURLMsg *msg;
        int left;
        while ((msg = curl_multi_info_read(M, &left)) != NULL) {
            if (msg->msg != CURLMSG_DONE) continue;
            Transfer *t = NULL;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, (char **)&t);
            CURLcode rc = msg->data.result;
            finish(t, rc, now_ms());
            curl_multi_remove_handle(M, t->e);
            curl_easy_cleanup(t->e);
            free(t->item.url);
            buf_free(&t->body);
            free(t);
            inflight--;
        }
        now = now_ms();
        if (O.report_sec > 0 && now >= next_report) {
            report(now, false);
            fflush(out);
            next_report = now + (uint64_t)O.report_sec * 1000u;
        }
        bool more = !stop_flag && S.attempted < O.limit && (H.ring_n > 0 || !seeds_eof);
        if (inflight == 0 && !more) break;
        if (stop_flag && inflight == 0) break;
        curl_multi_poll(M, NULL, 0, 50, NULL);
    }
    report(now_ms(), true);

    if (out != stdout) fclose(out);
    if (seeds != stdin) fclose(seeds);
    curl_slist_free_all(req_headers);
    curl_multi_cleanup(M);
    curl_global_cleanup();
    for (size_t i = 0; i < H.n; i++) {
        host_drop_queue(&H.h[i]);
        free(H.h[i].q);
        free(H.h[i].name);
        free(H.h[i].robots);
    }
    free(H.h); free(H.map); free(H.ring); free(seen_urls.s); free(seen_content.s);
    return 0;
}
