/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "dhcp.h"

#define BOOTREQUEST 1U
#define BOOTREPLY 2U
#define HTYPE_ETHERNET 1U
#define FLAG_BROADCAST 0x8000U  /* replies before we have an address */
#define FIXED_LEN 236U          /* BOOTP fields before the options */
#define COOKIE 0x63825363U      /* RFC 2132 magic cookie */
#define OPT_PAD 0U
#define OPT_SUBNET 1U
#define OPT_ROUTER 3U
#define OPT_DNS 6U
#define OPT_REQUESTED_IP 50U
#define OPT_LEASE 51U
#define OPT_MSG_TYPE 53U
#define OPT_SERVER_ID 54U
#define OPT_PARAM_LIST 55U
#define OPT_END 255U
#define DEFAULT_LEASE_S 3600U   /* when a server omits option 51 */
#define LEASE_FOREVER 0xffffffffU   /* RFC 2131 3.3 */
#define MS_PER_S 1000U
#define ARP_RETRY_MS 100U      /* resend soon after an ARP miss */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* Elapsed time that stays correct when the millisecond clock wraps. */
static bool reached(uint32_t now, uint32_t when) { return (int32_t)(now - when) >= 0; }

int dhcp_parse(const uint8_t *msg, size_t len, dhcp_message_t *out)
{
    if (!msg || !out || len < FIXED_LEN + 4U || msg[0] != BOOTREPLY ||
        msg[1] != HTYPE_ETHERNET || msg[2] != NET_MAC_LEN || rd32(msg + FIXED_LEN) != COOKIE)
        return -1;
    *out = (dhcp_message_t){0};
    out->xid = rd32(msg + 4);
    out->yiaddr = rd32(msg + 16);
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) out->chaddr[i] = msg[28 + i];
    size_t at = FIXED_LEN + 4U;
    while (at < len) {
        const uint8_t code = msg[at++];
        if (code == OPT_PAD) continue;
        if (code == OPT_END) break;
        if (at >= len) return -1;
        const size_t n = msg[at++];
        if (n > len - at) return -1;
        const uint8_t *v = msg + at;
        if (code == OPT_MSG_TYPE && n == 1U) out->type = v[0];
        else if (code == OPT_SUBNET && n == 4U) out->netmask = rd32(v);
        else if (code == OPT_ROUTER && n >= 4U) out->router = rd32(v);
        else if (code == OPT_DNS && n >= 4U) out->dns = rd32(v);
        else if (code == OPT_LEASE && n == 4U) out->lease_s = rd32(v);
        else if (code == OPT_SERVER_ID && n == 4U) out->server_id = rd32(v);
        at += n;
    }
    return out->type ? 0 : -1;
}

static size_t put_option(uint8_t *m, size_t at, uint8_t code, uint8_t len, const uint8_t *v)
{
    m[at++] = code;
    m[at++] = len;
    for (unsigned i = 0; i < len; ++i) m[at++] = v[i];
    return at;
}

static size_t put_option32(uint8_t *m, size_t at, uint8_t code, uint32_t value)
{
    uint8_t v[4];
    wr32(v, value);
    return put_option(m, at, code, 4U, v);
}

/* Builds and sends one client message. ciaddr is set only when renewing. */
static int send_message(dhcp_client_t *c, net_iface_t *iface, uint8_t type)
{
    static const uint8_t params[] = {OPT_SUBNET, OPT_ROUTER, OPT_DNS, OPT_LEASE};
    uint8_t m[DHCP_MSG_MIN];
    for (size_t i = 0; i < sizeof m; ++i) m[i] = 0U;
    m[0] = BOOTREQUEST;
    m[1] = HTYPE_ETHERNET;
    m[2] = NET_MAC_LEN;
    wr32(m + 4, c->xid);
    const bool renewing = c->state == DHCP_RENEWING || type == DHCP_RELEASE;
    if (renewing) wr32(m + 12, iface->ip);
    else wr16(m + 10, FLAG_BROADCAST);
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) m[28 + i] = iface->mac[i];
    wr32(m + FIXED_LEN, COOKIE);
    size_t at = FIXED_LEN + 4U;
    at = put_option(m, at, OPT_MSG_TYPE, 1U, &type);
    if (type == DHCP_REQUEST && !renewing) {
        at = put_option32(m, at, OPT_REQUESTED_IP, c->offered_ip);
        if (c->server_id != 0U)
            at = put_option32(m, at, OPT_SERVER_ID, c->server_id);
    }
    if (type == DHCP_RELEASE && c->server_id != 0U)
        at = put_option32(m, at, OPT_SERVER_ID, c->server_id);
    if (type != DHCP_RELEASE) at = put_option(m, at, OPT_PARAM_LIST, sizeof params, params);
    m[at] = OPT_END;
    const uint32_t dst = (renewing && c->server_id != 0U) ? c->server_id : NET_IPV4_BROADCAST;
    return net_udp_send(iface, dst, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, m, sizeof m);
}

static void clear_address(net_iface_t *iface)
{
    iface->ip = 0U;
    iface->netmask = 0U;
    iface->gateway = 0U;
    iface->dns_server = 0U;
}

static void transmit(dhcp_client_t *c, net_iface_t *iface, uint8_t type, uint32_t now_ms)
{
    if (send_message(c, iface, type) == NET_ERR_ARP_PENDING) {
        c->next_tx_ms = now_ms + ARP_RETRY_MS;   /* not a try: nothing left */
        return;
    }
    ++c->tries;
    c->next_tx_ms = now_ms + c->timeout_ms;
    c->timeout_ms *= 2U;
}

static void enter(dhcp_client_t *c, dhcp_state_t state)
{
    c->state = state;
    c->tries = 0U;
    c->timeout_ms = DHCP_FIRST_TIMEOUT_MS;
}

static void receive(void *ctx, net_iface_t *iface, uint32_t src_ip, uint16_t src_port,
                    uint16_t dst_port, const uint8_t *payload, size_t len)
{
    dhcp_client_t *c = (dhcp_client_t *)ctx;
    dhcp_message_t m;
    (void)src_ip; (void)dst_port;
    if (src_port != DHCP_SERVER_PORT || dhcp_parse(payload, len, &m) != 0 || m.xid != c->xid)
        return;
    for (unsigned i = 0; i < NET_MAC_LEN; ++i)
        if (m.chaddr[i] != iface->mac[i]) return;
    if (c->state == DHCP_SELECTING && m.type == DHCP_OFFER && m.yiaddr && m.server_id) {
        c->offered_ip = m.yiaddr;
        c->server_id = m.server_id;
        enter(c, DHCP_REQUESTING);
        c->next_tx_ms = 0U;  /* request at the next tick */
        return;
    }
    if (c->state != DHCP_REQUESTING && c->state != DHCP_RENEWING) return;
    if (m.type == DHCP_NAK) {
        c->nak_seen = true;
        clear_address(iface);
        enter(c, DHCP_SELECTING);
        c->next_tx_ms = 0U;
        return;
    }
    if (m.type != DHCP_ACK || m.yiaddr == 0U) return;
    c->offered_ip = m.yiaddr;
    if (m.server_id) c->server_id = m.server_id;
    else if (c->server_id == 0U && src_ip != 0U) c->server_id = src_ip;
    c->netmask = m.netmask ? m.netmask : NET_IPV4(255, 255, 255, 0);
    c->router = m.router;
    c->dns = m.dns;
    c->lease_s = m.lease_s ? m.lease_s : DEFAULT_LEASE_S;
    iface->ip = c->offered_ip;
    iface->netmask = c->netmask;
    iface->gateway = c->router;
    iface->dns_server = c->dns;
    enter(c, DHCP_BOUND);
    c->next_tx_ms = 0U;  /* dhcp_tick records the lease start */
}

/* The lease in milliseconds, within what reached() can tell apart: a longer
 * one is renewed early, never dropped early. */
static uint32_t lease_ms(const dhcp_client_t *c)
{
    const uint32_t most = 0x7fffffffU / MS_PER_S;
    return (c->lease_s < most ? c->lease_s : most) * MS_PER_S;
}

bool dhcp_start(dhcp_client_t *c, net_iface_t *iface, uint32_t xid, uint32_t now_ms)
{
    if (!c || !iface) return false;
    (void)net_udp_unbind(iface, DHCP_CLIENT_PORT);
    *c = (dhcp_client_t){0};
    if (!net_udp_bind(iface, DHCP_CLIENT_PORT, receive, c)) return false;
    clear_address(iface);
    c->xid = xid;
    enter(c, DHCP_SELECTING);
    transmit(c, iface, DHCP_DISCOVER, now_ms);
    return true;
}

void dhcp_tick(dhcp_client_t *c, net_iface_t *iface, uint32_t now_ms)
{
    if (!c || !iface) return;
    switch (c->state) {
    case DHCP_SELECTING:
    case DHCP_REQUESTING:
        if (c->next_tx_ms != 0U && !reached(now_ms, c->next_tx_ms)) return;
        if (c->tries >= DHCP_RETRIES) {
            c->state = DHCP_FAILED;
            clear_address(iface);
            return;
        }
        transmit(c, iface, c->state == DHCP_SELECTING ? DHCP_DISCOVER : DHCP_REQUEST, now_ms);
        return;
    case DHCP_BOUND:
        if (c->lease_s == LEASE_FOREVER) return;
        if (c->next_tx_ms == 0U) {           /* first tick after the ACK */
            c->bound_ms = now_ms;
            c->next_tx_ms = now_ms + lease_ms(c) / 2U;  /* T1 */
            return;
        }
        if (!reached(now_ms, c->next_tx_ms)) return;
        enter(c, DHCP_RENEWING);
        transmit(c, iface, DHCP_REQUEST, now_ms);
        return;
    case DHCP_RENEWING:
        if (reached(now_ms, c->bound_ms + lease_ms(c))) {
            clear_address(iface);          /* lease over: start again */
            enter(c, DHCP_SELECTING);
            transmit(c, iface, DHCP_DISCOVER, now_ms);
            return;
        }
        if (reached(now_ms, c->next_tx_ms)) {
            c->timeout_ms = DHCP_FIRST_TIMEOUT_MS * 4U;  /* steady renew retries */
            transmit(c, iface, DHCP_REQUEST, now_ms);
        }
        return;
    default:
        return;
    }
}

bool dhcp_stop(dhcp_client_t *c, net_iface_t *iface)
{
    bool told = false;
    if (!c || !iface) return false;
    if ((c->state == DHCP_BOUND || c->state == DHCP_RENEWING) && iface->ip)
        told = send_message(c, iface, DHCP_RELEASE) == NET_OK;
    (void)net_udp_unbind(iface, DHCP_CLIENT_PORT);
    clear_address(iface);
    c->state = DHCP_IDLE;
    return told;
}

const char *dhcp_state_name(dhcp_state_t state)
{
    switch (state) {
    case DHCP_IDLE: return "idle";
    case DHCP_SELECTING: return "selecting";
    case DHCP_REQUESTING: return "requesting";
    case DHCP_BOUND: return "bound";
    case DHCP_RENEWING: return "renewing";
    case DHCP_FAILED: return "failed";
    default: return "unknown";
    }
}
