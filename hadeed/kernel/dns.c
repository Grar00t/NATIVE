/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "dns.h"

#define HEADER_LEN 12U
#define FLAG_QR 0x8000U
#define FLAG_TC 0x0200U
#define FLAG_RD 0x0100U
#define RCODE_MASK 0x000fU
#define RCODE_NXDOMAIN 3U
#define TYPE_A 1U
#define CLASS_IN 1U
#define POINTER 0xc0U
#define MAX_JUMPS 16U             /* compression pointers followed per name */
#define PORT_BASE 0xc000U         /* UDP source ports 49152..65535 */
#define PORT_MASK 0x3fffU

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static bool reached(uint32_t now, uint32_t when) { return (int32_t)(now - when) >= 0; }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

bool dns_parse_ipv4(const char *text, uint32_t *out)
{
    uint32_t value = 0U;
    unsigned parts = 0U;
    if (!text || !out) return false;
    while (parts < 4U) {
        unsigned octet = 0U, digits = 0U;
        while (*text >= '0' && *text <= '9') {
            octet = octet * 10U + (unsigned)(*text++ - '0');
            if (++digits > 3U || octet > 255U) return false;
        }
        if (!digits) return false;
        value = value << 8 | octet;
        if (++parts < 4U && *text++ != '.') return false;
    }
    if (*text) return false;
    *out = value;
    return true;
}

/* Letters, digits and hyphens; labels of 1..63 bytes (RFC 1123 2.1). */
size_t dns_encode_query(uint8_t *out, size_t cap, uint16_t id, const char *name)
{
    size_t n = 0U;
    if (!out || !name) return 0U;
    while (name[n]) if (++n > DNS_NAME_MAX) return 0U;
    if (n && name[n - 1U] == '.') --n;               /* one trailing dot is allowed */
    if (n == 0U || cap < HEADER_LEN + n + 2U + 4U) return 0U;
    for (size_t i = 0; i < HEADER_LEN; ++i) out[i] = 0U;
    wr16(out, id);
    wr16(out + 2, FLAG_RD);
    wr16(out + 4, 1U);
    size_t at = HEADER_LEN, label = 0U;
    for (size_t i = 0; i <= n; ++i) {
        const char c = i < n ? name[i] : '.';
        if (c == '.') {
            if (label == 0U || label > DNS_LABEL_MAX) return 0U;
            if (name[i - label] == '-' || name[i - 1U] == '-') return 0U;
            out[at] = (uint8_t)label;
            for (size_t k = 0; k < label; ++k) out[at + 1U + k] = (uint8_t)name[i - label + k];
            at += 1U + label;
            label = 0U;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'))
            return 0U;
        ++label;
    }
    out[at++] = 0U;
    wr16(out + at, TYPE_A);
    wr16(out + at + 2U, CLASS_IN);
    return at + 4U;
}

/* Follows a name at *at; on success *at is past it and, if want is not NULL,
 * the name equals want (case-insensitive, no trailing dot). */
static bool walk_name(const uint8_t *msg, size_t len, size_t *at, const char *want)
{
    size_t pos = *at, end = 0U, w = 0U;
    unsigned jumps = 0U;
    bool jumped = false;
    for (;;) {
        if (pos >= len) return false;
        const uint8_t b = msg[pos];
        if ((b & POINTER) == POINTER) {
            if (pos + 1U >= len || ++jumps > MAX_JUMPS) return false;
            if (!jumped) end = pos + 2U;
            jumped = true;
            pos = (size_t)(b & ~POINTER) << 8 | msg[pos + 1U];
            continue;
        }
        if (b & POINTER) return false;                /* reserved label types */
        if (b == 0U) {
            if (!jumped) end = pos + 1U;
            break;
        }
        if (pos + 1U + b > len) return false;
        if (want) {
            if (w && want[w++] != '.') return false;
            for (unsigned k = 0; k < b; ++k)
                if (!want[w] || lower(want[w++]) != lower((char)msg[pos + 1U + k])) return false;
        }
        pos += 1U + b;
    }
    if (want && want[w] && !(want[w] == '.' && want[w + 1U] == '\0')) return false;
    *at = end;
    return true;
}

dns_failure_t dns_parse_response(const uint8_t *msg, size_t len, uint16_t id, const char *name,
                                 uint32_t *address, uint32_t *ttl, bool *truncated)
{
    if (!msg || !address || !ttl || !truncated || len < HEADER_LEN) return DNS_FAIL_MALFORMED;
    const uint16_t flags = rd16(msg + 2);
    *truncated = (flags & FLAG_TC) != 0U;
    if (rd16(msg) != id || !(flags & FLAG_QR) || rd16(msg + 4) != 1U) return DNS_FAIL_MALFORMED;
    size_t at = HEADER_LEN;
    if (!walk_name(msg, len, &at, name) || at + 4U > len || rd16(msg + at) != TYPE_A ||
        rd16(msg + at + 2U) != CLASS_IN)
        return DNS_FAIL_MALFORMED;
    at += 4U;
    if ((flags & RCODE_MASK) == RCODE_NXDOMAIN) return DNS_FAIL_NXDOMAIN;
    if (flags & RCODE_MASK) return DNS_FAIL_SERVER;
    if (*truncated) return DNS_FAIL_NONE;             /* caller retries over TCP */
    const unsigned answers = rd16(msg + 6);
    for (unsigned i = 0; i < answers; ++i) {
        if (!walk_name(msg, len, &at, NULL) || at + 10U > len) return DNS_FAIL_MALFORMED;
        const uint16_t type = rd16(msg + at), klass = rd16(msg + at + 2U);
        const uint32_t record_ttl = rd32(msg + at + 4U);
        const size_t rdlen = rd16(msg + at + 8U);
        at += 10U;
        if (rdlen > len - at) return DNS_FAIL_MALFORMED;
        if (type == TYPE_A && klass == CLASS_IN && rdlen == 4U) {
            *address = rd32(msg + at);
            *ttl = record_ttl;
            return DNS_FAIL_NONE;
        }
        at += rdlen;                                  /* CNAME and others */
    }
    return DNS_FAIL_NO_ADDRESS;
}

static void fail(dns_query_t *q, net_iface_t *iface, dns_failure_t why)
{
    dns_cancel(q, iface);
    q->status = DNS_FAILED;
    q->failure = why;
}

static void accept_answer(dns_query_t *q, net_iface_t *iface, const uint8_t *msg, size_t len,
                          uint32_t now_ms);

static void start_tcp(dns_query_t *q, net_iface_t *iface, uint32_t now_ms)
{
    (void)net_udp_unbind(iface, q->local_port);
    q->local_port = 0U;
    if (!q->tcp) { fail(q, iface, DNS_FAIL_TCP); return; }
    q->over_tcp = true;
    q->have = 0U;
    q->tcp_sent = false;
    q->tcp_id = tcp_open(q->tcp, q->server, DNS_PORT, now_ms);
    if (q->tcp_id < 0) { fail(q, iface, DNS_FAIL_TCP); return; }
    q->deadline_ms = now_ms + DNS_TCP_TIMEOUT_MS;
}

static void udp_receive(void *ctx, net_iface_t *iface, uint32_t src_ip, uint16_t src_port,
                        uint16_t dst_port, const uint8_t *payload, size_t len)
{
    dns_query_t *q = (dns_query_t *)ctx;
    (void)dst_port;
    if (q->status != DNS_PENDING || q->over_tcp || src_ip != q->server || src_port != DNS_PORT)
        return;
    accept_answer(q, iface, payload, len, q->now_ms);
}

static void accept_answer(dns_query_t *q, net_iface_t *iface, const uint8_t *msg, size_t len,
                          uint32_t now_ms)
{
    bool truncated = false;
    uint32_t address = 0U, ttl = 0U;
    const dns_failure_t why =
        dns_parse_response(msg, len, q->id, q->name, &address, &ttl, &truncated);
    if (why == DNS_FAIL_MALFORMED) return;            /* not ours, or garbage: keep waiting */
    if (why == DNS_FAIL_NONE && truncated) {
        if (q->over_tcp) { fail(q, iface, DNS_FAIL_MALFORMED); return; }
        start_tcp(q, iface, now_ms);
        return;
    }
    if (why != DNS_FAIL_NONE) { fail(q, iface, why); return; }
    dns_cancel(q, iface);
    q->address = address;
    q->ttl = ttl;
    q->status = DNS_DONE;
}

static void send_udp(dns_query_t *q, net_iface_t *iface, uint32_t now_ms)
{
    (void)net_udp_send(iface, q->server, q->local_port, DNS_PORT, q->query, q->query_len);
    ++q->tries;
    q->deadline_ms = now_ms + DNS_TIMEOUT_MS;
}

bool dns_start(dns_query_t *q, net_iface_t *iface, tcp_stack_t *tcp, const char *name,
               uint32_t seed, bool over_tcp, uint32_t now_ms)
{
    const uint16_t id = (uint16_t)seed;
    if (!q || !iface || !name) return false;
    dns_cancel(q, iface);
    *q = (dns_query_t){0};
    q->tcp = tcp;
    q->tcp_id = -1;
    q->id = id;
    q->now_ms = now_ms;
    q->status = DNS_PENDING;
    size_t n = 0U;
    while (n < DNS_NAME_MAX && name[n]) { q->name[n] = name[n]; ++n; }
    q->name[n] = '\0';
    q->query_len = dns_encode_query(q->query, sizeof q->query, id, name);
    if (!q->query_len || name[n]) { fail(q, iface, DNS_FAIL_NAME); return false; }
    q->server = iface->dns_server;
    if (!q->server || !iface->ip) { fail(q, iface, DNS_FAIL_NO_SERVER); return false; }
    if (over_tcp) { start_tcp(q, iface, now_ms); return q->status == DNS_PENDING; }
    q->local_port = (uint16_t)(PORT_BASE | ((seed >> 16) & PORT_MASK));
    if (!net_udp_bind(iface, q->local_port, udp_receive, q)) { fail(q, iface, DNS_FAIL_NAME); return false; }
    send_udp(q, iface, now_ms);
    return true;
}

static void tcp_progress(dns_query_t *q, net_iface_t *iface, uint32_t now_ms)
{
    const tcp_state_t s = tcp_state(q->tcp, q->tcp_id);
    if (s == TCP_CLOSED) { fail(q, iface, DNS_FAIL_TCP); return; }
    if (!q->tcp_sent && (s == TCP_ESTABLISHED || s == TCP_CLOSE_WAIT)) {
        uint8_t framed[2U + DNS_UDP_MAX];
        wr16(framed, (uint16_t)q->query_len);
        for (size_t i = 0; i < q->query_len; ++i) framed[2U + i] = q->query[i];
        if (tcp_write(q->tcp, q->tcp_id, framed, 2U + q->query_len) == 2U + q->query_len)
            q->tcp_sent = true;
    }
    if (q->have < sizeof q->answer)
        q->have += tcp_read(q->tcp, q->tcp_id, q->answer + q->have, sizeof q->answer - q->have);
    if (q->have >= 2U) {
        const size_t want = rd16(q->answer);
        if (want > DNS_TCP_MAX) { fail(q, iface, DNS_FAIL_MALFORMED); return; }
        if (q->have >= 2U + want) {
            accept_answer(q, iface, q->answer + 2U, want, now_ms);
            if (q->status == DNS_PENDING) fail(q, iface, DNS_FAIL_MALFORMED);
            return;
        }
    }
    if (tcp_at_eof(q->tcp, q->tcp_id)) fail(q, iface, DNS_FAIL_MALFORMED);
}

void dns_tick(dns_query_t *q, net_iface_t *iface, uint32_t now_ms)
{
    if (!q || !iface || q->status != DNS_PENDING) return;
    q->now_ms = now_ms;
    if (q->over_tcp) {
        tcp_progress(q, iface, now_ms);
        if (q->status == DNS_PENDING && reached(now_ms, q->deadline_ms))
            fail(q, iface, DNS_FAIL_TIMEOUT);
        return;
    }
    if (!reached(now_ms, q->deadline_ms)) return;
    if (q->tries >= DNS_TRIES) { fail(q, iface, DNS_FAIL_TIMEOUT); return; }
    send_udp(q, iface, now_ms);
}

void dns_cancel(dns_query_t *q, net_iface_t *iface)
{
    if (!q || !iface) return;
    if (q->local_port) (void)net_udp_unbind(iface, q->local_port);
    q->local_port = 0U;
    if (q->tcp && q->tcp_id >= 0) {
        if (tcp_state(q->tcp, q->tcp_id) != TCP_CLOSED) tcp_close(q->tcp, q->tcp_id);
        tcp_release(q->tcp, q->tcp_id);
    }
    q->tcp_id = -1;
}

const char *dns_failure_text(dns_failure_t failure)
{
    switch (failure) {
    case DNS_FAIL_NONE: return "ok";
    case DNS_FAIL_NAME: return "not a valid host name";
    case DNS_FAIL_NO_SERVER: return "no address or DNS server (run dhcp)";
    case DNS_FAIL_TIMEOUT: return "no answer from the DNS server";
    case DNS_FAIL_NXDOMAIN: return "no such name";
    case DNS_FAIL_SERVER: return "the DNS server refused or failed";
    case DNS_FAIL_NO_ADDRESS: return "the name has no IPv4 address";
    case DNS_FAIL_MALFORMED: return "malformed answer";
    case DNS_FAIL_TCP: return "TCP connection to the DNS server failed";
    default: return "unknown error";
    }
}
