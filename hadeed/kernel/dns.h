/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_DNS_H
#define HADEED_KERNEL_DNS_H

/*
 * DNS stub resolver for IPv4 addresses (RFC 1035): one A query at a time to
 * the interface's DNS server, over UDP with retries, or over TCP (RFC 7766)
 * when asked or when a UDP answer comes back truncated. Replies must match
 * the query id, server, port and question name. Driven by dns_tick().
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_stack.h"
#include "tcp.h"

#define DNS_PORT 53U
#define DNS_NAME_MAX 253U         /* RFC 1035 2.3.4, without the final dot */
#define DNS_LABEL_MAX 63U
#define DNS_UDP_MAX 512U          /* RFC 1035 4.2.1 */
#define DNS_TCP_MAX 2048U         /* largest TCP answer this resolver keeps */
#define DNS_TRIES 3U
#define DNS_TIMEOUT_MS 2000U      /* per UDP try */
#define DNS_TCP_TIMEOUT_MS 10000U /* whole TCP exchange */

typedef enum { DNS_IDLE = 0, DNS_PENDING, DNS_DONE, DNS_FAILED } dns_status_t;
typedef enum {
    DNS_FAIL_NONE = 0, DNS_FAIL_NAME, DNS_FAIL_NO_SERVER, DNS_FAIL_TIMEOUT,
    DNS_FAIL_NXDOMAIN, DNS_FAIL_SERVER, DNS_FAIL_NO_ADDRESS, DNS_FAIL_MALFORMED,
    DNS_FAIL_TCP
} dns_failure_t;

typedef struct {
    dns_status_t status;
    dns_failure_t failure;
    bool over_tcp;
    uint16_t id;
    uint16_t local_port;
    uint32_t server;
    uint32_t address;
    uint32_t ttl;
    uint32_t deadline_ms;
    uint32_t now_ms;          /* clock at the last start or tick */
    unsigned tries;
    tcp_stack_t *tcp;
    int tcp_id;
    bool tcp_sent;
    size_t query_len;
    size_t have;
    uint8_t query[DNS_UDP_MAX];
    uint8_t answer[2U + DNS_TCP_MAX];
    char name[DNS_NAME_MAX + 1U];
} dns_query_t;

/* Starts a query; tcp may be NULL, which disables the TCP transport. The query
 * id is the low half of seed and the source port comes from the high half: a
 * forged answer has to guess both, so seed must be hard to predict (RFC 5452). */
bool dns_start(dns_query_t *q, net_iface_t *iface, tcp_stack_t *tcp, const char *name,
               uint32_t seed, bool over_tcp, uint32_t now_ms);
void dns_tick(dns_query_t *q, net_iface_t *iface, uint32_t now_ms);
void dns_cancel(dns_query_t *q, net_iface_t *iface);
const char *dns_failure_text(dns_failure_t failure);

/* Exposed for the host test and the terminal. */
bool dns_parse_ipv4(const char *text, uint32_t *out);
/* The query's length, or 0 when name is not a valid host name. */
size_t dns_encode_query(uint8_t *out, size_t cap, uint16_t id, const char *name);
/* DNS_FAIL_NONE with the first A record; *truncated reports the TC bit. */
dns_failure_t dns_parse_response(const uint8_t *msg, size_t len, uint16_t id, const char *name,
                                 uint32_t *address, uint32_t *ttl, bool *truncated);

#endif
