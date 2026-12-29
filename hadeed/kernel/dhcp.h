/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_DHCP_H
#define HADEED_KERNEL_DHCP_H

/*
 * DHCPv4 client (RFC 2131, options from RFC 2132). It runs only when the
 * caller starts it: discover, request, bind, renew at half the lease, and
 * release the address when the lease ends. The binding sets the interface's
 * address, netmask, gateway and DNS server. Time is caller-supplied
 * milliseconds, so the client is driven by dhcp_tick() and net_input().
 */

#include <stdbool.h>
#include <stdint.h>

#include "net_stack.h"

#define DHCP_CLIENT_PORT 68U
#define DHCP_SERVER_PORT 67U
#define DHCP_RETRIES 4U            /* transmissions per phase */
#define DHCP_FIRST_TIMEOUT_MS 1000U /* doubled after each try (RFC 2131 4.1) */

typedef enum {
    DHCP_IDLE = 0,
    DHCP_SELECTING,   /* DISCOVER sent, waiting for an OFFER */
    DHCP_REQUESTING,  /* REQUEST sent, waiting for an ACK */
    DHCP_BOUND,
    DHCP_RENEWING,    /* unicast REQUEST to the server after T1 */
    DHCP_FAILED
} dhcp_state_t;

typedef struct {
    dhcp_state_t state;
    uint32_t xid;
    uint32_t offered_ip;
    uint32_t server_id;
    uint32_t netmask;
    uint32_t router;
    uint32_t dns;
    uint32_t lease_s;
    uint32_t bound_ms;      /* when the current lease started */
    uint32_t next_tx_ms;
    uint32_t timeout_ms;
    unsigned tries;
    bool nak_seen;
} dhcp_client_t;

/* Clears the interface address and sends a DISCOVER. */
bool dhcp_start(dhcp_client_t *c, net_iface_t *iface, uint32_t xid, uint32_t now_ms);
/* Retransmits, renews and expires on time. */
void dhcp_tick(dhcp_client_t *c, net_iface_t *iface, uint32_t now_ms);
/* Sends a RELEASE when bound and clears the interface address. */
/* True when the server was told; the address is gone either way. */
bool dhcp_stop(dhcp_client_t *c, net_iface_t *iface);
const char *dhcp_state_name(dhcp_state_t state);

/* Message builder and parser, exposed for the host test. */
#define DHCP_MSG_MIN 300U   /* BOOTP minimum (RFC 1542 2.1) */
#define DHCP_MSG_MAX 576U   /* what a client must accept (RFC 2131 2) */
enum {
    DHCP_DISCOVER = 1, DHCP_OFFER = 2, DHCP_REQUEST = 3, DHCP_DECLINE = 4,
    DHCP_ACK = 5, DHCP_NAK = 6, DHCP_RELEASE = 7
};
typedef struct {
    uint8_t type;
    uint32_t xid;
    uint32_t yiaddr;
    uint32_t server_id;
    uint32_t netmask;
    uint32_t router;
    uint32_t dns;
    uint32_t lease_s;
    uint8_t chaddr[NET_MAC_LEN];
} dhcp_message_t;
/* 0 when msg is a well-formed BOOTREPLY carrying a DHCP message type. */
int dhcp_parse(const uint8_t *msg, size_t len, dhcp_message_t *out);

#endif
