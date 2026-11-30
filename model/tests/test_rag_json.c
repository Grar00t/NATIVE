/* Regression tests for the SearXNG JSON result parser. */
#include "../Core_CPP/casper_rag.c"
#include <stdio.h>
#include <string.h>

static int failed = 0;
static void check(int ok, const char *label) {
    if (!ok) { fprintf(stderr, "FAIL %s\n", label); ++failed; }
}

static RagResult r[4];

/* Parses a NUL-terminated literal with its full length. */
static int parse(const char *json) {
    memset(r, 0, sizeof(r));
    return parse_searxng(json, strlen(json), r, 4, NULL);
}

/* Parses len bytes, for inputs that hold NUL or extend past len. */
static int parse_n(const char *json, size_t len) {
    memset(r, 0, sizeof(r));
    return parse_searxng(json, len, r, 4, NULL);
}

static void field_order_and_nesting(void) {
    check(parse("{\"results\":[{\"title\":\"Title A\",\"url\":\"https://example.test/a\",\"content\":\"Snippet A\"},"
                "{\"url\":\"https://example.test/b\",\"nested\":{\"title\":\"Wrong\",\"url\":\"https://bad.test/\"},"
                "\"content\":\"Snippet B\",\"title\":\"Title B\"}]}") == 2, "result count independent of key order");
    check(strcmp(r[0].title, "Title A") == 0, "title before URL");
    check(strcmp(r[0].snippet, "Snippet A") == 0, "first snippet");
    check(strcmp(r[1].title, "Title B") == 0, "title after URL and nested object");
    check(strcmp(r[1].url, "https://example.test/b") == 0, "top-level URL only");

    check(parse("{\"results\":[{\"url\":\"https://example.test/c\",\"content\":\"No title\"},"
                "{\"title\":\"Second title\",\"url\":\"https://example.test/d\",\"content\":\"Second\"}]}") == 2,
          "missing title does not consume next result");
    check(r[0].title[0] == '\0', "missing title stays blank");
    check(strcmp(r[1].title, "Second title") == 0, "second title retained");

    check(parse("{\"results\":[{\"content\":\"Quoted \\\"brace}\\\" snippet\","
                "\"url\":\"https://example.test/e\",\"title\":\"Escaped\"}]}") == 1,
          "escaped quote and brace in JSON string");
    check(strcmp(r[0].snippet, "Quoted \"brace}\" snippet") == 0, "decode escaped string");

    check(parse("{\"results\":[{\"url\":\"file:///etc/passwd\",\"title\":\"Bad\"}]}") == 0,
          "reject unsupported URL scheme");
    check(parse("{\"results\":[{\"url\":\"https://\"}]}") == 0, "reject URL with no host");
    check(parse("{\"results\":[{\"url\":42}]}") == 0, "reject non-string URL");
    check(parse("{\"results\":[{\"url\":\"https://example.test/f\",\"title\":7}]}") == 1 &&
          r[0].title[0] == '\0', "non-string title stays blank");
    check(parse("{\"results\":{\"url\":\"https://example.test/g\"}}") == 0, "results must be an array");
    check(parse("{\"other\":[]}") == 0, "missing results");
    check(parse("[{\"url\":\"https://example.test/h\"}]") == -1, "root must be an object");
    check(parse("{\"results\":[1,{\"url\":\"https://example.test/i\"},{\"url\":\"https://example.test/j\"},"
                "{\"url\":\"https://example.test/k\"},{\"url\":\"https://example.test/l\"},"
                "{\"url\":\"https://example.test/m\"}]}") == 4 &&
          strcmp(r[3].url, "https://example.test/l") == 0, "skip non-object entries and stop at max");
}

static void unicode(void) {
    const char *raw = "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9";
    check(parse("{\"results\":[{\"url\":\"https://example.test/ar\",\"title\":\""
                "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9\"}]}") == 1 &&
          strcmp(r[0].title, raw) == 0, "Arabic UTF-8 title");
    check(parse("{\"results\":[{\"url\":\"https://example.test/ar\",\"title\":"
                "\"\\u0627\\u0644\\u0639\\u0631\\u0628\\u064a\\u0629\"}]}") == 1 &&
          strcmp(r[0].title, raw) == 0, "Arabic \\u escapes decode to the same bytes");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"content\":\"\\uD83D\\uDE00\"}]}") == 1 &&
          strcmp(r[0].snippet, "\xf0\x9f\x98\x80") == 0, "surrogate pair decodes to one code point");

    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\\uD800\"}]}") == -1,
          "lone high surrogate");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\\uDC00\"}]}") == -1,
          "lone low surrogate");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\\uD83Dx\"}]}") == -1,
          "high surrogate followed by a character");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\xc3\x28\"}]}") == -1,
          "invalid UTF-8 continuation");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\xc0\xaf\"}]}") == -1,
          "overlong UTF-8");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\xed\xa0\x80\"}]}") == -1,
          "UTF-8 encoded surrogate");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\\x41\"}]}") == -1,
          "unknown escape");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\\u12G4\"}]}") == -1,
          "non-hex \\u escape");
    check(parse("{\"results\":[{\"url\":\"https://example.test/s\",\"title\":\"\\u12\"}]}") == -1,
          "short \\u escape");
}

static void boundaries(void) {
    static const char trailing[] = "{\"results\":[{\"url\":\"https://example.test/t\"}]}";
    char buf[96];

    check(parse("{\"results\":[{\"url\":\"https://example.test/t\"}]} x") == -1, "trailing bytes");
    check(parse("{\"results\":[{\"url\":\"https://example.test/t\"}]}\r\n\t ") == 1, "trailing whitespace");
    check(parse("{\"results\":[{\"url\":\"https://example.test/t\"}]}{}") == -1, "second root value");

    memcpy(buf, trailing, sizeof(trailing) - 1u);
    memcpy(buf + sizeof(trailing) - 1u, "GARBAGE", 8u);
    check(parse_n(buf, sizeof(trailing) - 1u) == 1, "explicit length ignores bytes after it");
    check(parse_n("{\"results\":[]}\0 ", 16u) == -1, "raw NUL inside the length");
    check(parse_n("", 0u) == -1, "empty input");

    check(parse("{\"results\":[{\"url\":\"https://example.test/n\\u0000.evil\"}]}") == 0 && r[0].url[0] == '\0',
          "U+0000 in URL rejects the result");
    check(parse("{\"results\":[{\"url\":\"https://example.test/n\",\"title\":\"a\\u0000b\"}]}") == 0,
          "U+0000 in title rejects the result");
    check(parse("{\"results\":[{\"url\":\"https://example.test/n\",\"other\":\"a\\u0000b\"}]}") == 1,
          "U+0000 in an unused field is ignored");

    check(parse("{\"results\":[{\"url\":\"https://example.test/a\",\"url\":\"https://evil.test/\"}]}") == 0,
          "repeated url key");
    check(parse("{\"results\":[{\"url\":\"https://example.test/a\",\"title\":\"A\",\"title\":\"B\"}]}") == 0,
          "repeated title key");
    check(parse("{\"results\":[{\"url\":\"https://example.test/a\",\"content\":\"A\",\"content\":\"B\"}]}") == 0,
          "repeated content key");
    check(parse("{\"results\":[{\"url\":\"https://example.test/a\",\"x\":1,\"x\":2}]}") == 1,
          "repeated unused key is ignored");
    check(parse("{\"results\":[],\"results\":[{\"url\":\"https://example.test/a\"}]}") == -1,
          "repeated results key");
}

/* The root object, the results array and one result use three levels. */
static int parse_depth(int depth) {
    char buf[256];
    size_t o = 0u;
    int i, extra = depth - 3;
    o += (size_t)snprintf(buf, sizeof(buf), "{\"results\":[{\"url\":\"https://example.test/d\",\"x\":");
    for (i = 0; i < extra; ++i) buf[o++] = '[';
    for (i = 0; i < extra; ++i) buf[o++] = ']';
    buf[o++] = '}'; buf[o++] = ']'; buf[o++] = '}';
    return parse_n(buf, o);
}

static void depth_limit(void) {
    check(parse_depth(64) == 1, "nesting depth 64 accepted");
    check(parse_depth(65) == -1, "nesting depth 65 rejected");
}

static void sizes(void) {
    static const char head[] = "{\"results\":[{\"url\":\"";
    static const char tail[] = "\",\"title\":\"";
    char json[RAG_URL_MAX + 1200];
    char url[RAG_URL_MAX + 1];
    size_t o, i;
    const char *why = NULL;
    char *big;

    /* A URL is used whole or not at all. */
    memcpy(url, "https://example.test/", 21u);
    for (i = 21u; i < RAG_URL_MAX; ++i) url[i] = 'a';
    url[RAG_URL_MAX] = '\0';
    (void)snprintf(json, sizeof(json), "%s%s\"}]}", head, url);
    check(parse(json) == 0 && r[0].url[0] == '\0', "URL of RAG_URL_MAX bytes is rejected, not cut");
    url[RAG_URL_MAX - 1u] = '\0';
    (void)snprintf(json, sizeof(json), "%s%s\"}]}", head, url);
    check(parse(json) == 1 && strcmp(r[0].url, url) == 0, "URL of RAG_URL_MAX - 1 bytes is kept");

    /* A long Arabic title is cut on a code point boundary. */
    o = (size_t)snprintf(json, sizeof(json), "%shttps://example.test/long%s", head, tail);
    for (i = 0u; i < 200u; ++i) { json[o++] = '\xd8'; json[o++] = '\xa8'; }
    memcpy(json + o, "\"}]}", 5u);
    check(parse(json) == 1 && strlen(r[0].title) == 254u &&
          (unsigned char)r[0].title[252] == 0xd8u && (unsigned char)r[0].title[253] == 0xa8u,
          "long title cut between code points");

    /* An HBuf holds at most HBUF_MAX - 1 bytes before its terminating NUL. */
    big = (char *)malloc(HBUF_MAX);
    check(big != NULL, "allocate HBUF_MAX bytes");
    if (!big) return;
    o = (size_t)snprintf(big, HBUF_MAX, "{\"results\":[{\"url\":\"https://example.test/big\"}]}");
    memset(big + o, ' ', HBUF_MAX - o);
    memset(r, 0, sizeof(r));
    check(parse_searxng(big, HBUF_MAX - 1u, r, 4, &why) == 1, "HBUF_MAX - 1 bytes accepted");
    check(parse_searxng(big, HBUF_MAX, r, 4, &why) == -1 && why && strcmp(why, "response size") == 0,
          "HBUF_MAX bytes rejected");
    free(big);
}

int main(void) {
    field_order_and_nesting();
    unicode();
    boundaries();
    depth_limit();
    sizes();
    if (!failed) puts("RAG_JSON_REGRESSION=PASS");
    return failed ? 1 : 0;
}
