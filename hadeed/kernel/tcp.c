/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "tcp.h"

#define FLAG_FIN 0x01U
#define FLAG_SYN 0x02U
#define FLAG_RST 0x04U
#define FLAG_PSH 0x08U
#define FLAG_ACK 0x10U
#define OPT_END 0U
#define OPT_NOP 1U
#define OPT_MSS 2U
#define OPT_MSS_LEN 4U
#define DEFAULT_MSS 536U         /* RFC 9293 3.7.1, when SYN has no option */
#define WINDOW_MAX 0xffffU       /* no window scaling */
#define ISS_PER_MS 250U          /* RFC 9293 3.4.1: one tick per 4 us */
#define ISS_PER_OPEN 64000U
#define DUP_ACK_THRESHOLD 3U     /* RFC 5681 3.2 */
#define INITIAL_CWND 4380U       /* RFC 3390 for a 1460-byte MSS */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* Sequence-number comparisons modulo 2^32 (RFC 9293 3.4). */
static bool seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static bool seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }
static bool seq_gt(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
static bool seq_ge(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }
static bool reached(uint32_t now, uint32_t when) { return (int32_t)(now - when) >= 0; }
static uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }

static void move_down(uint8_t *buf, size_t from, size_t len)
{
    for (size_t i = 0; i < len; ++i) buf[i] = buf[from + i];
}

static tcp_conn_t *conn_at(tcp_stack_t *t, int id)
{
    return t && id >= 0 && (unsigned)id < TCP_CONNS && t->conn[id].in_use ? &t->conn[id] : NULL;
}

static uint16_t receive_window(const tcp_conn_t *c)
{
    const size_t room = TCP_RX_BYTES - c->rx_len;
    return (uint16_t)(room > WINDOW_MAX ? WINDOW_MAX : room);
}

/* Builds and sends one segment. The ACK field carries rcv_nxt when set. */
static int emit(tcp_stack_t *t, uint32_t dst, uint16_t sport, uint16_t dport, uint32_t seq,
                uint32_t ack, uint8_t flags, uint16_t window, const uint8_t *data, size_t len,
                bool mss_option)
{
    uint8_t seg[TCP_HLEN + OPT_MSS_LEN + TCP_MSS];
    const size_t hlen = TCP_HLEN + (mss_option ? OPT_MSS_LEN : 0U);
    if (len > TCP_MSS) return NET_ERR_TOO_BIG;
    wr16(seg, sport);
    wr16(seg + 2, dport);
    wr32(seg + 4, seq);
    wr32(seg + 8, (flags & FLAG_ACK) ? ack : 0U);
    seg[12] = (uint8_t)((hlen / 4U) << 4);
    seg[13] = flags;
    wr16(seg + 14, window);
    wr16(seg + 16, 0U);
    wr16(seg + 18, 0U);
    if (mss_option) {
        seg[20] = OPT_MSS;
        seg[21] = OPT_MSS_LEN;
        wr16(seg + 22, (uint16_t)TCP_MSS);
    }
    for (size_t i = 0; i < len; ++i) seg[hlen + i] = data[i];
    wr16(seg + 16, net_transport_checksum(t->iface->ip, dst, NET_IP_PROTO_TCP, seg, hlen + len));
    const int rc = net_ipv4_send(t->iface, dst, NET_IP_PROTO_TCP, seg, hlen + len);
    if (rc == NET_OK) ++t->segments_out;
    return rc;
}

static int send_on(tcp_stack_t *t, tcp_conn_t *c, uint32_t seq, uint8_t flags,
                   const uint8_t *data, size_t len)
{
    return emit(t, c->remote_ip, c->local_port, c->remote_port, seq, c->rcv_nxt, flags,
                receive_window(c), data, len, (flags & FLAG_SYN) != 0U);
}

static void send_ack(tcp_stack_t *t, tcp_conn_t *c)
{
    (void)send_on(t, c, c->snd_nxt, FLAG_ACK, NULL, 0U);
}

/* RFC 9293, Segment Arrives, connection CLOSED: the reset that answers a segment with no connection. */
static void reset_reply(tcp_stack_t *t, uint32_t src, uint16_t sport, uint16_t dport,
                        uint8_t flags, uint32_t seq, uint32_t ack, size_t seg_len)
{
    if (flags & FLAG_RST) return;
    if (flags & FLAG_ACK)
        (void)emit(t, src, dport, sport, ack, 0U, FLAG_RST, 0U, NULL, 0U, false);
    else
        (void)emit(t, src, dport, sport, 0U, seq + (uint32_t)seg_len, FLAG_RST | FLAG_ACK, 0U,
                   NULL, 0U, false);
    ++t->resets_out;
}

static void arm(tcp_stack_t *t, tcp_conn_t *c, uint32_t ms)
{
    c->timer_ms = t->now_ms + ms;
    c->timer_on = true;
}

static void finish(tcp_conn_t *c, tcp_error_t error)
{
    c->state = TCP_CLOSED;
    c->error = error;
    c->timer_on = false;
    if (c->released) c->in_use = false;
}

static void enter_time_wait(tcp_stack_t *t, tcp_conn_t *c)
{
    c->state = TCP_TIME_WAIT;
    arm(t, c, TCP_TIME_WAIT_MS);
}

static bool fin_acked(const tcp_conn_t *c) { return c->fin_sent && c->snd_una == c->snd_nxt; }

static bool may_send_data(tcp_state_t s)
{
    return s == TCP_ESTABLISHED || s == TCP_CLOSE_WAIT || s == TCP_FIN_WAIT_1 || s == TCP_LAST_ACK;
}

/* Sends what the windows allow: SYN, new data, then FIN. */
static void output(tcp_stack_t *t, tcp_conn_t *c)
{
    if (c->state == TCP_SYN_SENT || c->state == TCP_SYN_RCVD) {
        if (c->snd_nxt == c->iss) {
            const uint8_t flags = c->state == TCP_SYN_SENT ? FLAG_SYN : FLAG_SYN | FLAG_ACK;
            if (send_on(t, c, c->iss, flags, NULL, 0U) == NET_OK) c->snd_nxt = c->iss + 1U;
            if (!c->timer_on) arm(t, c, c->rto);
        }
        return;
    }
    if (!may_send_data(c->state)) return;
    for (;;) {
        const uint32_t sent = c->snd_nxt - c->tx_seq;
        if (sent > c->tx_len) break;                 /* FIN is out */
        const size_t unsent = c->tx_len - sent;
        const uint32_t flight = c->snd_nxt - c->snd_una;
        if (unsent) {
            const uint32_t window = min32(c->snd_wnd, c->cwnd);
            if (flight >= window) break;
            const size_t n = min32(min32((uint32_t)unsent, window - flight), c->peer_mss);
            const uint8_t flags = FLAG_ACK | (n == unsent ? FLAG_PSH : 0U);
            if (send_on(t, c, c->snd_nxt, flags, c->tx + sent, n) != NET_OK) break;
            if (!c->rtt_timing) {
                c->rtt_timing = true;
                c->rtt_seq = c->snd_nxt;
                c->rtt_start = t->now_ms;
            }
            c->snd_nxt += (uint32_t)n;
            if (!c->timer_on) arm(t, c, c->rto);
            continue;
        }
        if (c->fin_queued && !c->fin_sent &&
            send_on(t, c, c->snd_nxt, FLAG_FIN | FLAG_ACK, NULL, 0U) == NET_OK) {
            c->fin_sent = true;
            c->snd_nxt += 1U;
            if (!c->timer_on) arm(t, c, c->rto);
        }
        break;
    }
    /* A zero window with data waiting needs the persist timer (RFC 9293, Zero-Window Probing). */
    if (c->snd_wnd == 0U && c->snd_nxt == c->snd_una && c->snd_nxt - c->tx_seq < c->tx_len &&
        !c->timer_on)
        arm(t, c, c->rto);
}

static void rtt_sample(tcp_conn_t *c, uint32_t r)
{
    /* RFC 6298 2.2 and 2.3, in milliseconds. */
    if (c->srtt == 0U) {
        c->srtt = r ? r : 1U;
        c->rttvar = r / 2U;
    } else {
        const uint32_t diff = c->srtt > r ? c->srtt - r : r - c->srtt;
        c->rttvar = (3U * c->rttvar + diff) / 4U;
        c->srtt = (7U * c->srtt + r) / 8U;
    }
    c->rto = min32(max32(c->srtt + max32(1U, 4U * c->rttvar), TCP_RTO_MIN_MS), TCP_RTO_MAX_MS);
}

static void retransmit_first(tcp_stack_t *t, tcp_conn_t *c)
{
    const size_t n = min32((uint32_t)c->tx_len, c->peer_mss);
    if (n) (void)send_on(t, c, c->snd_una, FLAG_ACK, c->tx, n);
    else if (c->fin_sent) (void)send_on(t, c, c->snd_una, FLAG_FIN | FLAG_ACK, NULL, 0U);
    ++t->retransmits;
}

/* ACK processing for synchronized states. Returns false when the connection ended. */
static bool process_ack(tcp_stack_t *t, tcp_conn_t *c, uint32_t seq, uint32_t ack,
                        uint16_t window, size_t data_len)
{
    if (seq_gt(ack, c->snd_nxt)) {   /* acknowledges something never sent */
        send_ack(t, c);
        return true;
    }
    const uint32_t flight = c->snd_nxt - c->snd_una;
    if (seq_gt(ack, c->snd_una)) {
        uint32_t acked = ack - c->snd_una;
        if (c->snd_una == c->iss) acked -= 1U;     /* our SYN */
        const size_t n = min32(acked, (uint32_t)c->tx_len);
        move_down(c->tx, n, c->tx_len - n);
        c->tx_len -= n;
        c->tx_seq += (uint32_t)n;
        c->snd_una = ack;
        if (c->rtt_timing && seq_gt(ack, c->rtt_seq)) {
            rtt_sample(c, t->now_ms - c->rtt_start);
            c->rtt_timing = false;
        }
        c->retries = 0U;
        c->dup_acks = 0U;
        if (c->cwnd < c->ssthresh) c->cwnd += min32(acked ? acked : 1U, c->peer_mss);
        else c->cwnd += max32(1U, c->peer_mss * c->peer_mss / c->cwnd);
        if (c->snd_una == c->snd_nxt) c->timer_on = false;
        else arm(t, c, c->rto);
    } else if (ack == c->snd_una && window == 0U) {
        c->retries = 0U;   /* the peer answers our zero-window probes */
    } else if (ack == c->snd_una && data_len == 0U && window == c->snd_wnd && flight) {
        if (++c->dup_acks == DUP_ACK_THRESHOLD) {      /* fast retransmit */
            c->ssthresh = max32(flight / 2U, 2U * c->peer_mss);
            c->cwnd = c->ssthresh;
            c->rtt_timing = false;
            retransmit_first(t, c);
        }
    }
    if (seq_lt(c->snd_wl1, seq) || (c->snd_wl1 == seq && seq_le(c->snd_wl2, ack))) {
        c->snd_wnd = window;
        c->snd_wl1 = seq;
        c->snd_wl2 = ack;
    }
    if (fin_acked(c)) {
        if (c->state == TCP_FIN_WAIT_1) {
            c->state = TCP_FIN_WAIT_2;
            if (c->released) arm(t, c, TCP_FIN_WAIT_2_MS);
        }
        else if (c->state == TCP_CLOSING) enter_time_wait(t, c);
        else if (c->state == TCP_LAST_ACK) {
            finish(c, TCP_ERR_NONE);
            return false;
        }
    }
    return true;
}

static uint16_t parse_mss(const uint8_t *s, size_t hlen)
{
    size_t at = TCP_HLEN;
    while (at < hlen) {
        const uint8_t kind = s[at];
        if (kind == OPT_END) break;
        if (kind == OPT_NOP) { ++at; continue; }
        if (at + 1U >= hlen || s[at + 1] < 2U || s[at + 1] > hlen - at) break;
        if (kind == OPT_MSS && s[at + 1] == OPT_MSS_LEN) {
            const uint16_t mss = rd16(s + at + 2);
            return mss ? (uint16_t)min32(mss, TCP_MSS) : DEFAULT_MSS;
        }
        at += s[at + 1];
    }
    return DEFAULT_MSS;
}

static tcp_conn_t *lookup(tcp_stack_t *t, uint32_t src, uint16_t sport, uint16_t dport)
{
    tcp_conn_t *listener = NULL;
    for (unsigned i = 0; i < TCP_CONNS; ++i) {
        tcp_conn_t *c = &t->conn[i];
        if (!c->in_use || c->local_port != dport || c->state == TCP_CLOSED) continue;
        if (c->state == TCP_LISTEN) { if (!listener) listener = c; continue; }
        if (c->remote_ip == src && c->remote_port == sport) return c;
    }
    return listener;
}

static uint32_t next_iss(tcp_stack_t *t)
{
    t->iss_next += ISS_PER_OPEN;
    return t->iss_next + t->now_ms * ISS_PER_MS;
}

static void start_sequence(tcp_stack_t *t, tcp_conn_t *c)
{
    c->iss = next_iss(t);
    c->snd_una = c->iss;
    c->snd_nxt = c->iss;
    c->tx_seq = c->iss + 1U;
    c->rto = TCP_RTO_INITIAL_MS;
    c->cwnd = INITIAL_CWND;
    c->ssthresh = WINDOW_MAX;
}

static void input(void *ctx, net_iface_t *iface, uint32_t src, const uint8_t *s, size_t len)
{
    tcp_stack_t *t = (tcp_stack_t *)ctx;
    (void)iface;
    ++t->segments_in;
    const size_t hlen = (size_t)(s[12] >> 4) * 4U;
    if (hlen < TCP_HLEN || hlen > len) return;
    const uint16_t sport = rd16(s), dport = rd16(s + 2);
    const uint32_t seq = rd32(s + 4), ack = rd32(s + 8);
    const uint8_t flags = s[13];
    const uint16_t window = rd16(s + 14);
    const uint8_t *data = s + hlen;
    size_t dlen = len - hlen;
    const size_t seg_len = dlen + ((flags & FLAG_SYN) ? 1U : 0U) + ((flags & FLAG_FIN) ? 1U : 0U);
    tcp_conn_t *c = lookup(t, src, sport, dport);
    if (!c) {
        reset_reply(t, src, sport, dport, flags, seq, ack, seg_len);
        return;
    }
    if (c->state == TCP_LISTEN) {
        if (flags & FLAG_RST) return;
        if (flags & FLAG_ACK) { reset_reply(t, src, sport, dport, flags, seq, ack, seg_len); return; }
        if (!(flags & FLAG_SYN)) return;
        c->remote_ip = src;
        c->remote_port = sport;
        c->irs = seq;
        c->rcv_nxt = seq + 1U;
        c->peer_mss = parse_mss(s, hlen);
        start_sequence(t, c);
        c->snd_wnd = window;
        c->snd_wl1 = seq;
        c->state = TCP_SYN_RCVD;
        output(t, c);
        return;
    }
    if (c->state == TCP_SYN_SENT) {
        if ((flags & FLAG_ACK) && (seq_le(ack, c->iss) || seq_gt(ack, c->snd_nxt))) {
            reset_reply(t, src, sport, dport, flags, seq, ack, seg_len);
            return;
        }
        if (flags & FLAG_RST) {
            if (flags & FLAG_ACK) finish(c, TCP_ERR_REFUSED);
            return;
        }
        if (!(flags & FLAG_SYN)) return;
        c->irs = seq;
        c->rcv_nxt = seq + 1U;
        c->peer_mss = parse_mss(s, hlen);
        if (flags & FLAG_ACK) {
            c->snd_una = ack;
            c->tx_seq = ack;
            c->snd_wnd = window;
            c->snd_wl1 = seq;
            c->snd_wl2 = ack;
            c->state = TCP_ESTABLISHED;
            c->timer_on = false;
            c->retries = 0U;
            send_ack(t, c);
            output(t, c);
        } else {                       /* simultaneous open */
            c->state = TCP_SYN_RCVD;
            c->snd_nxt = c->iss;
            output(t, c);
        }
        return;
    }
    /* Sequence check (RFC 9293, Segment Arrives, other states, first). */
    const uint32_t rcv_wnd = receive_window(c);
    bool acceptable;
    if (seg_len == 0U)
        acceptable = rcv_wnd == 0U ? seq == c->rcv_nxt
                                   : seq_ge(seq, c->rcv_nxt) && seq_lt(seq, c->rcv_nxt + rcv_wnd);
    else
        acceptable = rcv_wnd != 0U &&
                     ((seq_ge(seq, c->rcv_nxt) && seq_lt(seq, c->rcv_nxt + rcv_wnd)) ||
                      (seq_ge(seq + (uint32_t)seg_len - 1U, c->rcv_nxt) &&
                       seq_lt(seq + (uint32_t)seg_len - 1U, c->rcv_nxt + rcv_wnd)));
    if (!acceptable) {
        if (!(flags & FLAG_RST)) send_ack(t, c);
        return;
    }
    if (flags & FLAG_RST) {
        finish(c, TCP_ERR_RESET);
        return;
    }
    if (flags & FLAG_SYN) {            /* RFC 5961 4: challenge ACK */
        send_ack(t, c);
        return;
    }
    if (!(flags & FLAG_ACK)) return;
    if (c->state == TCP_SYN_RCVD) {
        if (!seq_gt(ack, c->snd_una) || seq_gt(ack, c->snd_nxt)) {
            reset_reply(t, src, sport, dport, flags, seq, ack, seg_len);
            return;
        }
        c->state = TCP_ESTABLISHED;
        c->snd_wl1 = seq - 1U;         /* let this segment set the window */
    }
    if (!process_ack(t, c, seq, ack, window, dlen)) return;
    bool need_ack = false;
    if (dlen && (c->state == TCP_ESTABLISHED || c->state == TCP_FIN_WAIT_1 ||
                 c->state == TCP_FIN_WAIT_2)) {
        uint32_t at = seq;
        if (seq_lt(at, c->rcv_nxt)) {   /* already have the front */
            const uint32_t skip = c->rcv_nxt - at;
            data = skip < dlen ? data + skip : data + dlen;
            dlen = skip < dlen ? dlen - skip : 0U;
            at = c->rcv_nxt;
        }
        if (at == c->rcv_nxt) {
            const size_t n = min32((uint32_t)dlen, (uint32_t)(TCP_RX_BYTES - c->rx_len));
            for (size_t i = 0; i < n; ++i) c->rx[c->rx_len + i] = data[i];
            c->rx_len += n;
            c->rcv_nxt += (uint32_t)n;
        }
        need_ack = true;               /* in order, duplicate or a gap */
    }
    if (flags & FLAG_FIN) {
        if (!c->peer_fin && seq + (uint32_t)(len - hlen) == c->rcv_nxt) {
            c->peer_fin = true;
            c->rcv_nxt += 1U;
            if (c->state == TCP_ESTABLISHED) c->state = TCP_CLOSE_WAIT;
            else if (c->state == TCP_FIN_WAIT_1 && fin_acked(c)) enter_time_wait(t, c);
            else if (c->state == TCP_FIN_WAIT_1) c->state = TCP_CLOSING;
            else if (c->state == TCP_FIN_WAIT_2) enter_time_wait(t, c);
        } else if (c->state == TCP_TIME_WAIT) {
            enter_time_wait(t, c);     /* retransmitted FIN restarts the wait */
        }
        need_ack = true;
    }
    if (need_ack) send_ack(t, c);
    output(t, c);
}

void tcp_init(tcp_stack_t *t, net_iface_t *iface, uint32_t iss_seed)
{
    if (!t || !iface) return;
    volatile uint8_t *raw = (volatile uint8_t *)t;
    for (size_t i = 0; i < sizeof *t; ++i) raw[i] = 0U;
    t->iface = iface;
    t->iss_next = iss_seed;
    t->next_port = (uint16_t)(TCP_EPHEMERAL_FIRST + iss_seed % (0x10000U - TCP_EPHEMERAL_FIRST));
    iface->tcp_input = input;
    iface->tcp_ctx = t;
}

static int take_slot(tcp_stack_t *t)
{
    for (unsigned i = 0; i < TCP_CONNS; ++i) {
        tcp_conn_t *c = &t->conn[i];
        if (c->in_use) continue;
        volatile uint8_t *raw = (volatile uint8_t *)c;
        for (size_t b = 0; b < sizeof *c; ++b) raw[b] = 0U;
        c->in_use = true;
        c->peer_mss = DEFAULT_MSS;
        return (int)i;
    }
    return -1;
}

static bool port_in_use(const tcp_stack_t *t, uint16_t port)
{
    for (unsigned i = 0; i < TCP_CONNS; ++i)
        if (t->conn[i].in_use && t->conn[i].local_port == port) return true;
    return false;
}

int tcp_open(tcp_stack_t *t, uint32_t ip, uint16_t port, uint32_t now_ms)
{
    if (!t || !t->iface || t->iface->ip == 0U || ip == 0U || port == 0U) return -1;
    t->now_ms = now_ms;
    const int id = take_slot(t);
    if (id < 0) return -1;
    tcp_conn_t *c = &t->conn[id];
    do {
        t->next_port = t->next_port == 0xffffU ? (uint16_t)TCP_EPHEMERAL_FIRST
                                               : (uint16_t)(t->next_port + 1U);
    } while (port_in_use(t, t->next_port));
    c->local_port = t->next_port;
    c->remote_ip = ip;
    c->remote_port = port;
    start_sequence(t, c);
    c->state = TCP_SYN_SENT;
    arm(t, c, c->rto);               /* connect timeout even if ARP is pending */
    output(t, c);
    return id;
}

int tcp_listen_on(tcp_stack_t *t, uint16_t port)
{
    if (!t || port == 0U || port_in_use(t, port)) return -1;
    const int id = take_slot(t);
    if (id < 0) return -1;
    t->conn[id].local_port = port;
    t->conn[id].state = TCP_LISTEN;
    return id;
}

size_t tcp_write(tcp_stack_t *t, int id, const uint8_t *data, size_t len)
{
    tcp_conn_t *c = conn_at(t, id);
    if (!c || !data || c->fin_queued ||
        (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT))
        return 0U;
    const size_t n = len < TCP_TX_BYTES - c->tx_len ? len : TCP_TX_BYTES - c->tx_len;
    for (size_t i = 0; i < n; ++i) c->tx[c->tx_len + i] = data[i];
    c->tx_len += n;
    output(t, c);
    return n;
}

size_t tcp_read(tcp_stack_t *t, int id, uint8_t *out, size_t cap)
{
    tcp_conn_t *c = conn_at(t, id);
    if (!c || !out) return 0U;
    const uint16_t before = receive_window(c);
    const size_t n = cap < c->rx_len ? cap : c->rx_len;
    for (size_t i = 0; i < n; ++i) out[i] = c->rx[i];
    move_down(c->rx, n, c->rx_len - n);
    c->rx_len -= n;
    /* Announce a window that reopened from (nearly) closed. */
    if (n && before < c->peer_mss && c->state != TCP_CLOSED && c->state != TCP_LISTEN &&
        c->state != TCP_SYN_SENT)
        send_ack(t, c);
    return n;
}

void tcp_close(tcp_stack_t *t, int id)
{
    tcp_conn_t *c = conn_at(t, id);
    if (!c) return;
    switch (c->state) {
    case TCP_LISTEN:
    case TCP_SYN_SENT:
        finish(c, TCP_ERR_NONE);
        return;
    case TCP_SYN_RCVD:
    case TCP_ESTABLISHED:
        c->fin_queued = true;
        c->state = TCP_FIN_WAIT_1;
        break;
    case TCP_CLOSE_WAIT:
        c->fin_queued = true;
        c->state = TCP_LAST_ACK;
        break;
    default:
        return;
    }
    output(t, c);
}

void tcp_abort(tcp_stack_t *t, int id)
{
    tcp_conn_t *c = conn_at(t, id);
    if (!c) return;
    if (c->state != TCP_CLOSED && c->state != TCP_LISTEN && c->state != TCP_SYN_SENT &&
        c->state != TCP_TIME_WAIT) {
        (void)emit(t, c->remote_ip, c->local_port, c->remote_port, c->snd_nxt, 0U, FLAG_RST,
                   0U, NULL, 0U, false);
        ++t->resets_out;
    }
    c->in_use = false;
}

void tcp_release(tcp_stack_t *t, int id)
{
    tcp_conn_t *c = conn_at(t, id);
    if (!c) return;
    c->released = true;
    if (c->state == TCP_FIN_WAIT_2) arm(t, c, TCP_FIN_WAIT_2_MS);
    if (c->state == TCP_CLOSED || c->state == TCP_LISTEN) c->in_use = false;
}

void tcp_tick(tcp_stack_t *t, uint32_t now_ms)
{
    if (!t) return;
    t->now_ms = now_ms;
    for (unsigned i = 0; i < TCP_CONNS; ++i) {
        tcp_conn_t *c = &t->conn[i];
        if (!c->in_use || c->state == TCP_CLOSED || c->state == TCP_LISTEN) continue;
        if (c->timer_on && reached(now_ms, c->timer_ms)) {
            c->timer_on = false;
            if (c->state == TCP_TIME_WAIT || (c->state == TCP_FIN_WAIT_2 && c->released)) {
                finish(c, TCP_ERR_NONE);
                continue;
            }
            const uint32_t flight = c->snd_nxt - c->snd_una;
            const bool syn_phase = c->state == TCP_SYN_SENT || c->state == TCP_SYN_RCVD;
            if (++c->retries > TCP_MAX_RETRIES) {
                if (!syn_phase)
                    (void)emit(t, c->remote_ip, c->local_port, c->remote_port, c->snd_nxt, 0U,
                               FLAG_RST, 0U, NULL, 0U, false);
                finish(c, TCP_ERR_TIMEOUT);
                continue;
            }
            c->rto = min32(c->rto * 2U, TCP_RTO_MAX_MS);   /* RFC 6298 5.5 */
            c->rtt_timing = false;                         /* Karn */
            if (syn_phase) {
                c->snd_nxt = c->iss;
            } else if (c->snd_wnd == 0U && c->tx_len && flight <= 1U) {
                /* Zero-window probe: send (or resend) one byte past the window. */
                const uint32_t probe_seq = c->snd_una;
                if (send_on(t, c, probe_seq, FLAG_ACK, c->tx + (probe_seq - c->tx_seq), 1U) ==
                        NET_OK &&
                    flight == 0U)
                    c->snd_nxt += 1U;
            } else if (flight) {
                c->ssthresh = max32(flight / 2U, 2U * c->peer_mss);  /* RFC 5681 (4) */
                c->cwnd = c->peer_mss;
                if (c->fin_sent && !fin_acked(c)) c->fin_sent = false;
                c->snd_nxt = c->snd_una;
                ++t->retransmits;
            }
            arm(t, c, c->rto);
        }
        output(t, c);
    }
}

tcp_state_t tcp_state(const tcp_stack_t *t, int id)
{
    return t && id >= 0 && (unsigned)id < TCP_CONNS && t->conn[id].in_use ? t->conn[id].state
                                                                           : TCP_CLOSED;
}

tcp_error_t tcp_error(const tcp_stack_t *t, int id)
{
    return t && id >= 0 && (unsigned)id < TCP_CONNS ? t->conn[id].error : TCP_ERR_NONE;
}

size_t tcp_readable(const tcp_stack_t *t, int id)
{
    return t && id >= 0 && (unsigned)id < TCP_CONNS && t->conn[id].in_use ? t->conn[id].rx_len : 0U;
}

bool tcp_at_eof(const tcp_stack_t *t, int id)
{
    return t && id >= 0 && (unsigned)id < TCP_CONNS && t->conn[id].in_use &&
           t->conn[id].peer_fin && t->conn[id].rx_len == 0U;
}

bool tcp_sent_all(const tcp_stack_t *t, int id)
{
    if (!t || id < 0 || (unsigned)id >= TCP_CONNS || !t->conn[id].in_use) return false;
    const tcp_conn_t *c = &t->conn[id];
    return c->tx_len == 0U && c->snd_una == c->snd_nxt && (!c->fin_queued || fin_acked(c));
}

const char *tcp_state_name(tcp_state_t state)
{
    static const char *const names[] = {
        "closed", "listen", "syn-sent", "syn-received", "established", "fin-wait-1",
        "fin-wait-2", "close-wait", "closing", "last-ack", "time-wait",
    };
    return (unsigned)state < sizeof names / sizeof names[0] ? names[state] : "unknown";
}
