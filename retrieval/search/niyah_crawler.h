#ifndef NIYAH_SEARCH_CRAWLER_H
#define NIYAH_SEARCH_CRAWLER_H

#ifdef NIYAH_NATIVE_CRAWLER_H
#error "retrieval/native/niyah_crawler.h and retrieval/search/niyah_crawler.h define the same symbols with different ABIs; include only one per translation unit"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NIYAH_FETCH_ALLOW = 0,
    NIYAH_FETCH_BLOCKED_ROBOTS = 1,
    NIYAH_FETCH_INVALID_URL = 2,
    NIYAH_FETCH_FRONTIER_FULL = 3,
    NIYAH_FETCH_DUPLICATE = 4
} NiyahFetchDecision;

typedef struct {
    char url[2048];
    uint32_t depth;
    uint64_t discovered_unix_ms;
} NiyahCrawlItem;

/* items[0, count) holds every URL enqueued since init, so a URL is queued at
 * most once per crawl. items[head, count) are waiting to be popped, in FIFO
 * order. capacity bounds the number of distinct URLs in one crawl. */
typedef struct {
    NiyahCrawlItem *items;
    size_t count;
    size_t capacity;
    size_t head;
} NiyahCrawlFrontier;

void niyah_crawl_frontier_init(NiyahCrawlFrontier *frontier,
                               NiyahCrawlItem *storage,
                               size_t capacity);
NiyahFetchDecision niyah_crawl_enqueue(NiyahCrawlFrontier *frontier,
                                       const char *url,
                                       uint32_t depth,
                                       uint64_t now_unix_ms);
bool niyah_crawl_pop(NiyahCrawlFrontier *frontier, NiyahCrawlItem *out);

/* robots.txt matching per RFC 9309: groups by product token, a group naming
 * the crawler replaces the "*" group, longest rule wins with Allow on a tie,
 * and "*" and "$" wildcards. path is the URL path with its query. Fetching
 * robots.txt and its caching and error rules live above this ABI. */
bool niyah_robots_path_allowed(const char *path,
                               const char *robots_body,
                               const char *user_agent);

#ifdef __cplusplus
}
#endif

#endif
