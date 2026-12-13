#define _POSIX_C_SOURCE 200809L
#include "niyah_web.h"
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    size_t max_bytes;
    int truncated;
} MemSink;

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
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "NiyahCrawlerC/0.1");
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
