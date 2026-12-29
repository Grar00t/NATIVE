/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Host test of the desktop network stack: DHCP, DNS (UDP and TCP), TCP and
 * HTTP. Two interfaces are joined by simulated wires that can drop frames;
 * one runs the client code, the other plays DHCP, DNS and HTTP server with
 * the same stack. Time is simulated, so long timeouts cost nothing. */
#include "dhcp.h"
#include "dns.h"
#include "http.h"
#include "net_stack.h"
#include "tcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

#define CLIENT_IP NET_IPV4(10, 0, 2, 15)
#define SERVER_IP NET_IPV4(10, 0, 2, 2)
#define DNS_IP NET_IPV4(10, 0, 2, 2)
#define MASK NET_IPV4(255, 255, 255, 0)
#define WIRE_FRAMES 256U
#define STEP_MS 10U

struct wire {
    uint8_t frame[WIRE_FRAMES][NET_FRAME_MAX];
    size_t len[WIRE_FRAMES];
    unsigned head, count;
    unsigned drop_every;      /* drop every Nth frame; 0 keeps all */
    unsigned drop_all;
    unsigned sent;
};

static struct wire to_server, to_client;
static net_iface_t client, server;
static tcp_stack_t client_tcp, server_tcp;
static uint32_t now;
static unsigned random_state = 12345U;

static unsigned draw(unsigned n)
{
    random_state = random_state * 1103515245U + 12345U;
    return (random_state >> 8) % n;
}

static int wire_send(void *ctx, const uint8_t *frame, size_t len)
{
    struct wire *w = ctx;
    ++w->sent;
    if (w->drop_all || (w->drop_every && w->sent % w->drop_every == 0U)) return 0;
    if (w->count == WIRE_FRAMES) return -1;
    const unsigned at = (w->head + w->count) % WIRE_FRAMES;
    memcpy(w->frame[at], frame, len);
    w->len[at] = len;
    ++w->count;
    return 0;
}

static void pump(void)
{
    net_set_time(&client, now);
    net_set_time(&server, now);
    for (unsigned rounds = 0; rounds < 10000U && (to_server.count || to_client.count); ++rounds) {
        struct wire *w = to_server.count ? &to_server : &to_client;
        net_iface_t *dst = w == &to_server ? &server : &client;
        static uint8_t frame[NET_FRAME_MAX];
        const size_t len = w->len[w->head];
        memcpy(frame, w->frame[w->head], len);
        w->head = (w->head + 1U) % WIRE_FRAMES;
        --w->count;
        (void)net_input(dst, frame, len);
    }
}

static void setup(uint32_t client_ip)
{
    static const uint8_t cmac[NET_MAC_LEN] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
    static const uint8_t smac[NET_MAC_LEN] = {0x52, 0x55, 10, 0, 2, 2};
    memset(&to_server, 0, sizeof to_server);
    memset(&to_client, 0, sizeof to_client);
    CHECK(net_iface_init(&client, cmac, client_ip, client_ip ? MASK : 0U, client_ip ? SERVER_IP : 0U,
                         wire_send, &to_server));
    CHECK(net_iface_init(&server, smac, SERVER_IP, MASK, 0U, wire_send, &to_client));
    client.dns_server = client_ip ? DNS_IP : 0U;
    tcp_init(&client_tcp, &client, 1000U);
    tcp_init(&server_tcp, &server, 7777777U);
    now = 0U;
}

/* ------------------------------------------------------------------ DHCP */

static struct {
    int silent;
    int nak_next_request;
    unsigned discovers, requests, releases, renewals;
    uint32_t lease_s;
} dhcpd;

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void dhcpd_receive(void *ctx, net_iface_t *iface, uint32_t src, uint16_t sport, uint16_t dport,
                          const uint8_t *m, size_t len)
{
    (void)ctx; (void)dport;
    CHECK(sport == DHCP_CLIENT_PORT && len >= 240U && m[0] == 1U);
    uint8_t type = 0;
    for (size_t at = 240U; at + 1U < len && m[at] != 255U;) {
        if (m[at] == 0U) { ++at; continue; }
        if (m[at] == 53U) type = m[at + 2];
        at += 2U + m[at + 1];
    }
    const bool renewing = rd32(m + 12) != 0U;
    if (type == DHCP_DISCOVER) ++dhcpd.discovers;
    if (type == DHCP_REQUEST) { ++dhcpd.requests; if (renewing) { ++dhcpd.renewals; CHECK(src == CLIENT_IP); } }
    if (type == DHCP_RELEASE) { ++dhcpd.releases; return; }
    if (dhcpd.silent) return;
    uint8_t r[300] = {0};
    r[0] = 2; r[1] = 1; r[2] = 6;
    memcpy(r + 4, m + 4, 4);                  /* xid */
    wr32(r + 16, CLIENT_IP);
    memcpy(r + 28, m + 28, 6);                /* chaddr */
    wr32(r + 236, 0x63825363U);
    size_t at = 240U;
    uint8_t reply = type == DHCP_DISCOVER ? DHCP_OFFER : DHCP_ACK;
    if (type == DHCP_REQUEST && dhcpd.nak_next_request) { reply = DHCP_NAK; dhcpd.nak_next_request = 0; }
    r[at++] = 53; r[at++] = 1; r[at++] = reply;
    r[at++] = 54; r[at++] = 4; wr32(r + at, SERVER_IP); at += 4;
    r[at++] = 1; r[at++] = 4; wr32(r + at, MASK); at += 4;
    r[at++] = 3; r[at++] = 4; wr32(r + at, SERVER_IP); at += 4;
    r[at++] = 6; r[at++] = 4; wr32(r + at, DNS_IP); at += 4;
    r[at++] = 51; r[at++] = 4; wr32(r + at, dhcpd.lease_s); at += 4;
    r[at++] = 255;
    CHECK(net_udp_send(iface, renewing ? CLIENT_IP : NET_IPV4_BROADCAST, DHCP_SERVER_PORT,
                       DHCP_CLIENT_PORT, r, sizeof r) == NET_OK);
}

static void run_dhcp(dhcp_client_t *c, uint32_t ms)
{
    for (uint32_t end = now + ms; (int32_t)(now - end) < 0; now += STEP_MS) {
        dhcp_tick(c, &client, now);
        pump();
    }
}

static void dhcp_test(void)
{
    static dhcp_client_t c;
    /* Bound on the first exchange; the lease sets every field. */
    setup(0U);
    memset(&dhcpd, 0, sizeof dhcpd);
    dhcpd.lease_s = 20U;
    CHECK(net_udp_bind(&server, DHCP_SERVER_PORT, dhcpd_receive, NULL));
    CHECK(dhcp_start(&c, &client, 0x11223344U, now));
    run_dhcp(&c, 100U);
    CHECK(c.state == DHCP_BOUND && client.ip == CLIENT_IP && client.netmask == MASK &&
          client.gateway == SERVER_IP && client.dns_server == DNS_IP);
    CHECK(dhcpd.discovers == 1U && dhcpd.requests == 1U);
    /* Renews at T1 (10 s) by unicast; then the server goes quiet and the
     * lease ends at 20 s: the address is dropped and discovery restarts. */
    run_dhcp(&c, 10500U);
    CHECK(dhcpd.renewals == 1U && c.state == DHCP_BOUND);
    dhcpd.silent = 1;
    run_dhcp(&c, 21000U);
    CHECK(dhcpd.renewals >= 2U && client.ip == 0U && c.state != DHCP_BOUND);
    dhcpd.silent = 0;
    run_dhcp(&c, 20000U);
    CHECK(c.state == DHCP_BOUND && client.ip == CLIENT_IP);
    dhcp_stop(&c, &client);
    pump();
    CHECK(dhcpd.releases == 1U && client.ip == 0U && c.state == DHCP_IDLE);

    /* A lease too long for the millisecond clock is held, not dropped; one
     * without end (0xffffffff) is never renewed. */
    static const uint32_t leases[] = {0xffffffffU, 0xfffffffeU, 4294968U, 2147484U};
    for (unsigned i = 0; i < sizeof leases / sizeof leases[0]; ++i) {
        setup(0U);
        memset(&dhcpd, 0, sizeof dhcpd);
        dhcpd.lease_s = leases[i];
        CHECK(net_udp_bind(&server, DHCP_SERVER_PORT, dhcpd_receive, NULL));
        CHECK(dhcp_start(&c, &client, 7U, now));
        run_dhcp(&c, 60000U);
        CHECK(c.state == DHCP_BOUND && client.ip == CLIENT_IP && c.lease_s == leases[i] &&
              dhcpd.discovers == 1U && dhcpd.requests == 1U && dhcpd.renewals == 0U);
    }

    /* A lost DISCOVER is sent again after 1 s; a NAK restarts discovery. */
    setup(0U);
    memset(&dhcpd, 0, sizeof dhcpd);
    dhcpd.lease_s = 3600U;
    dhcpd.nak_next_request = 1;
    CHECK(net_udp_bind(&server, DHCP_SERVER_PORT, dhcpd_receive, NULL));
    to_server.drop_every = 1U;               /* drops the first frame only */
    CHECK(dhcp_start(&c, &client, 0x55667788U, now));
    to_server.drop_every = 0U;
    run_dhcp(&c, 1200U);
    CHECK(c.state == DHCP_BOUND && c.nak_seen && dhcpd.discovers == 2U);  /* the first never arrived */

    /* No server: four DISCOVERs (1+2+4+8 s), then failure. */
    setup(0U);
    memset(&dhcpd, 0, sizeof dhcpd);
    dhcpd.silent = 1;
    CHECK(net_udp_bind(&server, DHCP_SERVER_PORT, dhcpd_receive, NULL));
    CHECK(dhcp_start(&c, &client, 1U, now));
    run_dhcp(&c, 16000U);
    CHECK(c.state == DHCP_FAILED && dhcpd.discovers == DHCP_RETRIES && client.ip == 0U);

    /* The parser never reads past a damaged message. */
    uint8_t good[300] = {0}, bad[300];
    good[0] = 2; good[1] = 1; good[2] = 6; wr32(good + 236, 0x63825363U);
    good[240] = 53; good[241] = 1; good[242] = DHCP_ACK; good[243] = 255;
    dhcp_message_t m;
    CHECK(dhcp_parse(good, sizeof good, &m) == 0 && m.type == DHCP_ACK);
    for (unsigned round = 0; round < 50000U; ++round) {
        memcpy(bad, good, sizeof bad);
        for (unsigned k = 0; k < 6U; ++k) bad[236U + draw(64U)] = (uint8_t)draw(256U);
        (void)dhcp_parse(bad, 236U + draw(64U), &m);
    }
}

/* ------------------------------------------------------------------- DNS */

enum dns_mode { ANSWER_A, ANSWER_CNAME, ANSWER_NXDOMAIN, ANSWER_TRUNCATED, ANSWER_SILENT, ANSWER_WRONG_ID,
                ANSWER_ALWAYS_TRUNCATED };
static enum dns_mode dns_mode;
static unsigned dns_udp_queries;

/* Builds the server's answer to query q into out; returns its length. */
static size_t dns_answer(const uint8_t *q, size_t qlen, uint8_t *out, int over_tcp)
{
    memcpy(out, q, qlen);
    out[2] = 0x81; out[3] = 0x80;            /* QR RD RA */
    out[6] = 0; out[7] = 0;
    size_t at = qlen;
    if (dns_mode == ANSWER_WRONG_ID) out[1] ^= 0xffU;
    if (dns_mode == ANSWER_NXDOMAIN) { out[3] = 0x83; return at; }
    if ((dns_mode == ANSWER_TRUNCATED && !over_tcp) || dns_mode == ANSWER_ALWAYS_TRUNCATED) { out[2] |= 0x02; return at; }
    if (dns_mode == ANSWER_CNAME) {
        static const uint8_t cname[] = {0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 6, 3, 'w', 'w', 'w', 0xc0, 12};
        memcpy(out + at, cname, sizeof cname);
        at += sizeof cname;
        const uint8_t a[] = {0xc0, (uint8_t)(qlen + 12U), 0, 1, 0, 1, 0, 0, 1, 0, 0, 4, 93, 184, 1, 7};
        memcpy(out + at, a, sizeof a);
        at += sizeof a;
        out[7] = 2;
        return at;
    }
    static const uint8_t a[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 10, 0, 2, 80};
    memcpy(out + at, a, sizeof a);
    out[7] = 1;
    return at + sizeof a;
}

static void dnsd_udp(void *ctx, net_iface_t *iface, uint32_t src, uint16_t sport, uint16_t dport,
                     const uint8_t *q, size_t len)
{
    (void)ctx; (void)dport;
    ++dns_udp_queries;
    if (dns_mode == ANSWER_SILENT) return;
    uint8_t out[DNS_UDP_MAX];
    const size_t n = dns_answer(q, len, out, 0);
    if (dns_mode == ANSWER_WRONG_ID) {
        CHECK(net_udp_send(iface, src, DNS_PORT, sport, out, n) == NET_OK);  /* ignored */
        out[1] ^= 0xffU;                                                      /* then the real one */
    }
    CHECK(net_udp_send(iface, src, DNS_PORT, sport, out, n) == NET_OK);
}

static int dnsd_tcp_id = -1;
static uint8_t dnsd_buf[2048];
static size_t dnsd_have;

static void dnsd_tcp_serve(void)
{
    if (dnsd_tcp_id < 0) return;
    dnsd_have += tcp_read(&server_tcp, dnsd_tcp_id, dnsd_buf + dnsd_have, sizeof dnsd_buf - dnsd_have);
    if (dnsd_have >= 2U && dnsd_have >= 2U + (size_t)(dnsd_buf[0] << 8 | dnsd_buf[1])) {
        uint8_t out[2U + DNS_UDP_MAX];
        const size_t n = dns_answer(dnsd_buf + 2, dnsd_buf[0] << 8 | dnsd_buf[1], out + 2, 1);
        out[0] = (uint8_t)(n >> 8); out[1] = (uint8_t)n;
        CHECK(tcp_write(&server_tcp, dnsd_tcp_id, out, n + 2U) == n + 2U);
        dnsd_have = 0U;
    }
}

static void run_dns(dns_query_t *q, uint32_t ms)
{
    for (uint32_t end = now + ms; (int32_t)(now - end) < 0 && q->status == DNS_PENDING; now += STEP_MS) {
        dns_tick(q, &client, now);
        tcp_tick(&client_tcp, now);
        tcp_tick(&server_tcp, now);
        dnsd_tcp_serve();
        pump();
    }
}

static void dns_test(void)
{
    static dns_query_t q;
    uint32_t ip;
    CHECK(dns_parse_ipv4("10.0.2.15", &ip) && ip == CLIENT_IP);
    CHECK(dns_parse_ipv4("0.0.0.0", &ip) && ip == 0U);
    CHECK(!dns_parse_ipv4("256.1.1.1", &ip) && !dns_parse_ipv4("1.2.3", &ip) &&
          !dns_parse_ipv4("1.2.3.4.5", &ip) && !dns_parse_ipv4("1..2.3", &ip) &&
          !dns_parse_ipv4("1.2.3.4x", &ip) && !dns_parse_ipv4("", &ip) && !dns_parse_ipv4("1234.1.1.1", &ip));
    uint8_t buf[DNS_UDP_MAX];
    char long_label[70], long_name[260];
    memset(long_label, 'a', 64); long_label[64] = '\0';
    for (unsigned i = 0; i < 254U; ++i) long_name[i] = (i % 2U) ? '.' : 'a';
    long_name[254] = '\0';
    CHECK(dns_encode_query(buf, sizeof buf, 1, "hadeed.lan") == 12U + 12U + 4U);
    CHECK(dns_encode_query(buf, sizeof buf, 1, "hadeed.lan.") == 12U + 12U + 4U);
    CHECK(!dns_encode_query(buf, sizeof buf, 1, "") && !dns_encode_query(buf, sizeof buf, 1, "a..b") &&
          !dns_encode_query(buf, sizeof buf, 1, "-a.lan") && !dns_encode_query(buf, sizeof buf, 1, "a-.lan") &&
          !dns_encode_query(buf, sizeof buf, 1, "a b") && !dns_encode_query(buf, sizeof buf, 1, long_label) &&
          !dns_encode_query(buf, sizeof buf, 1, long_name) && !dns_encode_query(buf, sizeof buf, 1, "."));

    setup(CLIENT_IP);
    CHECK(net_udp_bind(&server, DNS_PORT, dnsd_udp, NULL));
    dnsd_tcp_id = tcp_listen_on(&server_tcp, DNS_PORT);
    CHECK(dnsd_tcp_id >= 0);
    static const struct { enum dns_mode mode; dns_status_t status; dns_failure_t why; uint32_t ip; int tcp; } cases[] = {
        {ANSWER_A, DNS_DONE, DNS_FAIL_NONE, NET_IPV4(10, 0, 2, 80), 0},
        {ANSWER_CNAME, DNS_DONE, DNS_FAIL_NONE, NET_IPV4(93, 184, 1, 7), 0},
        {ANSWER_NXDOMAIN, DNS_FAILED, DNS_FAIL_NXDOMAIN, 0, 0},
        {ANSWER_WRONG_ID, DNS_DONE, DNS_FAIL_NONE, NET_IPV4(10, 0, 2, 80), 0},
        {ANSWER_TRUNCATED, DNS_DONE, DNS_FAIL_NONE, NET_IPV4(10, 0, 2, 80), 1},
        {ANSWER_A, DNS_DONE, DNS_FAIL_NONE, NET_IPV4(10, 0, 2, 80), 1},
        {ANSWER_ALWAYS_TRUNCATED, DNS_FAILED, DNS_FAIL_MALFORMED, 0, 1},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        dns_mode = cases[i].mode;
        CHECK(dns_start(&q, &client, &client_tcp, "Hadeed.LAN", 100U + i,
                        cases[i].tcp && cases[i].mode != ANSWER_TRUNCATED, now));
        run_dns(&q, 12000U);
        CHECK(q.status == cases[i].status && q.failure == cases[i].why);
        if (q.status == DNS_DONE) CHECK(q.address == cases[i].ip);
        CHECK(q.over_tcp == (cases[i].tcp != 0));
        /* the server's TCP side is reset for the next case */
        if (dnsd_tcp_id >= 0 && tcp_state(&server_tcp, dnsd_tcp_id) != TCP_LISTEN) {
            for (unsigned k = 0; k < 600U; ++k) { now += STEP_MS; tcp_tick(&client_tcp, now); tcp_tick(&server_tcp, now); dnsd_tcp_serve(); pump(); }
            tcp_close(&server_tcp, dnsd_tcp_id);
            tcp_release(&server_tcp, dnsd_tcp_id);
            for (unsigned k = 0; k < 600U; ++k) { now += STEP_MS; tcp_tick(&client_tcp, now); tcp_tick(&server_tcp, now); pump(); }
            dnsd_tcp_id = tcp_listen_on(&server_tcp, DNS_PORT);
            CHECK(dnsd_tcp_id >= 0);
            dnsd_have = 0U;
        }
    }
    /* The id and the source port come from different bits of the seed, so
     * one does not give away the other. */
    dns_mode = ANSWER_SILENT;
    CHECK(dns_start(&q, &client, &client_tcp, "hadeed.lan", 0x12340007U, false, now));
    const uint16_t port = q.local_port;
    CHECK(q.id == 7U && port >= 49152U);
    dns_cancel(&q, &client);
    CHECK(dns_start(&q, &client, &client_tcp, "hadeed.lan", 0x23450007U, false, now) && q.id == 7U && q.local_port != port);
    dns_cancel(&q, &client);
    to_server.count = 0U;
    /* Silence: three tries, two seconds apart. */
    dns_mode = ANSWER_SILENT;
    dns_udp_queries = 0U;
    CHECK(dns_start(&q, &client, &client_tcp, "hadeed.lan", 200U, false, now));
    run_dns(&q, 10000U);
    CHECK(q.status == DNS_FAILED && q.failure == DNS_FAIL_TIMEOUT && dns_udp_queries == DNS_TRIES);
    /* No server configured, and a bad name, fail at once. */
    client.dns_server = 0U;
    CHECK(!dns_start(&q, &client, &client_tcp, "hadeed.lan", 201U, false, now) && q.failure == DNS_FAIL_NO_SERVER);
    client.dns_server = DNS_IP;
    CHECK(!dns_start(&q, &client, &client_tcp, "bad name", 202U, false, now) && q.failure == DNS_FAIL_NAME);

    /* The parser: answers for another name, pointer loops and random damage. */
    uint32_t addr, ttl;
    bool tc;
    uint8_t msg[DNS_UDP_MAX];
    const size_t qlen = dns_encode_query(msg, sizeof msg, 7, "hadeed.lan");
    dns_mode = ANSWER_A;
    const size_t full = dns_answer(msg, qlen, msg, 0);
    CHECK(dns_parse_response(msg, full, 7, "hadeed.lan", &addr, &ttl, &tc) == DNS_FAIL_NONE && ttl == 30U);
    CHECK(dns_parse_response(msg, full, 7, "other.lan", &addr, &ttl, &tc) == DNS_FAIL_MALFORMED);
    CHECK(dns_parse_response(msg, full, 8, "hadeed.lan", &addr, &ttl, &tc) == DNS_FAIL_MALFORMED);
    uint8_t loop[DNS_UDP_MAX];
    memcpy(loop, msg, full);
    loop[qlen] = 0xc0; loop[qlen + 1] = (uint8_t)qlen;   /* answer name points at itself */
    CHECK(dns_parse_response(loop, full, 7, "hadeed.lan", &addr, &ttl, &tc) == DNS_FAIL_MALFORMED);
    for (unsigned round = 0; round < 100000U; ++round) {
        memcpy(loop, msg, full);
        for (unsigned k = 0; k < 4U; ++k) loop[draw((unsigned)full)] = (uint8_t)draw(256U);
        (void)dns_parse_response(loop, draw((unsigned)full + 1U), 7, "hadeed.lan", &addr, &ttl, &tc);
    }
}

/* ------------------------------------------------------------------- TCP */

static void run_tcp(uint32_t ms)
{
    for (uint32_t end = now + ms; (int32_t)(now - end) < 0; now += STEP_MS) {
        tcp_tick(&client_tcp, now);
        tcp_tick(&server_tcp, now);
        pump();
    }
}

static uint8_t pattern(size_t i) { return (uint8_t)(i * 31U + (i >> 8)); }

/* Moves bytes each way until both sides have everything. */
static void transfer(int c, int s, size_t up, size_t down, uint32_t limit_ms, int reader_waits_ms)
{
    static uint8_t got_up[65536], got_down[65536], chunk[4096];
    size_t sent_up = 0, sent_down = 0, have_up = 0, have_down = 0;
    for (uint32_t end = now + limit_ms; (int32_t)(now - end) < 0 && (have_up < up || have_down < down);
         now += STEP_MS) {
        while (sent_up < up) {
            size_t n = up - sent_up < sizeof chunk ? up - sent_up : sizeof chunk;
            for (size_t i = 0; i < n; ++i) chunk[i] = pattern(sent_up + i);
            n = tcp_write(&client_tcp, c, chunk, n);
            if (!n) break;
            sent_up += n;
        }
        while (sent_down < down) {
            size_t n = down - sent_down < sizeof chunk ? down - sent_down : sizeof chunk;
            for (size_t i = 0; i < n; ++i) chunk[i] = pattern(sent_down + i) ^ 0x5aU;
            n = tcp_write(&server_tcp, s, chunk, n);
            if (!n) break;
            sent_down += n;
        }
        if (reader_waits_ms <= 0) have_up += tcp_read(&server_tcp, s, got_up + have_up, sizeof got_up - have_up);
        else reader_waits_ms -= (int)STEP_MS;
        have_down += tcp_read(&client_tcp, c, got_down + have_down, sizeof got_down - have_down);
        tcp_tick(&client_tcp, now);
        tcp_tick(&server_tcp, now);
        pump();
    }
    CHECK(have_up == up && have_down == down);
    for (size_t i = 0; i < up; ++i) CHECK(got_up[i] == pattern(i));
    for (size_t i = 0; i < down; ++i) CHECK(got_down[i] == (uint8_t)(pattern(i) ^ 0x5aU));
}

static void close_both(int c, int s)
{
    tcp_close(&client_tcp, c);
    run_tcp(2000U);
    CHECK(tcp_state(&server_tcp, s) == TCP_CLOSE_WAIT && tcp_at_eof(&server_tcp, s));
    tcp_close(&server_tcp, s);
    run_tcp(2000U);
    CHECK(tcp_state(&server_tcp, s) == TCP_CLOSED && tcp_error(&server_tcp, s) == TCP_ERR_NONE);
    CHECK(tcp_state(&client_tcp, c) == TCP_TIME_WAIT);
    run_tcp(TCP_TIME_WAIT_MS + 100U);
    CHECK(tcp_state(&client_tcp, c) == TCP_CLOSED && tcp_error(&client_tcp, c) == TCP_ERR_NONE);
    tcp_release(&client_tcp, c);
    tcp_release(&server_tcp, s);
    for (unsigned i = 0; i < TCP_CONNS; ++i) CHECK(!client_tcp.conn[i].in_use && !server_tcp.conn[i].in_use);
}

static void tcp_test(void)
{
    /* Handshake, 40 KB up and 50 KB down through 8 KB buffers, clean close. */
    setup(CLIENT_IP);
    int s = tcp_listen_on(&server_tcp, 80);
    int c = tcp_open(&client_tcp, SERVER_IP, 80, now);
    CHECK(s >= 0 && c >= 0 && tcp_state(&client_tcp, c) == TCP_SYN_SENT);
    run_tcp(100U);
    CHECK(tcp_state(&client_tcp, c) == TCP_ESTABLISHED && tcp_state(&server_tcp, s) == TCP_ESTABLISHED);
    CHECK(client_tcp.conn[c].peer_mss == TCP_MSS);
    transfer(c, s, 40000U, 50000U, 20000U, 0);
    CHECK(client_tcp.retransmits == 0U && server_tcp.retransmits == 0U);
    close_both(c, s);

    /* Every 7th frame lost each way: the same bytes arrive, by retransmission. */
    setup(CLIENT_IP);
    to_server.drop_every = 7U;
    to_client.drop_every = 7U;
    s = tcp_listen_on(&server_tcp, 80);
    c = tcp_open(&client_tcp, SERVER_IP, 80, now);
    run_tcp(10000U);
    CHECK(tcp_state(&client_tcp, c) == TCP_ESTABLISHED);
    transfer(c, s, 30000U, 30000U, 300000U, 0);
    CHECK(client_tcp.retransmits + server_tcp.retransmits > 0U);
    to_server.drop_every = to_client.drop_every = 0U;
    close_both(c, s);

    /* The server's reader stalls: its window closes, the client probes,
     * and the transfer completes once the reader drains. */
    setup(CLIENT_IP);
    s = tcp_listen_on(&server_tcp, 80);
    c = tcp_open(&client_tcp, SERVER_IP, 80, now);
    run_tcp(100U);
    transfer(c, s, 20000U, 0U, 120000U, 8000);
    close_both(c, s);

    /* A closed port answers RST: refused. */
    setup(CLIENT_IP);
    c = tcp_open(&client_tcp, SERVER_IP, 81, now);
    run_tcp(100U);
    CHECK(tcp_state(&client_tcp, c) == TCP_CLOSED && tcp_error(&client_tcp, c) == TCP_ERR_REFUSED);
    CHECK(server_tcp.resets_out == 1U);
    tcp_release(&client_tcp, c);

    /* Nothing answers: SYN retries back off, then the open times out. */
    setup(CLIENT_IP);
    to_server.drop_all = 1U;
    c = tcp_open(&client_tcp, SERVER_IP, 80, now);
    run_tcp(200000U);
    CHECK(tcp_state(&client_tcp, c) == TCP_CLOSED && tcp_error(&client_tcp, c) == TCP_ERR_TIMEOUT);
    /* The SYN never leaves (ARP is unanswered); ARP asks once a second. */
    CHECK(to_server.sent >= 100U && to_server.sent <= 200000U / NET_ARP_RETRY_MS + 1U);
    tcp_release(&client_tcp, c);

    /* An abort resets the peer. */
    setup(CLIENT_IP);
    s = tcp_listen_on(&server_tcp, 80);
    c = tcp_open(&client_tcp, SERVER_IP, 80, now);
    run_tcp(100U);
    tcp_abort(&client_tcp, c);
    run_tcp(100U);
    CHECK(tcp_state(&server_tcp, s) == TCP_CLOSED && tcp_error(&server_tcp, s) == TCP_ERR_RESET);
    tcp_release(&server_tcp, s);

    /* Simultaneous close: both sides pass through CLOSING to TIME-WAIT. */
    setup(CLIENT_IP);
    s = tcp_listen_on(&server_tcp, 80);
    c = tcp_open(&client_tcp, SERVER_IP, 80, now);
    run_tcp(100U);
    tcp_close(&client_tcp, c);
    tcp_close(&server_tcp, s);
    run_tcp(100U);
    CHECK(tcp_state(&client_tcp, c) == TCP_TIME_WAIT && tcp_state(&server_tcp, s) == TCP_TIME_WAIT);
    tcp_release(&client_tcp, c);
    tcp_release(&server_tcp, s);
    run_tcp(TCP_TIME_WAIT_MS + 100U);
    for (unsigned i = 0; i < TCP_CONNS; ++i) CHECK(!client_tcp.conn[i].in_use && !server_tcp.conn[i].in_use);

    /* A peer that acknowledges our FIN and never sends its own: a connection
     * nobody holds any more gives its slot back; one still held stays. */
    for (int held = 0; held < 2; ++held) {
        setup(CLIENT_IP);
        s = tcp_listen_on(&server_tcp, 80);
        c = tcp_open(&client_tcp, SERVER_IP, 80, now);
        run_tcp(100U);
        CHECK(tcp_state(&client_tcp, c) == TCP_ESTABLISHED);
        tcp_close(&client_tcp, c);
        if (!held) tcp_release(&client_tcp, c);
        run_tcp(1000U);
        CHECK(client_tcp.conn[c].in_use && client_tcp.conn[c].state == TCP_FIN_WAIT_2);
        run_tcp(TCP_FIN_WAIT_2_MS + 1000U);
        CHECK(client_tcp.conn[c].in_use == (held != 0));
    }

    /* A segment for no connection draws RST; a SYN to a full table too. */
    setup(CLIENT_IP);
    for (unsigned i = 0; i < TCP_CONNS; ++i) CHECK(tcp_open(&client_tcp, SERVER_IP, (uint16_t)(1000U + i), now) >= 0);
    CHECK(tcp_open(&client_tcp, SERVER_IP, 2000U, now) < 0);
}

/* ------------------------------------------------------------------ HTTP */

enum http_mode { SERVE_LENGTH, SERVE_CLOSE, SERVE_SHORT, SERVE_GARBAGE, SERVE_CHUNKED };

static void http_case(enum http_mode mode, http_state_t want, http_failure_t why)
{
    static http_get_t g;
    static uint8_t body[4096];
    static char request[1024];
    static const char text[] = "<html>native page</html>\n";
    setup(CLIENT_IP);
    int s = tcp_listen_on(&server_tcp, 8080);
    CHECK(http_get_start(&g, &client_tcp, SERVER_IP, 8080, "hadeed.lan", "/index.html", body, sizeof body, now));
    size_t have = 0;
    int answered = 0;
    for (uint32_t end = now + 30000U; (int32_t)(now - end) < 0 && (g.state == HTTP_CONNECTING || g.state == HTTP_EXCHANGING); now += STEP_MS) {
        http_get_tick(&g, now);
        tcp_tick(&client_tcp, now);
        tcp_tick(&server_tcp, now);
        pump();
        have += tcp_read(&server_tcp, s, (uint8_t *)request + have, sizeof request - 1U - have);
        request[have] = '\0';
        if (!answered && strstr(request, "\r\n\r\n")) {
            CHECK(strncmp(request, "GET /index.html HTTP/1.0\r\n", 26) == 0);
            CHECK(strstr(request, "\r\nHost: hadeed.lan:8080\r\n") && strstr(request, "\r\nConnection: close\r\n"));
            char reply[512];
            int n;
            if (mode == SERVE_LENGTH) n = snprintf(reply, sizeof reply, "HTTP/1.0 200 OK\r\nContent-Type: text/html\r\nContent-Length: %zu\r\n\r\n%s", strlen(text), text);
            else if (mode == SERVE_CLOSE) n = snprintf(reply, sizeof reply, "HTTP/1.0 404 Not Found\r\nServer: test\r\n\r\n%s", text);
            else if (mode == SERVE_SHORT) n = snprintf(reply, sizeof reply, "HTTP/1.0 200 OK\r\nContent-Length: 999\r\n\r\n%s", text);
            else if (mode == SERVE_CHUNKED) n = snprintf(reply, sizeof reply, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n400\r\nhello");
            else n = snprintf(reply, sizeof reply, "SPDY nonsense\r\n\r\n");
            CHECK(tcp_write(&server_tcp, s, (const uint8_t *)reply, (size_t)n) == (size_t)n);
            tcp_close(&server_tcp, s);
            tcp_release(&server_tcp, s);
            answered = 1;
        }
    }
    CHECK(g.state == want && g.failure == why);
    if (want == HTTP_DONE) {
        CHECK(g.response.status == (mode == SERVE_LENGTH ? 200 : 404));
        CHECK(g.response.body_len == strlen(text) && memcmp(body, text, strlen(text)) == 0);
    }
    run_tcp(TCP_TIME_WAIT_MS + 2000U);
    for (unsigned i = 0; i < TCP_CONNS; ++i) CHECK(!client_tcp.conn[i].in_use && !server_tcp.conn[i].in_use);
}

static void http_test(void)
{
    http_case(SERVE_LENGTH, HTTP_DONE, HTTP_FAIL_NONE);
    http_case(SERVE_CLOSE, HTTP_DONE, HTTP_FAIL_NONE);
    http_case(SERVE_SHORT, HTTP_FAILED, HTTP_FAIL_MALFORMED);
    http_case(SERVE_GARBAGE, HTTP_FAILED, HTTP_FAIL_MALFORMED);
    http_case(SERVE_CHUNKED, HTTP_FAILED, HTTP_FAIL_CODED);

    /* Byte-at-a-time parsing equals whole parsing; limits hold. */
    static const char resp[] = "HTTP/1.1 200 OK\r\ncontent-length:  5 \r\nX: y\r\n\r\nhelloEXTRA";
    http_response_t r;
    uint8_t body[16];
    http_response_init(&r, body, sizeof body);
    for (size_t i = 0; i < sizeof resp - 1U; ++i) CHECK(http_response_feed(&r, (const uint8_t *)resp + i, 1U));
    CHECK(r.status == 200 && !strcmp(r.reason, "OK") && r.header_count == 2U && r.have_length &&
          r.content_length == 5U && r.body_len == 5U && !memcmp(body, "hello", 5) && http_response_complete(&r, false));
    uint8_t small[3];
    http_response_init(&r, small, sizeof small);
    CHECK(http_response_feed(&r, (const uint8_t *)resp, sizeof resp - 1U) && r.body_truncated && r.body_len == 3U);
    /* 100 Continue comes before the answer and is not the answer. */
    static const char interim[] = "HTTP/1.1 100 Continue\r\nContent-Length: 9\r\n\r\nHTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n";
    http_response_init(&r, body, sizeof body);
    CHECK(http_response_feed(&r, (const uint8_t *)interim, sizeof interim - 1U));
    CHECK(r.status == 204 && r.body_len == 0U && r.content_length == 0U && http_response_complete(&r, false));
    /* A coded body is not shown as if it were the text. */
    static const char *const coded[] = {
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\ntransfer-encoding : gzip\r\n\r\nhello",
    };
    for (unsigned i = 0; i < sizeof coded / sizeof coded[0]; ++i) {
        http_response_init(&r, body, sizeof body);
        CHECK(!http_response_feed(&r, (const uint8_t *)coded[i], strlen(coded[i])) && r.coded && r.body_len == 0U);
    }
    http_response_init(&r, body, sizeof body);
    static const char identity[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: identity\r\n\r\nhi";
    CHECK(http_response_feed(&r, (const uint8_t *)identity, sizeof identity - 1U) && !r.coded && r.body_len == 2U);
    static const char *const bad[] = {
        "HTTP/1.0 20 OK\r\n\r\n", "HTTP/2.0 200 OK\r\n\r\n", "HTTP/1.0 200 OK\r\nContent-Length: 5x\r\n\r\n",
        "HTTP/1.0 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\n\r\n",
        "HTTP/1.0 200 OK\r\nContent-Length: 99999999999999999999999\r\n\r\n",
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        http_response_init(&r, body, sizeof body);
        CHECK(!http_response_feed(&r, (const uint8_t *)bad[i], strlen(bad[i])));
    }
    static char huge[HTTP_HEADERS_MAX + 64];
    memset(huge, 'h', sizeof huge);
    memcpy(huge, "HTTP/1.0 200 OK\r\nX: ", 20);
    http_response_init(&r, body, sizeof body);
    CHECK(!http_response_feed(&r, (const uint8_t *)huge, sizeof huge));
    static http_get_t g;
    CHECK(!http_get_start(&g, &client_tcp, SERVER_IP, 80, "bad host", "/", body, sizeof body, now));
    CHECK(!http_get_start(&g, &client_tcp, SERVER_IP, 80, "hadeed.lan", "no-slash", body, sizeof body, now));
    CHECK(!http_get_start(&g, &client_tcp, SERVER_IP, 80, "hadeed.lan", "/a b", body, sizeof body, now));
}

/* An echo reply counts only from the machine that was asked. */
static void ping_test(void)
{
    static const uint8_t data[] = {1, 2, 3};
    setup(CLIENT_IP);
    CHECK(net_icmp_echo_send(&client, SERVER_IP, 1U, 1U, data, sizeof data) == NET_ERR_ARP_PENDING);
    pump();
    CHECK(net_icmp_echo_send(&client, SERVER_IP, 1U, 1U, data, sizeof data) == NET_OK);
    pump();
    CHECK(client.echo_reply_seen && client.echo_reply_seq == 1U);
    CHECK(net_icmp_echo_send(&client, SERVER_IP, 1U, 2U, data, sizeof data) == NET_OK);
    client.echo_target = NET_IPV4(10, 0, 2, 99);
    pump();
    CHECK(!client.echo_reply_seen);
}

int main(void)
{
    ping_test();
    dhcp_test();
    dns_test();
    tcp_test();
    http_test();
    puts("NET_STACK_TEST=PASS dhcp dns tcp http");
    return 0;
}
