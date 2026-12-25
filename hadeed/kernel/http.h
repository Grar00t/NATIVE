/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_HTTP_H
#define HADEED_KERNEL_HTTP_H

/*
 * HTTP/1.0 GET client over tcp.c (RFC 9110, message syntax from RFC 9112).
 * Requests carry Host and Connection: close; as a 1.0 client it never sees
 * chunked bodies. The body ends at Content-Length or when the server closes.
 * Plain HTTP only: there is no TLS. The response parser is separate so it can
 * be fed in pieces of any size.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tcp.h"

#define HTTP_PORT 80U
#define HTTP_HOST_MAX 253U
#define HTTP_PATH_MAX 512U
#define HTTP_LINE_MAX 512U          /* longer header lines are skipped */
#define HTTP_HEADERS_MAX 16384U     /* whole header section */
#define HTTP_TIMEOUT_MS 20000U

typedef struct {
    int status;                     /* 0 until the status line is parsed */
    char reason[64];
    unsigned header_count;
    bool headers_done;
    bool have_length;
    bool malformed;
    bool coded;                     /* a Transfer-Encoding this client cannot undo */
    bool body_truncated;            /* body longer than the caller's buffer */
    size_t content_length;
    size_t header_bytes;
    size_t body_seen;
    size_t body_len;
    size_t body_cap;
    uint8_t *body;
    size_t line_len;
    bool line_overflow;
    char line[HTTP_LINE_MAX];
} http_response_t;

void http_response_init(http_response_t *r, uint8_t *body, size_t cap);
/* False once the response is malformed, or coded. */
bool http_response_feed(http_response_t *r, const uint8_t *data, size_t len);
/* Whether the whole response has arrived; eof is the server's close. */
bool http_response_complete(const http_response_t *r, bool eof);

typedef enum { HTTP_IDLE = 0, HTTP_CONNECTING, HTTP_EXCHANGING, HTTP_DONE, HTTP_FAILED } http_state_t;
typedef enum {
    HTTP_FAIL_NONE = 0, HTTP_FAIL_ARGUMENT, HTTP_FAIL_CONNECT, HTTP_FAIL_RESET,
    HTTP_FAIL_TIMEOUT, HTTP_FAIL_MALFORMED, HTTP_FAIL_CODED
} http_failure_t;

typedef struct {
    http_state_t state;
    http_failure_t failure;
    tcp_stack_t *tcp;
    int id;
    uint32_t deadline_ms;
    size_t request_len;
    size_t request_sent;
    http_response_t response;
    char request[HTTP_PATH_MAX + HTTP_HOST_MAX + 128U];
} http_get_t;

bool http_get_start(http_get_t *g, tcp_stack_t *tcp, uint32_t ip, uint16_t port,
                    const char *host, const char *path, uint8_t *body, size_t cap,
                    uint32_t now_ms);
void http_get_tick(http_get_t *g, uint32_t now_ms);
void http_get_cancel(http_get_t *g);
const char *http_failure_text(http_failure_t failure);

#endif
