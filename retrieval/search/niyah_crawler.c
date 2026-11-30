#include "niyah_crawler.h"

#include <ctype.h>
#include <string.h>

void niyah_crawl_frontier_init(NiyahCrawlFrontier *frontier,
                               NiyahCrawlItem *storage,
                               size_t capacity) {
    if (!frontier) return;
    frontier->items = storage;
    frontier->count = 0;
    frontier->capacity = capacity;
    frontier->head = 0;
}

NiyahFetchDecision niyah_crawl_enqueue(NiyahCrawlFrontier *frontier,
                                       const char *url,
                                       uint32_t depth,
                                       uint64_t now_unix_ms) {
    if (!frontier || !frontier->items || !url || !*url) return NIYAH_FETCH_INVALID_URL;
    size_t n = strlen(url);
    if (n >= sizeof(frontier->items[0].url)) return NIYAH_FETCH_INVALID_URL;

    /* Popped items stay in storage, so a URL is queued at most once per crawl. */
    for (size_t i = 0; i < frontier->count; ++i) {
        if (strcmp(frontier->items[i].url, url) == 0) return NIYAH_FETCH_DUPLICATE;
    }
    if (frontier->count >= frontier->capacity) return NIYAH_FETCH_FRONTIER_FULL;

    NiyahCrawlItem *item = &frontier->items[frontier->count++];
    memcpy(item->url, url, n + 1);
    item->depth = depth;
    item->discovered_unix_ms = now_unix_ms;
    return NIYAH_FETCH_ALLOW;
}

bool niyah_crawl_pop(NiyahCrawlFrontier *frontier, NiyahCrawlItem *out) {
    if (!frontier || !out || frontier->head >= frontier->count) return false;
    *out = frontier->items[frontier->head++];
    return true;
}

typedef struct {
    bool matched;
    bool allowed;
    size_t length;
} RobotsRule;

static bool equal_ci(const char *a, size_t a_len, const char *b, size_t b_len) {
    if (a_len != b_len) return false;
    for (size_t i = 0; i < a_len; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

static bool blank(char c) {
    return c == ' ' || c == '\t';
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* One octet of a path or rule in the comparison form of RFC 9309, section
 * 2.2.2. Values below 256 stand for themselves. Adding 256 marks an octet that
 * is compared in percent-encoded form: other than an unreserved character
 * written as %XX, a non-ASCII octet, and a literal "*" or "$", which section
 * 2.2.3 spells %2A and %24. */
static int next_octet(const char **cursor, const char *end) {
    const char *p = *cursor;
    const unsigned char c = (unsigned char)*p;
    if (c == '%' && end - p >= 3 && hex_value(p[1]) >= 0 && hex_value(p[2]) >= 0) {
        const int v = hex_value(p[1]) * 16 + hex_value(p[2]);
        *cursor = p + 3;
        if (v < 128 && (isalnum(v) || v == '-' || v == '.' || v == '_' || v == '~')) return v;
        return 256 + v;
    }
    *cursor = p + 1;
    if (c >= 128 || c == '*' || c == '$') return 256 + c;
    return c;
}

/* RFC 9309, section 2.2.3: "*" matches any sequence of characters and a "$"
 * at the end of a rule anchors it to the end of the path. Otherwise a rule
 * matches a prefix of the path. */
static bool rule_match(const char *path, const char *rule, size_t rule_len) {
    const char *end = rule + rule_len, *path_end = path + strlen(path);
    const bool anchored = rule_len > 0 && end[-1] == '$';
    if (anchored) --end;
    const char *p = path, *r = rule, *star_rule = NULL, *star_path = NULL;
    for (;;) {
        if (r < end && *r == '*') {
            while (r < end && *r == '*') ++r;
            star_rule = r;
            star_path = p;
            continue;
        }
        if (r == end && (!anchored || p == path_end)) return true;
        if (r < end && p < path_end) {
            const char *next_path = p, *next_rule = r;
            if (next_octet(&next_path, path_end) == next_octet(&next_rule, end)) {
                p = next_path;
                r = next_rule;
                continue;
            }
        }
        if (!star_rule || star_path == path_end) return false;
        (void)next_octet(&star_path, path_end);
        p = star_path;
        r = star_rule;
    }
}

/* Rule length in comparison form, so that both spellings of an octet weigh the same. */
static size_t rule_length(const char *rule, size_t rule_len) {
    const char *end = rule + rule_len;
    size_t length = 0;
    while (rule < end) {
        if (*rule == '*' || (*rule == '$' && rule + 1 == end)) {
            ++rule;
            ++length;
        } else {
            length += next_octet(&rule, end) >= 256 ? 3u : 1u;
        }
    }
    return length;
}

static void consider(RobotsRule *best, bool allow, size_t length) {
    /* The longest rule wins. On a tie between Allow and Disallow, Allow wins. */
    if (!best->matched || length > best->length || (allow && length == best->length))
        *best = (RobotsRule){true, allow, length};
}

bool niyah_robots_path_allowed(const char *path,
                               const char *robots_body,
                               const char *user_agent) {
    if (!path || !robots_body) return true;
    if (strcmp(path, "/robots.txt") == 0) return true;
    if (strncmp(robots_body, "\xef\xbb\xbf", 3) == 0) robots_body += 3;
    /* Groups name a product token, such as "niyahbot" in "NiyahBot/1.0". */
    const char *agent = user_agent ? user_agent : "";
    const size_t agent_len = strcspn(agent, "/ \t;(");

    enum { GROUP_NONE, GROUP_STAR, GROUP_AGENT } group = GROUP_NONE;
    bool reading_agents = false, agent_group_seen = false;
    RobotsRule agent_best = {false, true, 0}, star_best = {false, true, 0};

    for (const char *line = robots_body; *line;) {
        /* Lines end in CR, LF or CRLF; the empty line inside CRLF is ignored. */
        const char *line_end = line + strcspn(line, "\r\n");
        const char *end = line + strcspn(line, "#\r\n");
        const char *colon = memchr(line, ':', (size_t)(end - line));
        if (colon) {
            const char *field = line, *field_end = colon, *value = colon + 1;
            while (field < field_end && blank(*field)) ++field;
            while (field_end > field && blank(field_end[-1])) --field_end;
            while (value < end && blank(*value)) ++value;
            while (end > value && blank(end[-1])) --end;
            const size_t field_len = (size_t)(field_end - field), value_len = (size_t)(end - value);

            if (equal_ci(field, field_len, "user-agent", 10)) {
                /* Consecutive user-agent lines name the same group (RFC 9309, 2.1). */
                if (!reading_agents) group = GROUP_NONE;
                reading_agents = true;
                if (agent_len && equal_ci(value, value_len, agent, agent_len)) {
                    group = GROUP_AGENT;
                    agent_group_seen = true;
                } else if (group == GROUP_NONE && value_len == 1 && *value == '*') {
                    group = GROUP_STAR;
                }
            } else {
                const bool allow = equal_ci(field, field_len, "allow", 5);
                const bool disallow = equal_ci(field, field_len, "disallow", 8);
                /* Other records, such as Sitemap, do not end a group (2.2.4). */
                if (allow || disallow) reading_agents = false;
                /* An empty Allow or Disallow has no effect. */
                if ((allow || disallow) && group != GROUP_NONE && value_len &&
                    rule_match(path, value, value_len))
                    consider(group == GROUP_AGENT ? &agent_best : &star_best, allow,
                             rule_length(value, value_len));
            }
        }
        if (*line_end == '\0') break;
        line = line_end + 1;
    }

    /* A group naming the crawler replaces the "*" group (RFC 9309, 2.2.1). */
    const RobotsRule *best = agent_group_seen ? &agent_best : &star_best;
    return !best->matched || best->allowed;
}
