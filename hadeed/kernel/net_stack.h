/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_NET_STACK_H
#define HADEED_KERNEL_NET_STACK_H

/*
 * IPv4 stack over Ethernet: ARP (table and replies), IPv4 receive and send,
 * ICMP echo, a UDP port dispatcher and a hook for TCP (tcp.c). DHCP (dhcp.c),
 * DNS (dns.c) and HTTP (http.c) sit on top. It owns no
 * hardware: a driver hands received frames to net_input(), which parses
 * them in place, and the stack sends through the driver's transmit
 * callback. All state lives in the caller-owned net_iface_t; nothing is
 * allocated. Addresses and ports are host byte order in the API.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_MAC_LEN 6U
#define NET_ETH_HLEN 14U
#define NET_ETH_MIN_FRAME 60U
#define NET_MTU 1500U
#define NET_FRAME_MAX (NET_ETH_HLEN + NET_MTU)
#define NET_IPV4_HLEN 20U
#define NET_UDP_HLEN 8U
#define NET_ICMP_HLEN 8U
#define NET_UDP_PAYLOAD_MAX (NET_MTU - NET_IPV4_HLEN - NET_UDP_HLEN)
#define NET_ARP_ENTRIES 16U
#define NET_UDP_BINDINGS 8U
#define NET_ARP_RETRY_MS 1000U   /* one request per target per second */

#define NET_ETHERTYPE_IPV4 0x0800U
#define NET_ETHERTYPE_ARP 0x0806U
#define NET_IP_PROTO_ICMP 1U
#define NET_IP_PROTO_UDP 17U
#define NET_IP_PROTO_TCP 6U
#define NET_IPV4_BROADCAST 0xffffffffU

#define NET_IPV4(a, b, c, d)                                                \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | \
     (uint32_t)(d))

typedef enum {
    NET_OK = 0,
    NET_ERR_ARG = -1,
    NET_ERR_TOO_BIG = -2,
    NET_ERR_ARP_PENDING = -3,
    NET_ERR_TX = -4
} net_status_t;

typedef enum {
    NET_RX_DROPPED = 0,
    NET_RX_IGNORED,
    NET_RX_ARP,
    NET_RX_ICMP_ECHO_REQUEST,
    NET_RX_ICMP_ECHO_REPLY,
    NET_RX_UDP,
    NET_RX_TCP
} net_rx_kind_t;

struct net_iface;

/* Sends one complete frame (at least NET_ETH_MIN_FRAME bytes). 0 = queued. */
typedef int (*net_transmit_fn)(void *ctx, const uint8_t *frame, size_t len);

typedef void (*net_udp_handler_fn)(void *ctx, struct net_iface *iface,
                                   uint32_t src_ip, uint16_t src_port,
                                   uint16_t dst_port, const uint8_t *payload,
                                   size_t len);

/* Receives one TCP segment (header and data) addressed to the interface. */
typedef void (*net_tcp_input_fn)(void *ctx, struct net_iface *iface,
                                 uint32_t src_ip, const uint8_t *segment,
                                 size_t len);

typedef struct {
    uint32_t ip;
    uint32_t last_used;
    uint8_t mac[NET_MAC_LEN];
    bool valid;
} net_arp_entry_t;

typedef struct {
    net_udp_handler_fn handler;
    void *ctx;
    uint16_t port;
} net_udp_binding_t;

typedef struct net_iface {
    uint8_t mac[NET_MAC_LEN];
    bool link_up;
    bool echo_reply_seen;
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns_server;     /* 0 until DHCP or the caller sets one */
    net_transmit_fn transmit;
    void *tx_ctx;
    net_arp_entry_t arp[NET_ARP_ENTRIES];
    net_udp_binding_t udp[NET_UDP_BINDINGS];
    net_tcp_input_fn tcp_input;
    void *tcp_ctx;
    uint64_t rx_frames;
    uint64_t tx_frames;
    uint64_t rx_dropped;
    uint64_t tx_errors;
    uint32_t arp_clock;
    uint32_t now_ms;          /* from net_set_time; 0 and unset by default */
    bool has_clock;
    uint32_t arp_pending_ip;  /* last target resolved through next_hop */
    uint32_t arp_pending_ms;
    uint32_t object_id;
    uint16_t ip_ident;
    uint32_t echo_target;     /* whom the last echo request asked */
    uint16_t echo_reply_ident;
    uint16_t echo_reply_seq;
    uint8_t tx_frame[NET_FRAME_MAX];
} net_iface_t;

bool net_iface_init(net_iface_t *iface, const uint8_t mac[NET_MAC_LEN],
                    uint32_t ip, uint32_t netmask, uint32_t gateway,
                    net_transmit_fn transmit, void *tx_ctx);

/* Parses one received frame in place and answers ARP and ICMP echo. */
net_rx_kind_t net_input(net_iface_t *iface, const uint8_t *frame, size_t len);

/* Gives the stack the time, which limits repeated ARP requests for a target
 * to one per NET_ARP_RETRY_MS. Without it every send to an unresolved
 * address asks again. */
void net_set_time(net_iface_t *iface, uint32_t now_ms);

bool net_arp_lookup(net_iface_t *iface, uint32_t ip, uint8_t mac[NET_MAC_LEN]);
int net_arp_request(net_iface_t *iface, uint32_t ip);

bool net_udp_bind(net_iface_t *iface, uint16_t port, net_udp_handler_fn handler,
                  void *ctx);
bool net_udp_unbind(net_iface_t *iface, uint16_t port);

/* NET_ERR_ARP_PENDING means an ARP request went out; retry once answered.
 * With no address yet, only the limited broadcast can be sent (for DHCP). */
int net_udp_send(net_iface_t *iface, uint32_t dst_ip, uint16_t src_port,
                 uint16_t dst_port, const uint8_t *payload, size_t len);
int net_icmp_echo_send(net_iface_t *iface, uint32_t dst_ip, uint16_t ident,
                       uint16_t seq, const uint8_t *payload, size_t len);

/* Sends payload as one IPv4 packet of protocol proto (no fragmentation). */
int net_ipv4_send(net_iface_t *iface, uint32_t dst_ip, uint8_t proto,
                  const uint8_t *payload, size_t len);

/* Internet checksum (RFC 1071) of data; 0 when data carries a valid sum. */
uint16_t net_checksum(const uint8_t *data, size_t len);
/* Checksum of a UDP or TCP segment with its IPv4 pseudo-header. */
uint16_t net_transport_checksum(uint32_t src, uint32_t dst, uint8_t proto,
                                const uint8_t *segment, size_t len);

/* Binds the interface to a NATIVE_OBJ_KIND_NET_ADAPTER object. */
bool net_object_publish(net_iface_t *iface, const char *name);
void net_object_sync(net_iface_t *iface);

#endif /* HADEED_KERNEL_NET_STACK_H */
