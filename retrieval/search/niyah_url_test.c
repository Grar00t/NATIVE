#include "niyah_url.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int failures;

/* expected == NULL means the reference must be rejected. */
static void resolves(const char *base, const char *reference, const char *expected)
{
    char out[2048];
    const bool ok = niyah_url_resolve(base, reference, out, sizeof(out));
    if (expected ? ok && strcmp(out, expected) == 0 : !ok) return;
    fprintf(stderr, "resolve(\"%s\", \"%s\") = %s, expected %s\n", base, reference,
            ok ? out : "(rejected)", expected ? expected : "(rejected)");
    ++failures;
}

static void canonical(const char *input, const char *expected)
{
    char out[2048];
    const bool ok = niyah_url_canonicalize(input, out, sizeof(out));
    if (expected ? ok && strcmp(out, expected) == 0 : !ok) return;
    fprintf(stderr, "canonicalize(\"%s\") = %s, expected %s\n", input,
            ok ? out : "(rejected)", expected ? expected : "(rejected)");
    ++failures;
}

int main(void)
{
    canonical("HTTPS://Example.COM:443/a#frag", "https://example.com/a");
    canonical("http://Example.com?x=1", "http://example.com/?x=1");
    canonical("https://example.com/a/./b/../c?x=/y/../z", "https://example.com/a/c?x=/y/../z");
    canonical("ftp://example.com/", NULL);

    resolves("https://example.com/docs/page.html", "../api?q=1#top", "https://example.com/api?q=1");
    resolves("https://example.com/docs/page.html", "/root", "https://example.com/root");
    resolves("https://example.com/docs/page.html", "//cdn.example/x", "https://cdn.example/x");

    /* RFC 3986 section 5.4.1, normal examples. Fragments are removed from the
     * crawl identity and an empty path after an authority becomes "/". */
    const char *rfc_base = "http://a/b/c/d;p?q";
    static const char *const normal[][2] = {
        {"g", "http://a/b/c/g"},         {"./g", "http://a/b/c/g"},
        {"g/", "http://a/b/c/g/"},       {"/g", "http://a/g"},
        {"//g", "http://g/"},            {"?y", "http://a/b/c/d;p?y"},
        {"g?y", "http://a/b/c/g?y"},     {"#s", "http://a/b/c/d;p?q"},
        {"g#s", "http://a/b/c/g"},       {"g?y#s", "http://a/b/c/g?y"},
        {";x", "http://a/b/c/;x"},       {"g;x", "http://a/b/c/g;x"},
        {"g;x?y#s", "http://a/b/c/g;x?y"}, {"", "http://a/b/c/d;p?q"},
        {".", "http://a/b/c/"},          {"./", "http://a/b/c/"},
        {"..", "http://a/b/"},           {"../", "http://a/b/"},
        {"../g", "http://a/b/g"},        {"../..", "http://a/"},
        {"../../", "http://a/"},         {"../../g", "http://a/g"},
    };
    for (size_t i = 0; i < sizeof(normal) / sizeof(normal[0]); ++i)
        resolves(rfc_base, normal[i][0], normal[i][1]);

    /* RFC 3986 section 5.4.2, abnormal examples, except "http:g", which
     * has no authority and is not a crawlable HTTP URL. */
    static const char *const abnormal[][2] = {
        {"../../../g", "http://a/g"},    {"../../../../g", "http://a/g"},
        {"/./g", "http://a/g"},          {"/../g", "http://a/g"},
        {"g.", "http://a/b/c/g."},       {".g", "http://a/b/c/.g"},
        {"g..", "http://a/b/c/g.."},     {"..g", "http://a/b/c/..g"},
        {"./../g", "http://a/b/g"},      {"./g/.", "http://a/b/c/g/"},
        {"g/./h", "http://a/b/c/g/h"},   {"g/../h", "http://a/b/c/h"},
        {"g;x=1/./y", "http://a/b/c/g;x=1/y"}, {"g;x=1/../y", "http://a/b/c/y"},
        {"g?y/./x", "http://a/b/c/g?y/./x"},   {"g?y/../x", "http://a/b/c/g?y/../x"},
        {"g#s/./x", "http://a/b/c/g"},   {"g#s/../x", "http://a/b/c/g"},
    };
    for (size_t i = 0; i < sizeof(abnormal) / sizeof(abnormal[0]); ++i)
        resolves(rfc_base, abnormal[i][0], abnormal[i][1]);

    /* A base without a path must not merge the reference into the host. */
    resolves("https://example.com", "page", "https://example.com/page");
    resolves("https://example.com?x=1", "a", "https://example.com/a");
    resolves("https://example.com?x=1", "#top", "https://example.com/?x=1");

    /* Queries are copied as written, including slashes and dot segments. */
    resolves("https://example.com/docs/p", "x?next=https://other.example/b/../c",
             "https://example.com/docs/x?next=https://other.example/b/../c");
    resolves("https://example.com/a/b", "/s?q=a//b", "https://example.com/s?q=a//b");

    /* A reference with a scheme other than http or https is not a crawl target. */
    static const char *const rejected[] = {
        "mailto:office@example.com", "javascript:void(0)", "tel:+966110000000",
        "data:text/plain,x", "ftp://example.com/file", "g:h",
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i)
        resolves(rfc_base, rejected[i], NULL);
    resolves(rfc_base, "HTTPS://Example.com/x", "https://example.com/x");
    resolves(rfc_base, "./a:b", "http://a/b/c/a:b");

    /* RFC 3986 section 2 allows no control characters or spaces. A control
     * byte would end a request line early, so the URL is refused. */
    resolves(rfc_base, "g\r\nHost: other.example", NULL);
    resolves(rfc_base, "g\th", NULL);
    resolves(rfc_base, "g\x7f", NULL);
    canonical("http://example.com/a\nb", NULL);
    canonical("http://example.com/?q=\x01", NULL);
    canonical("http://exa mple.com/", NULL);
    canonical("http://good.example\\@other.example/", NULL);
    /* A space in a path or query is written as %20. */
    canonical("http://example.com/my page?q=a b", "http://example.com/my%20page?q=a%20b");
    resolves("http://a/b/c", "x y", "http://a/b/x%20y");

    /* Section 6.2.2.1: scheme and host ignore case, userinfo does not. */
    canonical("HTTP://User:PassWord@Example.COM:80/x", "http://User:PassWord@example.com/x");

    /* RFC 9110 section 4.2.1: an http or https URI with an empty host is
     * invalid, whether or not a port or userinfo surrounds it. */
    canonical("https://:443", NULL);
    canonical("http://:80/x", NULL);
    canonical("http://:8080/", NULL);
    canonical("https://user@/", NULL);
    canonical("https://user@:443/", NULL);
    canonical("https://user:443@", NULL);
    resolves(rfc_base, "//:80/x", NULL);
    resolves(rfc_base, "https://:443", NULL);
    canonical("https://user@host.test:443/", "https://user@host.test/");
    canonical("http://[::1]:8080/", "http://[::1]:8080/");

    assert(failures == 0);
    return 0;
}
