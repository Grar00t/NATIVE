/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_TCP_H
#define HADEED_KERNEL_TCP_H

/*
 * TCP (RFC 9293) over net_stack: active and passive open, in-order data with
 * fixed receive and send buffers, retransmission with RFC 6298 timers, slow
 * start and congestion avoidance (RFC 5681) with fast retransmit, zero-window
 * probes, graceful close and reset. Out-of-order segments are dropped and
 * answered with a duplicate ACK; there are no window scale, timestamp or SACK
 * options. Time is caller-supplied milliseconds (tcp_tick). Nothing is
 * allocated: a fixed table of connections lives in tcp_stack_t.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_stack.h"

#define TCP_CONNS 4U
#define TCP_RX_BYTES 8192U
#define TCP_TX_BYTES 8192U
#define TCP_HLEN 20U
#define TCP_MSS (NET_MTU - NET_IPV4_HLEN - TCP_HLEN)  /* 1460 on Ethernet */
#define TCP_RTO_INITIAL_MS 1000U  /* RFC 6298 2.1 */
#define TCP_RTO_MIN_MS 1000U      /* RFC 6298 2.4 */
#define TCP_RTO_MAX_MS 60000U
#define TCP_MAX_RETRIES 6U        /* consecutive timeouts before giving up */
#define TCP_TIME_WAIT_MS 4000U    /* 2*MSL, shortened from RFC 9293's minutes */
#define TCP_FIN_WAIT_2_MS 10000U  /* for a FIN, once nobody holds the connection */
#define TCP_EPHEMERAL_FIRST 49152U  /* RFC 6335 dynamic range */

typedef enum {
    TCP_CLOSED = 0, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTABLISHED,
    TCP_FIN_WAIT_1, TCP_FIN_WAIT_2, TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK,
    TCP_TIME_WAIT
} tcp_state_t;

typedef enum {
    TCP_ERR_NONE = 0, TCP_ERR_REFUSED, TCP_ERR_RESET, TCP_ERR_TIMEOUT
} tcp_error_t;

typedef struct {
    bool in_use;
    bool released;            /* freed as soon as it reaches CLOSED */
    tcp_state_t state;
    tcp_error_t error;
    uint32_t remote_ip;
    uint16_t remote_port;
    uint16_t local_port;
    uint32_t iss, irs;
    uint32_t snd_una, snd_nxt, snd_wnd, snd_wl1, snd_wl2;
    uint32_t rcv_nxt;
    uint32_t tx_seq;          /* sequence number of tx[0] */
    uint32_t cwnd, ssthresh;
    uint32_t srtt, rttvar, rto;
    uint32_t rtt_seq, rtt_start;
    bool rtt_timing;
    uint32_t timer_ms;        /* retransmit, persist or TIME-WAIT deadline */
    bool timer_on;
    unsigned retries;
    unsigned dup_acks;
    uint16_t peer_mss;
    bool fin_queued, fin_sent, peer_fin;
    size_t tx_len, rx_len;
    uint8_t tx[TCP_TX_BYTES];
    uint8_t rx[TCP_RX_BYTES];
} tcp_conn_t;

typedef struct {
    net_iface_t *iface;
    uint32_t now_ms;
    uint32_t iss_next;
    uint16_t next_port;
    uint64_t segments_in, segments_out, retransmits, resets_out;
    tcp_conn_t conn[TCP_CONNS];
} tcp_stack_t;

/* Registers with the interface. iss_seed should be unpredictable. */
void tcp_init(tcp_stack_t *t, net_iface_t *iface, uint32_t iss_seed);
/* Active open; the connection id, or -1 when no slot or no address. */
int tcp_open(tcp_stack_t *t, uint32_t ip, uint16_t port, uint32_t now_ms);
/* Passive open on a local port; the connection id or -1. */
int tcp_listen_on(tcp_stack_t *t, uint16_t port);
/* Queues data (ESTABLISHED or CLOSE-WAIT); returns how much fitted. */
size_t tcp_write(tcp_stack_t *t, int id, const uint8_t *data, size_t len);
/* Takes received bytes; the window reopens as the buffer drains. */
size_t tcp_read(tcp_stack_t *t, int id, uint8_t *out, size_t cap);
/* Sends FIN once queued data is out. */
void tcp_close(tcp_stack_t *t, int id);
/* Sends RST and frees the slot. */
void tcp_abort(tcp_stack_t *t, int id);
/* The caller is done with the connection: the slot is freed now if CLOSED,
 * else when it gets there (after a graceful close, for example). */
void tcp_release(tcp_stack_t *t, int id);
void tcp_tick(tcp_stack_t *t, uint32_t now_ms);

tcp_state_t tcp_state(const tcp_stack_t *t, int id);
tcp_error_t tcp_error(const tcp_stack_t *t, int id);
size_t tcp_readable(const tcp_stack_t *t, int id);
/* The peer has sent FIN and every byte before it has been read. */
bool tcp_at_eof(const tcp_stack_t *t, int id);
/* Every queued byte (and FIN, if closing) has been acknowledged. */
bool tcp_sent_all(const tcp_stack_t *t, int id);
const char *tcp_state_name(tcp_state_t state);

#endif
