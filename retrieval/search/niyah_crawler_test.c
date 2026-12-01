#include "niyah_crawler.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void robots(const char *body, const char *agent, const char *path, bool expected)
{
    if (niyah_robots_path_allowed(path, body, agent) == expected) return;
    fprintf(stderr, "robots(%s, %s) = %s, expected %s\nbody:\n%s\n", agent, path,
            expected ? "disallowed" : "allowed", expected ? "allowed" : "disallowed", body);
    ++failures;
}

static void test_robots(void)
{
    const char *basic = "User-agent: *\nDisallow: /a\nAllow: /a/b\nDisallow:\n";
    robots(basic, "niyahbot", "/a/b/c", true);
    robots(basic, "niyahbot", "/a/c", false);
    robots(basic, "niyahbot", "/z", true);
    robots("User-agent: *\nDisallow: /p\nAllow: /p\n", "niyahbot", "/p", true);

    /* Lines ending in CRLF and values followed by spaces or comments. */
    robots("User-agent: *\r\nDisallow: /private\r\n", "niyahbot", "/private/x", false);
    robots("User-agent: *\nDisallow: /private # staff only\n", "niyahbot", "/private/x", false);
    robots("User-agent: *\nDisallow: /private \t\n", "niyahbot", "/private/x", false);
    robots("User-agent: *\nDisallow: /private # staff only\n", "niyahbot", "/public", true);

    /* Consecutive user-agent lines form one group (RFC 9309, 2.1). */
    robots("User-agent: niyahbot\nUser-agent: otherbot\nDisallow: /x\n", "niyahbot", "/x/1", false);
    robots("User-agent: otherbot\nUser-agent: niyahbot\nDisallow: /x\n", "niyahbot", "/x/1", false);
    robots("User-agent: otherbot\nDisallow: /x\nUser-agent: niyahbot\nDisallow: /y\n",
           "niyahbot", "/x/1", true);

    /* A group naming the crawler replaces the "*" group (RFC 9309, 2.2.1). */
    const char *groups = "User-agent: *\nDisallow: /\n\nUser-agent: niyahbot\nDisallow: /private\n";
    robots(groups, "niyahbot", "/public", true);
    robots(groups, "niyahbot", "/private/a", false);
    robots(groups, "otherbot", "/public", false);
    robots("User-agent: *\nAllow: /private/open\n\nUser-agent: niyahbot\nDisallow: /private\n",
           "niyahbot", "/private/open/x", false);
    robots("User-agent: niyahbot\nDisallow: /a\n\nUser-agent: *\nDisallow: /b\n\n"
           "User-agent: NIYAHBOT\nDisallow: /c\n", "niyahbot", "/c", false);
    robots("User-agent: niyahbot\nDisallow: /a\n\nUser-agent: *\nDisallow: /b\n\n"
           "User-agent: NIYAHBOT\nDisallow: /c\n", "niyahbot", "/b", true);

    /* The product token is the user agent up to its version or comment. */
    robots("User-agent: niyahbot\nDisallow: /x\n", "NiyahBot/1.0 (+https://example.test)", "/x", false);
    robots("User-agent: niyah\nDisallow: /x\n", "NiyahBot/1.0", "/x", true);

    /* "*" matches any sequence and a final "$" anchors the end (RFC 9309, 2.2.3). */
    const char *wild = "User-agent: *\nDisallow: /*.pdf$\nDisallow: /*?\nDisallow: /a*b*c\n";
    robots(wild, "niyahbot", "/docs/a.pdf", false);
    robots(wild, "niyahbot", "/docs/a.pdf.html", true);
    robots(wild, "niyahbot", "/docs/a.html", true);
    robots(wild, "niyahbot", "/page?x=1", false);
    robots(wild, "niyahbot", "/page", true);
    robots(wild, "niyahbot", "/a/x/b/y/c/z", false);
    robots(wild, "niyahbot", "/a/x/c/y/b", true);
    robots("User-agent: *\nDisallow: /fish$\nDisallow: /$price\n", "niyahbot", "/fish", false);
    robots("User-agent: *\nDisallow: /fish$\nDisallow: /$price\n", "niyahbot", "/fishing", true);
    robots("User-agent: *\nDisallow: /fish$\nDisallow: /$price\n", "niyahbot", "/$price/x", false);
}

/* Further RFC 9309 rules. */
static void test_robots_records_and_encoding(void)
{
    /* Section 2.2.4: other records must not end a group, including between
     * the user-agent lines that name it. */
    robots("User-agent: niyahbot\nSitemap: https://example.test/s.xml\n"
           "User-agent: otherbot\nDisallow: /x\n", "niyahbot", "/x", false);
    robots("User-agent: niyahbot\nCrawl-delay: 5\nUser-agent: otherbot\nDisallow: /x\n",
           "niyahbot", "/x", false);
    robots("User-agent: niyahbot\nDisallow: /a\nSitemap: https://example.test/s.xml\n"
           "Disallow: /b\n", "niyahbot", "/b", false);

    /* Section 2.2: a line ends in CR, LF or CRLF. */
    robots("User-agent: *\rDisallow: /private\r", "niyahbot", "/private/x", false);
    robots("User-agent: *\rDisallow: /private\r", "niyahbot", "/public", true);
    robots("User-agent: *\rDisallow: /private # staff\rAllow: /private/open\r", "niyahbot",
           "/private/open", true);

    /* The file is UTF-8, which may start with a byte order mark. */
    robots("\xef\xbb\xbfUser-agent: *\nDisallow: /x\n", "niyahbot", "/x", false);

    /* Section 2.2.2: the /robots.txt URI is implicitly allowed. */
    robots("User-agent: *\nDisallow: /\n", "niyahbot", "/robots.txt", true);
    robots("User-agent: *\nDisallow: /\n", "niyahbot", "/robots.txt.bak", false);

    /* Section 2.2.2: compare after percent-encoding non-ASCII octets and
     * decoding percent-encoded unreserved characters. */
    robots("User-agent: *\nDisallow: /foo/bar/\xe3\x83\x84\n", "niyahbot",
           "/foo/bar/%E3%83%84", false);
    robots("User-agent: *\nDisallow: /foo/bar/%E3%83%84\n", "niyahbot",
           "/foo/bar/\xe3\x83\x84", false);
    robots("User-agent: *\nDisallow: /%d8%b5\n", "niyahbot", "/\xd8\xb5/1", false);
    robots("User-agent: *\nDisallow: /foo/bar/baz\n", "niyahbot", "/foo/bar/%62%61%7A", false);
    robots("User-agent: *\nDisallow: /foo/bar/%62%61%7A\n", "niyahbot", "/foo/bar/baz", false);
    robots("User-agent: *\nDisallow: /%7Euser\n", "niyahbot", "/~user/x", false);
    /* An encoded reserved character stays distinct from the literal one. */
    robots("User-agent: *\nDisallow: /a%2Fb\n", "niyahbot", "/a/b", true);
    robots("User-agent: *\nDisallow: /a%2Fb\n", "niyahbot", "/a%2fb", false);
    /* "%2A" is a literal asterisk and not a wildcard. */
    robots("User-agent: *\nDisallow: /a%2Ab\n", "niyahbot", "/axxb", true);
    robots("User-agent: *\nDisallow: /a%2Ab\n", "niyahbot", "/a%2Ab", false);
    robots("User-agent: *\nDisallow: /a%2Ab\n", "niyahbot", "/a*b", false);
    robots("User-agent: *\nDisallow: /a%24\n", "niyahbot", "/a$/x", false);
    /* A lone percent sign is compared as written. */
    robots("User-agent: *\nDisallow: /100%\n", "niyahbot", "/100%", false);
    /* Rule length counts encoded octets, so both spellings tie and Allow wins. */
    robots("User-agent: *\nAllow: /\xe3\x83\x84\nDisallow: /%E3%83%84\n", "niyahbot",
           "/%E3%83%84", true);
}

static void test_frontier(void)
{
    NiyahCrawlItem storage[3];
    NiyahCrawlFrontier frontier;
    NiyahCrawlItem item;
    niyah_crawl_frontier_init(&frontier, storage, 3);

    assert(niyah_crawl_enqueue(&frontier, "https://example.test/a", 0, 10) == NIYAH_FETCH_ALLOW);
    assert(niyah_crawl_enqueue(&frontier, "https://example.test/b", 1, 11) == NIYAH_FETCH_ALLOW);
    assert(niyah_crawl_enqueue(&frontier, "https://example.test/a", 1, 12) == NIYAH_FETCH_DUPLICATE);
    assert(niyah_crawl_pop(&frontier, &item));
    assert(strcmp(item.url, "https://example.test/a") == 0 && item.depth == 0 &&
           item.discovered_unix_ms == 10);

    /* A popped URL stays known, so a link back to it does not queue it again. */
    assert(niyah_crawl_enqueue(&frontier, "https://example.test/a", 2, 13) == NIYAH_FETCH_DUPLICATE);
    assert(niyah_crawl_enqueue(&frontier, "https://example.test/c", 2, 14) == NIYAH_FETCH_ALLOW);
    assert(niyah_crawl_enqueue(&frontier, "https://example.test/b", 2, 15) == NIYAH_FETCH_DUPLICATE);
    assert(niyah_crawl_enqueue(&frontier, "https://example.test/d", 2, 16) == NIYAH_FETCH_FRONTIER_FULL);

    assert(niyah_crawl_pop(&frontier, &item) && strcmp(item.url, "https://example.test/b") == 0);
    assert(niyah_crawl_pop(&frontier, &item) && strcmp(item.url, "https://example.test/c") == 0);
    assert(!niyah_crawl_pop(&frontier, &item));
    assert(niyah_crawl_enqueue(&frontier, "", 0, 0) == NIYAH_FETCH_INVALID_URL);
}

int main(void)
{
    test_robots();
    test_robots_records_and_encoding();
    test_frontier();
    assert(failures == 0);
    return 0;
}
