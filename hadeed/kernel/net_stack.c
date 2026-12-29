/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "net_stack.h"

#include "native_object.h"

#define ARP_HLEN 28U
#define ARP_OP_REQUEST 1U
#define ARP_OP_REPLY 2U
#define ICMP_ECHO_REPLY 0U
#define ICMP_ECHO_REQUEST 8U
#define IP_FRAGMENT_MASK 0x3fffU
#define IP_FLAG_DF 0x4000U
#define IP_TTL 64U

static const uint8_t broadcast_mac[NET_MAC_LEN] = {0xff, 0xff, 0xff,
                                                   0xff, 0xff, 0xff};

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        dst[i] = src[i];
}

static bool mac_equal(const uint8_t *a, const uint8_t *b)
{
    for (unsigned i = 0; i < NET_MAC_LEN; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static uint32_t sum_add(uint32_t sum, const uint8_t *data, size_t len)
{
    size_t i = 0;
    for (; i + 1U < len; i += 2U)
        sum += rd16(data + i);
    if (i < len)
        sum += (uint32_t)data[i] << 8;
    return sum;
}

static uint16_t sum_fold(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xffffU) + (sum >> 16);
    return (uint16_t)~sum;
}

uint16_t net_checksum(const uint8_t *data, size_t len)
{
    return sum_fold(sum_add(0U, data, len));
}

uint16_t net_transport_checksum(uint32_t src, uint32_t dst, uint8_t proto,
                                const uint8_t *segment, size_t len)
{
    uint8_t pseudo[12];
    wr32(pseudo, src);
    wr32(pseudo + 4, dst);
    pseudo[8] = 0U;
    pseudo[9] = proto;
    wr16(pseudo + 10, (uint16_t)len);
    return sum_fold(sum_add(sum_add(0U, pseudo, sizeof pseudo), segment, len));
}

static uint16_t udp_checksum(uint32_t src, uint32_t dst, const uint8_t *udp,
                             size_t len)
{
    return net_transport_checksum(src, dst, NET_IP_PROTO_UDP, udp, len);
}

bool net_iface_init(net_iface_t *iface, const uint8_t mac[NET_MAC_LEN],
                    uint32_t ip, uint32_t netmask, uint32_t gateway,
                    net_transmit_fn transmit, void *tx_ctx)
{
    if (!iface || !mac || !transmit)
        return false;
    volatile uint8_t *raw = (volatile uint8_t *)iface;
    for (size_t i = 0; i < sizeof *iface; ++i)
        raw[i] = 0U;
    copy_bytes(iface->mac, mac, NET_MAC_LEN);
    iface->ip = ip;
    iface->netmask = netmask;
    iface->gateway = gateway;
    iface->transmit = transmit;
    iface->tx_ctx = tx_ctx;
    iface->ip_ident = 1U;
    return true;
}

static int eth_send(net_iface_t *iface, size_t len)
{
    while (len < NET_ETH_MIN_FRAME)
        iface->tx_frame[len++] = 0U;
    if (iface->transmit(iface->tx_ctx, iface->tx_frame, len) != 0) {
        ++iface->tx_errors;
        return NET_ERR_TX;
    }
    ++iface->tx_frames;
    return NET_OK;
}

static uint8_t *eth_header(net_iface_t *iface, const uint8_t *dst_mac,
                           uint16_t type)
{
    copy_bytes(iface->tx_frame, dst_mac, NET_MAC_LEN);
    copy_bytes(iface->tx_frame + 6, iface->mac, NET_MAC_LEN);
    wr16(iface->tx_frame + 12, type);
    return iface->tx_frame + NET_ETH_HLEN;
}

static net_arp_entry_t *arp_find(net_iface_t *iface, uint32_t ip)
{
    for (unsigned i = 0; i < NET_ARP_ENTRIES; ++i)
        if (iface->arp[i].valid && iface->arp[i].ip == ip)
            return &iface->arp[i];
    return NULL;
}

static void arp_store(net_iface_t *iface, net_arp_entry_t *slot, uint32_t ip,
                      const uint8_t *mac)
{
    if (!slot) {
        slot = &iface->arp[0];
        for (unsigned i = 0; i < NET_ARP_ENTRIES; ++i) {
            if (!iface->arp[i].valid) {
                slot = &iface->arp[i];
                break;
            }
            if (iface->arp[i].last_used < slot->last_used)
                slot = &iface->arp[i];
        }
    }
    slot->ip = ip;
    copy_bytes(slot->mac, mac, NET_MAC_LEN);
    slot->last_used = ++iface->arp_clock;
    slot->valid = true;
}

void net_set_time(net_iface_t *iface, uint32_t now_ms)
{
    if (!iface)
        return;
    iface->now_ms = now_ms;
    iface->has_clock = true;
}

bool net_arp_lookup(net_iface_t *iface, uint32_t ip, uint8_t mac[NET_MAC_LEN])
{
    if (!iface || !mac)
        return false;
    net_arp_entry_t *e = arp_find(iface, ip);
    if (!e)
        return false;
    e->last_used = ++iface->arp_clock;
    copy_bytes(mac, e->mac, NET_MAC_LEN);
    return true;
}

static int arp_send(net_iface_t *iface, uint16_t op, const uint8_t *dst_mac,
                    const uint8_t *target_mac, uint32_t target_ip)
{
    uint8_t *a = eth_header(iface, dst_mac, NET_ETHERTYPE_ARP);
    wr16(a, 1U);
    wr16(a + 2, NET_ETHERTYPE_IPV4);
    a[4] = NET_MAC_LEN;
    a[5] = 4U;
    wr16(a + 6, op);
    copy_bytes(a + 8, iface->mac, NET_MAC_LEN);
    wr32(a + 14, iface->ip);
    copy_bytes(a + 18, target_mac, NET_MAC_LEN);
    wr32(a + 24, target_ip);
    return eth_send(iface, NET_ETH_HLEN + ARP_HLEN);
}

int net_arp_request(net_iface_t *iface, uint32_t ip)
{
    static const uint8_t unknown[NET_MAC_LEN] = {0};
    if (!iface || ip == 0U)
        return NET_ERR_ARG;
    return arp_send(iface, ARP_OP_REQUEST, broadcast_mac, unknown, ip);
}

static net_rx_kind_t arp_input(net_iface_t *iface, const uint8_t *a, size_t len)
{
    if (len < ARP_HLEN || rd16(a) != 1U || rd16(a + 2) != NET_ETHERTYPE_IPV4 ||
        a[4] != NET_MAC_LEN || a[5] != 4U)
        return NET_RX_DROPPED;
    const uint16_t op = rd16(a + 6);
    const uint8_t *sender_mac = a + 8;
    const uint32_t sender_ip = rd32(a + 14);
    const uint32_t target_ip = rd32(a + 24);
    if (op != ARP_OP_REQUEST && op != ARP_OP_REPLY)
        return NET_RX_DROPPED;
    /* RFC 826: refresh a known sender, learn it only when we are the target. */
    net_arp_entry_t *known = sender_ip ? arp_find(iface, sender_ip) : NULL;
    if (known)
        arp_store(iface, known, sender_ip, sender_mac);
    if (iface->ip == 0U || target_ip != iface->ip)
        return known ? NET_RX_ARP : NET_RX_IGNORED;
    if (!known && sender_ip)
        arp_store(iface, NULL, sender_ip, sender_mac);
    if (op == ARP_OP_REQUEST)
        (void)arp_send(iface, ARP_OP_REPLY, sender_mac, sender_mac, sender_ip);
    return NET_RX_ARP;
}

static bool next_hop_mac(net_iface_t *iface, uint32_t dst, uint8_t mac[NET_MAC_LEN])
{
    if (dst == 0xffffffffU || dst == (iface->ip | ~iface->netmask)) {
        copy_bytes(mac, broadcast_mac, NET_MAC_LEN);
        return true;
    }
    const uint32_t hop =
        ((dst ^ iface->ip) & iface->netmask) == 0U ? dst : iface->gateway;
    if (hop == 0U)
        return false;
    if (net_arp_lookup(iface, hop, mac))
        return true;
    if (iface->has_clock && iface->arp_pending_ip == hop &&
        (int32_t)(iface->now_ms - iface->arp_pending_ms) < (int32_t)NET_ARP_RETRY_MS)
        return false;
    iface->arp_pending_ip = hop;
    iface->arp_pending_ms = iface->now_ms;
    (void)net_arp_request(iface, hop);
    return false;
}

static uint8_t *ipv4_header(net_iface_t *iface, const uint8_t *dst_mac,
                            uint32_t dst, uint8_t proto, size_t payload_len)
{
    uint8_t *ip = eth_header(iface, dst_mac, NET_ETHERTYPE_IPV4);
    ip[0] = 0x45U;
    ip[1] = 0U;
    wr16(ip + 2, (uint16_t)(NET_IPV4_HLEN + payload_len));
    wr16(ip + 4, iface->ip_ident++);
    wr16(ip + 6, IP_FLAG_DF);
    ip[8] = IP_TTL;
    ip[9] = proto;
    wr16(ip + 10, 0U);
    wr32(ip + 12, iface->ip);
    wr32(ip + 16, dst);
    wr16(ip + 10, net_checksum(ip, NET_IPV4_HLEN));
    return ip + NET_IPV4_HLEN;
}

static int icmp_echo(net_iface_t *iface, const uint8_t *dst_mac, uint32_t dst,
                     uint8_t type, uint16_t ident, uint16_t seq,
                     const uint8_t *payload, size_t len)
{
    uint8_t *icmp = ipv4_header(iface, dst_mac, dst, NET_IP_PROTO_ICMP,
                                NET_ICMP_HLEN + len);
    icmp[0] = type;
    icmp[1] = 0U;
    wr16(icmp + 2, 0U);
    wr16(icmp + 4, ident);
    wr16(icmp + 6, seq);
    copy_bytes(icmp + NET_ICMP_HLEN, payload, len);
    wr16(icmp + 2, net_checksum(icmp, NET_ICMP_HLEN + len));
    return eth_send(iface, NET_ETH_HLEN + NET_IPV4_HLEN + NET_ICMP_HLEN + len);
}

static net_rx_kind_t icmp_input(net_iface_t *iface, const uint8_t *eth,
                                uint32_t src, bool unicast, const uint8_t *p,
                                size_t len)
{
    if (len < NET_ICMP_HLEN || len > NET_MTU - NET_IPV4_HLEN ||
        net_checksum(p, len) != 0U)
        return NET_RX_DROPPED;
    if (p[0] == ICMP_ECHO_REQUEST && p[1] == 0U) {
        if (!unicast)
            return NET_RX_IGNORED;
        (void)icmp_echo(iface, eth + 6, src, ICMP_ECHO_REPLY, rd16(p + 4),
                        rd16(p + 6), p + NET_ICMP_HLEN, len - NET_ICMP_HLEN);
        return NET_RX_ICMP_ECHO_REQUEST;
    }
    if (p[0] == ICMP_ECHO_REPLY && p[1] == 0U && unicast && src == iface->echo_target) {
        iface->echo_reply_ident = rd16(p + 4);
        iface->echo_reply_seq = rd16(p + 6);
        iface->echo_reply_seen = true;
        return NET_RX_ICMP_ECHO_REPLY;
    }
    return NET_RX_IGNORED;
}

static net_rx_kind_t udp_input(net_iface_t *iface, uint32_t src, uint32_t dst,
                               const uint8_t *p, size_t len)
{
    if (len < NET_UDP_HLEN)
        return NET_RX_DROPPED;
    const uint16_t ulen = rd16(p + 4);
    if (ulen < NET_UDP_HLEN || ulen > len)
        return NET_RX_DROPPED;
    if (rd16(p + 6) != 0U && udp_checksum(src, dst, p, ulen) != 0U)
        return NET_RX_DROPPED;
    const uint16_t dport = rd16(p + 2);
    for (unsigned i = 0; i < NET_UDP_BINDINGS; ++i) {
        const net_udp_binding_t *b = &iface->udp[i];
        if (b->handler && b->port == dport) {
            b->handler(b->ctx, iface, src, rd16(p), dport, p + NET_UDP_HLEN,
                       (size_t)ulen - NET_UDP_HLEN);
            return NET_RX_UDP;
        }
    }
    return NET_RX_IGNORED;
}

static net_rx_kind_t ipv4_input(net_iface_t *iface, const uint8_t *eth,
                                const uint8_t *ip, size_t len)
{
    if (len < NET_IPV4_HLEN || (ip[0] >> 4) != 4U)
        return NET_RX_DROPPED;
    const size_t ihl = (size_t)(ip[0] & 0x0fU) * 4U;
    const size_t total = rd16(ip + 2);
    if (ihl < NET_IPV4_HLEN || total < ihl || total > len ||
        net_checksum(ip, ihl) != 0U)
        return NET_RX_DROPPED;
    if (rd16(ip + 6) & IP_FRAGMENT_MASK)
        return NET_RX_DROPPED;
    const uint32_t src = rd32(ip + 12);
    const uint32_t dst = rd32(ip + 16);
    const bool unicast = iface->ip != 0U && dst == iface->ip;
    const bool broadcast =
        dst == 0xffffffffU || (iface->ip && dst == (iface->ip | ~iface->netmask));
    if (!unicast && !broadcast)
        return NET_RX_IGNORED;
    if (ip[9] == NET_IP_PROTO_ICMP)
        return icmp_input(iface, eth, src, unicast, ip + ihl, total - ihl);
    if (ip[9] == NET_IP_PROTO_UDP)
        return udp_input(iface, src, dst, ip + ihl, total - ihl);
    if (ip[9] == NET_IP_PROTO_TCP && unicast) {
        const uint8_t *seg = ip + ihl;
        const size_t seg_len = total - ihl;
        if (seg_len < 20U ||
            net_transport_checksum(src, dst, NET_IP_PROTO_TCP, seg, seg_len) != 0U)
            return NET_RX_DROPPED;
        if (!iface->tcp_input)
            return NET_RX_IGNORED;
        iface->tcp_input(iface->tcp_ctx, iface, src, seg, seg_len);
        return NET_RX_TCP;
    }
    return NET_RX_IGNORED;
}

net_rx_kind_t net_input(net_iface_t *iface, const uint8_t *frame, size_t len)
{
    if (!iface || !frame)
        return NET_RX_DROPPED;
    ++iface->rx_frames;
    net_rx_kind_t kind = NET_RX_DROPPED;
    if (len >= NET_ETH_HLEN) {
        if (!mac_equal(frame, iface->mac) && !mac_equal(frame, broadcast_mac)) {
            kind = NET_RX_IGNORED;
        } else {
            const uint16_t type = rd16(frame + 12);
            if (type == NET_ETHERTYPE_ARP)
                kind = arp_input(iface, frame + NET_ETH_HLEN, len - NET_ETH_HLEN);
            else if (type == NET_ETHERTYPE_IPV4)
                kind = ipv4_input(iface, frame, frame + NET_ETH_HLEN,
                                  len - NET_ETH_HLEN);
            else
                kind = NET_RX_IGNORED;
        }
    }
    if (kind == NET_RX_DROPPED)
        ++iface->rx_dropped;
    return kind;
}

bool net_udp_bind(net_iface_t *iface, uint16_t port, net_udp_handler_fn handler,
                  void *ctx)
{
    if (!iface || !handler || port == 0U)
        return false;
    net_udp_binding_t *free_slot = NULL;
    for (unsigned i = 0; i < NET_UDP_BINDINGS; ++i) {
        if (iface->udp[i].handler && iface->udp[i].port == port)
            return false;
        if (!iface->udp[i].handler && !free_slot)
            free_slot = &iface->udp[i];
    }
    if (!free_slot)
        return false;
    free_slot->port = port;
    free_slot->ctx = ctx;
    free_slot->handler = handler;
    return true;
}

bool net_udp_unbind(net_iface_t *iface, uint16_t port)
{
    if (!iface)
        return false;
    for (unsigned i = 0; i < NET_UDP_BINDINGS; ++i) {
        if (iface->udp[i].handler && iface->udp[i].port == port) {
            iface->udp[i].handler = NULL;
            iface->udp[i].ctx = NULL;
            iface->udp[i].port = 0U;
            return true;
        }
    }
    return false;
}

int net_udp_send(net_iface_t *iface, uint32_t dst_ip, uint16_t src_port,
                 uint16_t dst_port, const uint8_t *payload, size_t len)
{
    if (!iface || (iface->ip == 0U && dst_ip != NET_IPV4_BROADCAST) ||
        (!payload && len) || dst_port == 0U)
        return NET_ERR_ARG;
    if (len > NET_UDP_PAYLOAD_MAX)
        return NET_ERR_TOO_BIG;
    uint8_t mac[NET_MAC_LEN];
    if (!next_hop_mac(iface, dst_ip, mac))
        return NET_ERR_ARP_PENDING;
    const size_t ulen = NET_UDP_HLEN + len;
    uint8_t *udp = ipv4_header(iface, mac, dst_ip, NET_IP_PROTO_UDP, ulen);
    wr16(udp, src_port);
    wr16(udp + 2, dst_port);
    wr16(udp + 4, (uint16_t)ulen);
    wr16(udp + 6, 0U);
    copy_bytes(udp + NET_UDP_HLEN, payload, len);
    uint16_t sum = udp_checksum(iface->ip, dst_ip, udp, ulen);
    wr16(udp + 6, sum ? sum : 0xffffU);
    return eth_send(iface, NET_ETH_HLEN + NET_IPV4_HLEN + ulen);
}

int net_ipv4_send(net_iface_t *iface, uint32_t dst_ip, uint8_t proto,
                  const uint8_t *payload, size_t len)
{
    if (!iface || iface->ip == 0U || (!payload && len))
        return NET_ERR_ARG;
    if (len > NET_MTU - NET_IPV4_HLEN)
        return NET_ERR_TOO_BIG;
    uint8_t mac[NET_MAC_LEN];
    if (!next_hop_mac(iface, dst_ip, mac))
        return NET_ERR_ARP_PENDING;
    uint8_t *body = ipv4_header(iface, mac, dst_ip, proto, len);
    copy_bytes(body, payload, len);
    return eth_send(iface, NET_ETH_HLEN + NET_IPV4_HLEN + len);
}

int net_icmp_echo_send(net_iface_t *iface, uint32_t dst_ip, uint16_t ident,
                       uint16_t seq, const uint8_t *payload, size_t len)
{
    if (!iface || iface->ip == 0U || (!payload && len))
        return NET_ERR_ARG;
    if (len > NET_MTU - NET_IPV4_HLEN - NET_ICMP_HLEN)
        return NET_ERR_TOO_BIG;
    uint8_t mac[NET_MAC_LEN];
    if (!next_hop_mac(iface, dst_ip, mac))
        return NET_ERR_ARP_PENDING;
    iface->echo_reply_seen = false;
    iface->echo_target = dst_ip;
    return icmp_echo(iface, mac, dst_ip, ICMP_ECHO_REQUEST, ident, seq, payload,
                     len);
}

bool net_object_publish(net_iface_t *iface, const char *name)
{
    if (!iface)
        return false;
    native_object_t *obj = native_object_alloc(NATIVE_OBJ_KIND_NET_ADAPTER, name);
    if (!obj)
        return false;
    iface->object_id = obj->id;
    net_object_sync(iface);
    return true;
}

void net_object_sync(net_iface_t *iface)
{
    if (!iface)
        return;
    native_object_t *obj = native_object_get_by_id(iface->object_id);
    if (!obj || obj->kind != NATIVE_OBJ_KIND_NET_ADAPTER)
        return;
    native_obj_net_t *net = &obj->attr.net;
    copy_bytes(net->mac, iface->mac, NET_MAC_LEN);
    net->ipv4_address = iface->ip;
    net->ipv4_netmask = iface->netmask;
    net->mtu = NET_MTU;
    net->link_up = iface->link_up;
    net->rx_packets = iface->rx_frames;
    net->tx_packets = iface->tx_frames;
}
