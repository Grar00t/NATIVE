/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "http.h"

#define DECIMAL_BASE 10U

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
static bool reached(uint32_t now, uint32_t when) { return (int32_t)(now - when) >= 0; }

void http_response_init(http_response_t *r, uint8_t *body, size_t cap)
{
    if (!r) return;
    *r = (http_response_t){0};
    r->body = body;
    r->body_cap = body ? cap : 0U;
}

/* "HTTP/1.x DDD reason" (RFC 9112 4). */
static bool status_line(http_response_t *r)
{
    const char *l = r->line;
    if (r->line_overflow || r->line_len < 12U || l[0] != 'H' || l[1] != 'T' || l[2] != 'T' ||
        l[3] != 'P' || l[4] != '/' || l[5] != '1' || l[6] != '.' || l[7] < '0' || l[7] > '9' ||
        l[8] != ' ')
        return false;
    int code = 0;
    for (unsigned i = 9; i < 12U; ++i) {
        if (l[i] < '0' || l[i] > '9') return false;
        code = code * 10 + (l[i] - '0');
    }
    if (code < 100 || (r->line_len > 12U && l[12] != ' ')) return false;
    size_t n = 0U;
    for (size_t i = 13U; i < r->line_len && n + 1U < sizeof r->reason; ++i) r->reason[n++] = l[i];
    r->reason[n] = '\0';
    r->status = code;
    return true;
}

/* Where the value of the header called name starts, or 0 for another header. */
static size_t header_value(const http_response_t *r, const char *name)
{
    size_t i = 0U;
    for (; name[i]; ++i)
        if (i >= r->line_len || lower(r->line[i]) != name[i]) return 0U;
    while (i < r->line_len && (r->line[i] == ' ' || r->line[i] == '\t')) ++i;
    if (i >= r->line_len || r->line[i++] != ':') return 0U;
    while (i < r->line_len && (r->line[i] == ' ' || r->line[i] == '\t')) ++i;
    return i;
}

static bool header_line(http_response_t *r)
{
    ++r->header_count;
    if (r->line_overflow) return true;                /* long header: ignored */
    size_t i = header_value(r, "transfer-encoding");
    if (i) {
        static const char identity[] = "identity";
        size_t n = 0U;
        while (n < sizeof identity - 1U && i + n < r->line_len && lower(r->line[i + n]) == identity[n]) ++n;
        r->coded = n != sizeof identity - 1U || i + n != r->line_len;
        return !r->coded;
    }
    if (!(i = header_value(r, "content-length"))) return true;
    size_t value = 0U, digits = 0U;
    for (; i < r->line_len && r->line[i] >= '0' && r->line[i] <= '9'; ++i, ++digits) {
        const size_t d = (size_t)(r->line[i] - '0');
        if (value > ((size_t)-1 - d) / DECIMAL_BASE) return false;
        value = value * DECIMAL_BASE + d;
    }
    while (i < r->line_len && (r->line[i] == ' ' || r->line[i] == '\t')) ++i;
    if (!digits || i != r->line_len) return false;
    if (r->have_length && r->content_length != value) return false;  /* RFC 9112 6.3 */
    r->have_length = true;
    r->content_length = value;
    return true;
}

static void take_body(http_response_t *r, const uint8_t *data, size_t len)
{
    if (r->have_length && len > r->content_length - r->body_seen)
        len = r->content_length - r->body_seen;        /* ignore bytes past the body */
    r->body_seen += len;
    const size_t room = r->body_cap - r->body_len;
    const size_t keep = len < room ? len : room;
    for (size_t i = 0; i < keep; ++i) r->body[r->body_len + i] = data[i];
    r->body_len += keep;
    if (keep < len) r->body_truncated = true;
}

bool http_response_feed(http_response_t *r, const uint8_t *data, size_t len)
{
    if (!r || r->malformed) return false;
    size_t i = 0U;
    while (i < len && !r->headers_done) {
        const char c = (char)data[i++];
        if (++r->header_bytes > HTTP_HEADERS_MAX) { r->malformed = true; return false; }
        if (c == '\r') continue;                       /* CRLF; a bare LF is tolerated */
        if (c != '\n') {
            if (r->line_len < sizeof r->line) r->line[r->line_len++] = c;
            else r->line_overflow = true;
            continue;
        }
        bool ok;
        if (r->status == 0) ok = status_line(r);
        else if (r->line_len == 0U && !r->line_overflow) {
            ok = true;
            if (r->status / 100 != 1 || r->status == 101) r->headers_done = true;
            else {                                     /* interim: the answer follows (RFC 9110 15.2) */
                r->status = 0;
                r->header_count = 0U;
                r->have_length = false;
                r->content_length = 0U;
            }
        }
        else ok = header_line(r);
        r->line_len = 0U;
        r->line_overflow = false;
        if (!ok) { r->malformed = true; return false; }
    }
    if (r->headers_done && i < len) take_body(r, data + i, len - i);
    return true;
}

bool http_response_complete(const http_response_t *r, bool eof)
{
    if (!r || r->malformed || !r->headers_done) return false;
    if (r->have_length) return r->body_seen == r->content_length;
    return eof;
}

static size_t put(char *out, size_t at, size_t cap, const char *s)
{
    while (*s && at + 1U < cap) out[at++] = *s++;
    out[at] = '\0';
    return at;
}

static bool valid_host(const char *h)
{
    size_t n = 0U;
    for (; h[n]; ++n) {
        const char c = h[n];
        if (n >= HTTP_HOST_MAX || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                    (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return false;
    }
    return n > 0U;
}

/* An origin-form target: "/" then visible ASCII, no spaces (RFC 9112 3.2.1). */
static bool valid_path(const char *p)
{
    size_t n = 0U;
    if (p[0] != '/') return false;
    for (; p[n]; ++n)
        if (n >= HTTP_PATH_MAX || p[n] <= ' ' || p[n] > '~') return false;
    return true;
}

bool http_get_start(http_get_t *g, tcp_stack_t *tcp, uint32_t ip, uint16_t port,
                    const char *host, const char *path, uint8_t *body, size_t cap,
                    uint32_t now_ms)
{
    if (!g) return false;
    *g = (http_get_t){0};
    g->id = -1;
    g->tcp = tcp;
    if (!tcp || !host || !path || !valid_host(host) || !valid_path(path) || port == 0U) {
        g->state = HTTP_FAILED;
        g->failure = HTTP_FAIL_ARGUMENT;
        return false;
    }
    char digits[6];
    unsigned n = 0U;
    for (unsigned v = port; v; v /= 10U) digits[n++] = (char)('0' + v % 10U);
    char port_text[7] = {':'};
    for (unsigned k = 0; k < n; ++k) port_text[1U + k] = digits[n - 1U - k];
    size_t at = 0U;
    const size_t cap_req = sizeof g->request;
    at = put(g->request, at, cap_req, "GET ");
    at = put(g->request, at, cap_req, path);
    at = put(g->request, at, cap_req, " HTTP/1.0\r\nHost: ");
    at = put(g->request, at, cap_req, host);
    if (port != HTTP_PORT) at = put(g->request, at, cap_req, port_text);
    at = put(g->request, at, cap_req,
             "\r\nUser-Agent: Hadeed/1\r\nAccept: */*\r\nConnection: close\r\n\r\n");
    g->request_len = at;
    http_response_init(&g->response, body, cap);
    g->id = tcp_open(tcp, ip, port, now_ms);
    if (g->id < 0) {
        g->state = HTTP_FAILED;
        g->failure = HTTP_FAIL_CONNECT;
        return false;
    }
    g->state = HTTP_CONNECTING;
    g->deadline_ms = now_ms + HTTP_TIMEOUT_MS;
    return true;
}

static void end(http_get_t *g, http_state_t state, http_failure_t failure)
{
    if (g->id >= 0) {
        if (state == HTTP_DONE) tcp_close(g->tcp, g->id);
        else if (tcp_state(g->tcp, g->id) != TCP_CLOSED) tcp_abort(g->tcp, g->id);
        tcp_release(g->tcp, g->id);
        g->id = -1;
    }
    g->state = state;
    g->failure = failure;
}

void http_get_tick(http_get_t *g, uint32_t now_ms)
{
    if (!g || (g->state != HTTP_CONNECTING && g->state != HTTP_EXCHANGING)) return;
    const tcp_state_t s = tcp_state(g->tcp, g->id);
    if (g->state == HTTP_CONNECTING) {
        if (s == TCP_CLOSED) {
            end(g, HTTP_FAILED, tcp_error(g->tcp, g->id) == TCP_ERR_TIMEOUT ? HTTP_FAIL_TIMEOUT
                                                                            : HTTP_FAIL_CONNECT);
            return;
        }
        if (s == TCP_ESTABLISHED || s == TCP_CLOSE_WAIT) g->state = HTTP_EXCHANGING;
    }
    if (g->state == HTTP_EXCHANGING) {
        if (g->request_sent < g->request_len)
            g->request_sent += tcp_write(g->tcp, g->id, (const uint8_t *)g->request + g->request_sent,
                                         g->request_len - g->request_sent);
        uint8_t chunk[512];
        size_t n;
        while ((n = tcp_read(g->tcp, g->id, chunk, sizeof chunk)) > 0U)
            if (!http_response_feed(&g->response, chunk, n)) {
                end(g, HTTP_FAILED, g->response.coded ? HTTP_FAIL_CODED : HTTP_FAIL_MALFORMED);
                return;
            }
        const bool eof = tcp_at_eof(g->tcp, g->id);
        if (http_response_complete(&g->response, eof)) {
            end(g, HTTP_DONE, HTTP_FAIL_NONE);
            return;
        }
        if (eof) { end(g, HTTP_FAILED, HTTP_FAIL_MALFORMED); return; }  /* closed early */
        if (s == TCP_CLOSED) {
            end(g, HTTP_FAILED, tcp_error(g->tcp, g->id) == TCP_ERR_TIMEOUT ? HTTP_FAIL_TIMEOUT
                                                                            : HTTP_FAIL_RESET);
            return;
        }
    }
    if (reached(now_ms, g->deadline_ms)) end(g, HTTP_FAILED, HTTP_FAIL_TIMEOUT);
}

void http_get_cancel(http_get_t *g)
{
    if (g && (g->state == HTTP_CONNECTING || g->state == HTTP_EXCHANGING))
        end(g, HTTP_FAILED, HTTP_FAIL_TIMEOUT);
}

const char *http_failure_text(http_failure_t failure)
{
    switch (failure) {
    case HTTP_FAIL_NONE: return "ok";
    case HTTP_FAIL_ARGUMENT: return "bad host, port or path";
    case HTTP_FAIL_CONNECT: return "connection refused or no route";
    case HTTP_FAIL_RESET: return "connection reset";
    case HTTP_FAIL_TIMEOUT: return "timed out";
    case HTTP_FAIL_MALFORMED: return "malformed or incomplete response";
    case HTTP_FAIL_CODED: return "the server sent a chunked or packed body, which is not supported";
    default: return "unknown error";
    }
}
