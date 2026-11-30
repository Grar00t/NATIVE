#include "niyah_url.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool prefix_ci(const char *s, const char *prefix)
{
    while (*prefix) {
        unsigned char a = (unsigned char)*s++;
        unsigned char b = (unsigned char)*prefix++;
        if (a == 0u || tolower(a) != tolower(b)) return false;
    }
    return true;
}

static bool append_char(char *out, size_t cap, size_t *len, char c)
{
    if (*len >= cap - 1u) return false;
    out[(*len)++] = c;
    out[*len] = '\0';
    return true;
}

static bool append_range(char *out, size_t cap, size_t *len,
                         const char *begin, const char *end)
{
    for (const char *p = begin; p < end; ++p)
        if (!append_char(out, cap, len, *p)) return false;
    return true;
}

static bool starts(const char *in, const char *end, const char *literal)
{
    const size_t n = strlen(literal);
    return (size_t)(end - in) >= n && memcmp(in, literal, n) == 0;
}

static bool equals(const char *in, const char *end, const char *literal)
{
    const size_t n = strlen(literal);
    return (size_t)(end - in) == n && memcmp(in, literal, n) == 0;
}

/* Appends a path or query, writing each space as "%20". */
static bool append_encoded(char *out, size_t cap, size_t *len,
                           const char *begin, const char *end)
{
    for (const char *p = begin; p < end; ++p) {
        if (*p == ' ') {
            if (!append_char(out, cap, len, '%') || !append_char(out, cap, len, '2') ||
                !append_char(out, cap, len, '0')) return false;
        } else if (!append_char(out, cap, len, *p)) return false;
    }
    return true;
}

/* RFC 3986, section 5.2.4. Appends the path [in, end) without dot segments.
 * Output before *len, such as the scheme and host, is never removed. */
static bool remove_dot_segments(const char *in, const char *end,
                                char *out, size_t cap, size_t *len)
{
    const size_t floor = *len;
    while (in < end) {
        if (starts(in, end, "../")) {
            in += 3;
        } else if (starts(in, end, "./") || starts(in, end, "/./")) {
            in += 2;
        } else if (equals(in, end, "/.")) {
            end = in + 1;
        } else if (starts(in, end, "/../") || equals(in, end, "/..")) {
            if (starts(in, end, "/../")) in += 3;
            else end = in + 1;
            while (*len > floor && out[*len - 1u] != '/') --*len;
            if (*len > floor) --*len;
            out[*len] = '\0';
        } else if (equals(in, end, ".") || equals(in, end, "..")) {
            in = end;
        } else {
            const char *segment_end = in + (*in == '/');
            while (segment_end < end && *segment_end != '/') ++segment_end;
            if (!append_encoded(out, cap, len, in, segment_end)) return false;
            in = segment_end;
        }
    }
    return true;
}

bool niyah_url_canonicalize(const char *input, char *output, size_t output_size)
{
    if (!input || !output || output_size < 8u) return false;
    output[0] = '\0';

    const char *p = input;
    const char *scheme = NULL;
    size_t scheme_len = 0u;
    if (prefix_ci(p, "https://")) { scheme = "https://"; scheme_len = 8u; }
    else if (prefix_ci(p, "http://")) { scheme = "http://"; scheme_len = 7u; }
    else return false;

    /* Control bytes are never part of a URL (RFC 3986, section 2). */
    for (const char *q = input; *q && *q != '#'; ++q)
        if ((unsigned char)*q < 0x20u || *q == 0x7f) return false;

    size_t len = 0u;
    if (!append_range(output, output_size, &len, scheme, scheme + scheme_len)) return false;
    p += scheme_len;

    const char *host_start = p;
    while (*p && *p != '/' && *p != '?' && *p != '#') ++p;
    if (p == host_start) return false;
    const char *host_end = p;

    size_t host_len = (size_t)(host_end - host_start);
    bool ipv6 = host_len >= 2u && host_start[0] == '[';
    size_t host_limit = host_len;
    if (!ipv6) {
        const char *colon = NULL;
        for (const char *q = host_start; q < host_end; ++q)
            if (*q == ':') colon = q;
        if (colon) {
            const char *port = colon + 1;
            size_t port_len = (size_t)(host_end - port);
            if ((strcmp(scheme, "http://") == 0 && port_len == 2u &&
                 strncmp(port, "80", 2u) == 0) ||
                (strcmp(scheme, "https://") == 0 && port_len == 3u &&
                 strncmp(port, "443", 3u) == 0))
                host_limit = (size_t)(colon - host_start);
        }
    }

    /* Userinfo keeps its case; the host after the last "@" does not. */
    size_t host_name = 0u;
    for (size_t i = 0u; i < host_len; ++i) {
        if (host_start[i] == ' ' || host_start[i] == '\\') return false;
        if (host_start[i] == '@') host_name = i + 1u;
    }
    /* RFC 9110, section 4.2.1: an empty host is invalid. */
    if (host_name == host_len || host_start[host_name] == ':') return false;
    for (size_t i = 0u; i < host_limit; ++i) {
        unsigned char c = (unsigned char)host_start[i];
        if (i >= host_name) c = (unsigned char)tolower(c);
        if (!append_char(output, output_size, &len, (char)c)) return false;
    }

    /* The path loses dot segments and is never empty. The query is kept as
     * written and the fragment is dropped. */
    const char *path_end = p + strcspn(p, "?#");
    const size_t path_start = len;
    if (!remove_dot_segments(p, path_end, output, output_size, &len)) return false;
    if (len == path_start && !append_char(output, output_size, &len, '/')) return false;
    if (*path_end == '?' &&
        !append_encoded(output, output_size, &len, path_end, path_end + strcspn(path_end, "#")))
        return false;
    return true;
}

/* RFC 3986, section 3.1: ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ) ":" */
static bool has_scheme(const char *reference)
{
    if (!isalpha((unsigned char)reference[0])) return false;
    for (const char *p = reference + 1; *p; ++p) {
        if (*p == ':') return true;
        if (!isalnum((unsigned char)*p) && *p != '+' && *p != '-' && *p != '.') return false;
    }
    return false;
}

bool niyah_url_resolve(const char *base,
                       const char *reference,
                       char *output,
                       size_t output_size)
{
    if (!base || !reference || !output || output_size < 8u) return false;

    /* Only http and https references are crawl targets. */
    if (has_scheme(reference)) return niyah_url_canonicalize(reference, output, output_size);

    char b[6144];
    if (!niyah_url_canonicalize(base, b, sizeof(b))) return false;
    const char *authority = strstr(b, "://") + 3;
    const char *base_path = authority + strcspn(authority, "/");
    const char *base_query = base_path + strcspn(base_path, "?");
    const char *base_end = base_query + strlen(base_query);

    char target[6144];
    size_t len = 0u;
    target[0] = '\0';
    if (reference[0] == '/' && reference[1] == '/') {
        if (!append_range(target, sizeof(target), &len, b, authority - 2) ||
            !append_range(target, sizeof(target), &len, reference, reference + strlen(reference)))
            return false;
        return niyah_url_canonicalize(target, output, output_size);
    }

    /* RFC 3986, section 5.2.2. Dot segments are removed by canonicalization. */
    const char *ref_path_end = reference + strcspn(reference, "?#");
    const char *ref_query_end = ref_path_end + strcspn(ref_path_end, "#");
    if (!append_range(target, sizeof(target), &len, b, base_path)) return false;
    if (ref_path_end == reference) {
        const bool own_query = *ref_path_end == '?';
        if (!append_range(target, sizeof(target), &len, base_path, base_query) ||
            !append_range(target, sizeof(target), &len,
                          own_query ? ref_path_end : base_query,
                          own_query ? ref_query_end : base_end))
            return false;
    } else if (reference[0] == '/') {
        if (!append_range(target, sizeof(target), &len, reference, ref_query_end)) return false;
    } else {
        const char *directory_end = base_query;
        while (directory_end > base_path && directory_end[-1] != '/') --directory_end;
        if (!append_range(target, sizeof(target), &len, base_path, directory_end) ||
            !append_range(target, sizeof(target), &len, reference, ref_query_end))
            return false;
    }
    return niyah_url_canonicalize(target, output, output_size);
}
