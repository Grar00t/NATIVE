#define _POSIX_C_SOURCE 200809L
#include "niyah_web.h"
#include "../search/niyah_url.h"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    size_t max_bytes;
    int truncated;
} MemSink;

static bool host_ipv4_is_public(uint32_t a) {
    const unsigned o1 = (a >> 24) & 255u;
    const unsigned o2 = (a >> 16) & 255u;
    const unsigned o3 = (a >> 8) & 255u;
    if (o1 == 0u || o1 == 10u || o1 == 127u) return false;
    if (o1 == 100u && o2 >= 64u && o2 <= 127u) return false;
    if (o1 == 169u && o2 == 254u) return false;
    if (o1 == 172u && o2 >= 16u && o2 <= 31u) return false;
    if (o1 == 192u && o2 == 168u) return false;
    if (o1 == 192u && o2 == 0u && (o3 == 0u || o3 == 2u)) return false;
    if (o1 == 192u && o2 == 88u && o3 == 99u) return false;
    if (o1 == 198u && o2 == 51u && o3 == 100u) return false;
    if (o1 == 203u && o2 == 0u && o3 == 113u) return false;
    if (o1 == 198u && (o2 == 18u || o2 == 19u)) return false;
    if (o1 >= 224u) return false;
    return true;
}

static uint32_t read_u32_be(const uint8_t *b, size_t at) {
    return ((uint32_t)b[at] << 24) |
           ((uint32_t)b[at + 1] << 16) |
           ((uint32_t)b[at + 2] << 8) |
           (uint32_t)b[at + 3];
}

static bool host_ipv6_is_public(const uint8_t *b) {
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(b, mapped, 12) == 0) return host_ipv4_is_public(read_u32_be(b, 12));
    static const uint8_t nat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
    if (memcmp(b, nat64, 12) == 0) return host_ipv4_is_public(read_u32_be(b, 12));
    if ((b[0] & 0xe0u) != 0x20u) return false;
    if (b[0] == 0x20u && b[1] == 0x02u) return host_ipv4_is_public(read_u32_be(b, 2));
    if (b[0] == 0x20u && b[1] == 0x01u) {
        if ((b[2] & 0xfeu) == 0u) return false;
        if (b[2] == 0x0du && b[3] == 0xb8u) return false;
    }
    if (b[0] == 0x3fu && b[1] == 0xffu && (b[2] & 0xf0u) == 0u) return false;
    return true;
}

static bool sockaddr_is_public(const struct sockaddr *sa) {
    if (!sa) return false;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in4 = (const struct sockaddr_in *)sa;
        return host_ipv4_is_public(ntohl(in4->sin_addr.s_addr));
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        return host_ipv6_is_public(in6->sin6_addr.s6_addr);
    }
    return false;
}

static curl_socket_t ssrf_opensocket_cb(void *clientp,
                                      curlsocktype purpose,
                                      struct curl_sockaddr *address) {
    (void)clientp;
    (void)purpose;
    if (!address || !sockaddr_is_public(&address->addr)) {
        return CURL_SOCKET_BAD;
    }
    int fd = socket(address->family, address->socktype, address->protocol);
    if (fd < 0) return CURL_SOCKET_BAD;
    return (curl_socket_t)fd;
}

char *niyah_web_canonicalize_url(const char *url) {
    if (!url || !url[0]) return NULL;
    char buf[4096];
    if (!niyah_url_canonicalize(url, buf, sizeof(buf))) return NULL;
    return strdup(buf);
}

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    MemSink *s = (MemSink *)userdata;
    if (s->max_bytes > 0 && s->len >= s->max_bytes) {
        s->truncated = 1;
        return 0;
    }
    size_t take = total;
    if (s->max_bytes > 0 && s->len + take > s->max_bytes) {
        take = s->max_bytes - s->len;
        s->truncated = 1;
    }
    if (s->len + take + 1 > s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 8192;
        while (ncap < s->len + take + 1) ncap *= 2;
        char *nb = realloc(s->buf, ncap);
        if (!nb) return 0;
        s->buf = nb;
        s->cap = ncap;
    }
    memcpy(s->buf + s->len, ptr, take);
    s->len += take;
    s->buf[s->len] = '\0';
    return s->truncated ? 0 : total;
}

void niyah_web_document_free(NiyahWebDocument *doc) {
    if (!doc) return;
    free(doc->url);
    free(doc->canonical_url);
    free(doc->content_type);
    free(doc->body);
    memset(doc, 0, sizeof(*doc));
}

int niyah_web_fetch(const char *url,
                    const NiyahWebFetchOptions *options,
                    NiyahWebDocument *out) {
    if (!url || !out) return -1;
    memset(out, 0, sizeof(*out));

    size_t max_bytes = (options && options->max_bytes > 0) ? options->max_bytes : 200000;
    long timeout_ms = (options && options->timeout_ms > 0) ? (long)options->timeout_ms : 8000L;
    long follow = (options && options->follow_redirects) ? 1L : 0L;

    CURL *curl = curl_easy_init();
    if (!curl) return -2;

    MemSink sink = {0};
    sink.max_bytes = max_bytes;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 (compatible; NiyahCrawler/0.1)");
    /* Threads + timeouts: never use SIGALRM for DNS. */
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    /* NIYAH_DOH_URL (e.g. https://1.1.1.1/dns-query) bypasses a slow local resolver. */
    const char *doh = getenv("NIYAH_DOH_URL");
    if (doh && doh[0]) curl_easy_setopt(curl, CURLOPT_DOH_URL, doh);
#if CURL_AT_LEAST_VERSION(7, 85, 0)
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https") != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https") != CURLE_OK) {
        curl_easy_cleanup(curl);
        return -2;
    }
#else
    if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS) != CURLE_OK ||
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS) != CURLE_OK) {
        curl_easy_cleanup(curl);
        return -2;
    }
#endif
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, ssrf_opensocket_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, follow);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);

    CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK && !(rc == CURLE_WRITE_ERROR && sink.truncated)) {
        free(sink.buf);
        curl_easy_cleanup(curl);
        return (int)rc;
    }

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out->status_code);
    char *eff = NULL, *ctype = NULL;
    if (curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff) == CURLE_OK && eff)
        out->canonical_url = strdup(eff);
    if (curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &ctype) == CURLE_OK && ctype)
        out->content_type = strdup(ctype);

    out->url = strdup(url);
    out->body = sink.buf ? sink.buf : strdup("");
    out->body_size = sink.len;

    curl_easy_cleanup(curl);
    return 0;
}
