#ifndef NIYAH_NATIVE_CRAWLER_H
#define NIYAH_NATIVE_CRAWLER_H

#ifdef NIYAH_SEARCH_CRAWLER_H
#error "retrieval/native/niyah_crawler.h and retrieval/search/niyah_crawler.h define the same symbols with different ABIs; include only one per translation unit"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char *url;
    uint32_t depth;
} NiyahCrawlTarget;

typedef struct {
    size_t max_pages;
    size_t max_bytes_per_page;
    uint32_t max_depth;
    unsigned request_timeout_ms;
    bool obey_robots;
} NiyahCrawlPolicy;

/* items[0, count) holds every URL enqueued since init, so a URL is queued at
 * most once. items[head, count) are waiting to be popped, in FIFO order. */
typedef struct {
    NiyahCrawlTarget *items;
    size_t count;
    size_t capacity;
    size_t head;
} NiyahCrawlFrontier;

void niyah_crawl_frontier_init(NiyahCrawlFrontier *frontier);
void niyah_crawl_frontier_free(NiyahCrawlFrontier *frontier);
/* Returns 1 when url is new. A URL already queued keeps one entry and takes
 * the smaller depth; a URL already popped is not queued again. Both return 0,
 * as does an allocation failure. */
int niyah_crawl_enqueue(NiyahCrawlFrontier *frontier,
                        const char *url,
                        uint32_t depth);
/* out->url is a copy the caller frees. */
int niyah_crawl_pop(NiyahCrawlFrontier *frontier,
                    NiyahCrawlTarget *out);

#ifdef __cplusplus
}
#endif

#endif
