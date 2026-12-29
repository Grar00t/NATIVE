/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_NET_DEV_H
#define HADEED_KERNEL_NET_DEV_H

/*
 * Network card layer. Probes PCI for an Intel 82540EM (e1000) or a legacy
 * VirtIO network device, brings it up with polled, statically sized
 * descriptor rings, and binds it to one net_iface_t together with the DHCP
 * client, TCP, the DNS resolver and an HTTP client. The interface starts
 * with no address and sends nothing until a caller asks: net_dev_dhcp()
 * (the terminal's dhcp command) or the QEMU-only self tests.
 */

#include <stdbool.h>
#include <stdint.h>

#include "dhcp.h"
#include "dma.h"
#include "dns.h"
#include "http.h"
#include "net_stack.h"
#include "pci.h"
#include "tcp.h"

#define PCI_VENDOR_INTEL 0x8086U
#define PCI_DEVICE_E1000 0x100eU
#define PCI_VENDOR_VIRTIO 0x1af4U
#define PCI_DEVICE_VIRTIO_NET_LEGACY 0x1000U
#define PCI_DEVICE_VIRTIO_NET_MODERN 0x1041U
#define VIRTIO_SUBSYSTEM_NET 1U

#define NET_RING_BUFFER_BYTES 2048U

/* One DMA ring: descriptors plus one fixed-size buffer per descriptor. */
typedef struct {
    volatile void *desc;
    uint8_t *buffers;
    uint64_t desc_phys;
    uint64_t buffers_phys;
    uint16_t count;
    uint16_t next;
    uint16_t in_flight;
} net_ring_buf_t;

typedef struct {
    const char *name;
    int (*poll)(net_iface_t *iface);
    int (*transmit)(void *ctx, const uint8_t *frame, size_t len);
    bool (*link_up)(void);
} net_driver_t;

/* Millisecond clock for timeouts; needs interrupts on. Set before probing. */
void net_dev_set_clock(uint32_t (*now_ms)(void));
int net_dev_probe(void);
/* Receives frames and runs every protocol timer. */
void net_dev_poll(void);
net_iface_t *net_dev_iface(void);
const char *net_dev_driver_name(void);
const dhcp_client_t *net_dev_dhcp_client(void);
tcp_stack_t *net_dev_tcp(void);

/* The calls below wait, polling, until done or out of time. */
/* Leases an address. 0 when bound. */
int net_dev_dhcp(void);
/* Releases the lease and clears the address. */
/* True when the server was told that the address is free again. */
bool net_dev_release(void);
/* An IPv4 literal or a DNS name. DNS_FAIL_NONE with *ip set. */
dns_failure_t net_dev_resolve(const char *name, bool over_tcp, uint32_t *ip);
/* Sends one echo request; its round trip in ms, or -1 when unanswered. */
int net_dev_ping(uint32_t ip, uint16_t seq, uint32_t timeout_ms);
/* GET path from host:port into body. HTTP_FAIL_NONE with *response set. */
http_failure_t net_dev_fetch(uint32_t ip, uint16_t port, const char *host, const char *path,
                             uint8_t *body, size_t cap, const http_response_t **response);
/* HTTPS GET over BearSSL TLS 1.2. 0 on success, negative on error. */
int net_dev_https_get(uint32_t ip, uint16_t port, const char *host, const char *path,
                      uint8_t *body, size_t cap, size_t *out_len, uint32_t *out_status);

/* QEMU user network checks, run only when fw_cfg asks. */
/* Static address, ARP and ping to the gateway. 0 when both answer. */
int net_dev_self_test(void);
/* DHCP, DNS over TCP and an HTTP GET against the test's forwarders. */
int net_dev_stack_test(void);

#endif /* HADEED_KERNEL_NET_DEV_H */
