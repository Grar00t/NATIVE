/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "net_dev.h"
#include "tls.h"

#include "e1000.h"
#include "rtl8168.h"
#include "hw_io.h"
#include "virtio_net.h"

#define NET_STATIC_IP NET_IPV4(10, 0, 2, 15)
#define NET_STATIC_MASK NET_IPV4(255, 255, 255, 0)
#define NET_STATIC_GATEWAY NET_IPV4(10, 0, 2, 2)
#define SELF_TEST_POLLS 3000000U
#define SELF_TEST_ECHO_IDENT 0x4844U
#define PING_IDENT 0x4850U
#define DHCP_WAIT_MS 20000U        /* longer than the client's 1+2+4+8 s of tries */
#define RELEASE_ARP_MS 1000U
#define DNS_WAIT_MS 15000U
#define HTTP_WAIT_MS (HTTP_TIMEOUT_MS + 1000U)
/* Test-only forwarders that the net-stack-boot target sets up with QEMU
 * guestfwd on the isolated user network: DNS over TCP and HTTP. */
#define STACK_TEST_FORWARDER NET_IPV4(10, 0, 2, 100)
#define STACK_TEST_NAME "hadeed.lan"
#define STACK_TEST_PATH "/hello.txt"
#define STACK_TEST_BODY "hello from the guestfwd responder\n"

static net_iface_t g_iface;
static const net_driver_t *g_driver;
static uint32_t (*g_clock)(void);
static dhcp_client_t g_dhcp;
static tcp_stack_t g_tcp;
static dns_query_t g_dns;
static http_get_t g_http;

static uint32_t now_ms(void) { return g_clock ? g_clock() : 0U; }

/* A per-boot seed for the DHCP transaction id and TCP initial sequence
 * numbers (RFC 6528 asks for unpredictable ones): the TSC and the MAC. */
static uint32_t boot_seed(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    uint32_t seed = lo ^ (hi * 2654435761U);
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) seed = seed * 31U + g_iface.mac[i];
    return seed;
}

/* For DNS ids and ports: the time stamp counter at each call, mixed into what
 * came before (the SplitMix64 finalizer). Not a cryptographic generator. */
static uint32_t next_random(void)
{
    static uint64_t state;
    state += ((uint64_t)boot_seed() << 32 | boot_seed()) ^ 0x9e3779b97f4a7c15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return (uint32_t)((z ^ (z >> 31)) >> 16);
}

static void debug_mac(const uint8_t *mac)
{
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) {
        char s[4] = {hex[mac[i] >> 4], hex[mac[i] & 15U], i + 1U < NET_MAC_LEN ? ':' : '\0', '\0'};
        hw_debug_str(s);
    }
}

static void debug_ipv4(uint32_t ip)
{
    for (int shift = 24; shift >= 0; shift -= 8) {
        hw_debug_dec((ip >> shift) & 0xffU);
        if (shift)
            hw_debug_str(".");
    }
}

int net_dev_probe(void)
{
    static struct pci_device devs[64];
    const int n = pci_scan(pci_cfg_read32, 0, devs, 64);
    const int stored = n < 0 ? 0 : (n < 64 ? n : 64);
    uint8_t mac[NET_MAC_LEN];
    for (int i = 0; i < stored && !g_driver; ++i) {
        const struct pci_device *d = &devs[i];
        int rc = -1;
        if (d->vendor == PCI_VENDOR_INTEL && d->device == PCI_DEVICE_E1000) {
            rc = e1000_init(d, mac);
            if (rc == 0)
                g_driver = &e1000_driver;
        } else if (d->vendor == PCI_VENDOR_VIRTIO &&
                   d->device == PCI_DEVICE_VIRTIO_NET_LEGACY) {
            rc = virtio_net_init(d, mac);
            if (rc == 0)
                g_driver = &virtio_net_driver;
        } else if (d->vendor == PCI_VENDOR_VIRTIO &&
                   d->device == PCI_DEVICE_VIRTIO_NET_MODERN) {
            rc = virtio_net_modern_init(d, mac);
            if (rc == 0)
                g_driver = &virtio_net_modern_driver;
        } else if (d->vendor == PCI_VENDOR_REALTEK && d->device == PCI_DEVICE_RTL8168) {
            rc = rtl8168_init(d, mac);
            if (rc == 0)
                g_driver = &rtl8168_driver;
        } else {
            continue;
        }
        if (rc != 0) {
            hw_debug_str("NET_INIT_FAIL id=");
            hw_debug_hex(d->vendor, 4);
            hw_debug_str(":");
            hw_debug_hex(d->device, 4);
            hw_debug_str(" rc=");
            hw_debug_dec((uint64_t)(-rc));
            hw_debug_str("\n");
        }
    }
    if (!g_driver) {
        hw_debug_str("NET_NONE\n");
        return -1;
    }
    (void)net_iface_init(&g_iface, mac, 0U, 0U, 0U, g_driver->transmit, 0);
    tcp_init(&g_tcp, &g_iface, boot_seed());
    g_iface.link_up = g_driver->link_up();
    (void)net_object_publish(&g_iface, "net0");
    hw_debug_str("NET_UP driver=");
    hw_debug_str(g_driver->name);
    hw_debug_str(" mac=");
    debug_mac(g_iface.mac);
    hw_debug_str(g_iface.link_up ? " link=up\n" : " link=down\n");
    return 0;
}

void net_dev_set_clock(uint32_t (*clock)(void))
{
    g_clock = clock;
}

void net_dev_poll(void)
{
    if (!g_driver)
        return;
    const uint32_t now = now_ms();
    const uint64_t rx = g_iface.rx_frames, tx = g_iface.tx_frames;
    const uint32_t ip = g_iface.ip;
    /* A card needs seconds after its reset to agree on a speed, and cables
     * come and go. */
    const bool link = g_driver->link_up();
    const bool link_changed = link != g_iface.link_up;
    g_iface.link_up = link;
    if (link_changed)
        hw_debug_str(link ? "NET_LINK up\n" : "NET_LINK down\n");
    net_set_time(&g_iface, now);
    (void)g_driver->poll(&g_iface);
    dhcp_tick(&g_dhcp, &g_iface, now);
    tcp_tick(&g_tcp, now);
    dns_tick(&g_dns, &g_iface, now);
    http_get_tick(&g_http, now);
    if (g_iface.rx_frames != rx || g_iface.tx_frames != tx || g_iface.ip != ip ||
        link_changed)
        net_object_sync(&g_iface);
}

net_iface_t *net_dev_iface(void)
{
    return g_driver ? &g_iface : NULL;
}

const char *net_dev_driver_name(void)
{
    return g_driver ? g_driver->name : "none";
}

const dhcp_client_t *net_dev_dhcp_client(void)
{
    return &g_dhcp;
}

tcp_stack_t *net_dev_tcp(void)
{
    return g_driver ? &g_tcp : NULL;
}

/* Polls until done() holds or ms pass. False on timeout or with no clock. */
static bool wait_for(bool (*done)(void), uint32_t ms)
{
    if (!g_clock)
        return done();
    const uint32_t start = now_ms();
    while (!done()) {
        if (now_ms() - start >= ms)
            return false;
        net_dev_poll();
        __asm__ volatile ("pause");
    }
    return true;
}

static bool dhcp_settled(void)
{
    return g_dhcp.state == DHCP_BOUND || g_dhcp.state == DHCP_FAILED;
}

int net_dev_dhcp(void)
{
    if (!g_driver || !dhcp_start(&g_dhcp, &g_iface, boot_seed(), now_ms()))
        return -1;
    (void)wait_for(dhcp_settled, DHCP_WAIT_MS);
    net_object_sync(&g_iface);
    return g_dhcp.state == DHCP_BOUND ? 0 : -1;
}

bool net_dev_release(void)
{
    if (!g_driver)
        return false;
    /* The release is one datagram: learn the server's address first. */
    if (g_dhcp.server_id)
        (void)net_dev_ping(g_dhcp.server_id, 1U, RELEASE_ARP_MS);
    const bool told = dhcp_stop(&g_dhcp, &g_iface);
    net_object_sync(&g_iface);
    return told;
}

static bool dns_settled(void)
{
    return g_dns.status != DNS_PENDING;
}

dns_failure_t net_dev_resolve(const char *name, bool over_tcp, uint32_t *ip)
{
    if (!name || !ip)
        return DNS_FAIL_NAME;
    if (dns_parse_ipv4(name, ip))
        return DNS_FAIL_NONE;
    if (!g_driver)
        return DNS_FAIL_NO_SERVER;
    if (!dns_start(&g_dns, &g_iface, &g_tcp, name, next_random(), over_tcp, now_ms()))
        return g_dns.failure;
    if (!wait_for(dns_settled, DNS_WAIT_MS))
        dns_cancel(&g_dns, &g_iface);
    if (g_dns.status != DNS_DONE)
        return g_dns.status == DNS_FAILED ? g_dns.failure : DNS_FAIL_TIMEOUT;
    *ip = g_dns.address;
    return DNS_FAIL_NONE;
}

static uint16_t g_ping_seq;

static bool ping_answered(void)
{
    return g_iface.echo_reply_seen && g_iface.echo_reply_ident == PING_IDENT &&
           g_iface.echo_reply_seq == g_ping_seq;
}

int net_dev_ping(uint32_t ip, uint16_t seq, uint32_t timeout_ms)
{
    static const uint8_t payload[] = {'h', 'a', 'd', 'e', 'e', 'd'};
    if (!g_driver || !g_iface.ip)
        return -1;
    g_ping_seq = seq;
    const uint32_t start = now_ms();
    /* The first send may only start ARP; try again until the deadline. */
    int rc;
    while ((rc = net_icmp_echo_send(&g_iface, ip, PING_IDENT, seq, payload, sizeof payload)) ==
           NET_ERR_ARP_PENDING) {
        if (now_ms() - start >= timeout_ms)
            return -1;
        net_dev_poll();
    }
    if (rc != NET_OK)
        return -1;
    const uint32_t elapsed = now_ms() - start;
    if (elapsed >= timeout_ms)
        return -1;
    const uint32_t left = timeout_ms - elapsed;
    if (!wait_for(ping_answered, left))
        return -1;
    return (int)(now_ms() - start);
}

static bool http_settled(void)
{
    return g_http.state != HTTP_CONNECTING && g_http.state != HTTP_EXCHANGING;
}

http_failure_t net_dev_fetch(uint32_t ip, uint16_t port, const char *host, const char *path,
                             uint8_t *body, size_t cap, const http_response_t **response)
{
    if (!g_driver || !g_iface.ip)
        return HTTP_FAIL_CONNECT;
    if (!http_get_start(&g_http, &g_tcp, ip, port, host, path, body, cap, now_ms()))
        return g_http.failure;
    if (!wait_for(http_settled, HTTP_WAIT_MS))
        http_get_cancel(&g_http);
    if (response)
        *response = &g_http.response;
    return g_http.state == HTTP_DONE ? HTTP_FAIL_NONE : g_http.failure;
}

int net_dev_https_get(uint32_t ip, uint16_t port, const char *host, const char *path,
                      uint8_t *body, size_t cap, size_t *out_len, uint32_t *out_status)
{
    if (!g_driver || !g_iface.ip) return -1;
    return tls_https_get(&g_tcp, net_dev_poll, now_ms, ip, port ? port : 443U,
                         host, path, body, cap, out_len, out_status);
}

int net_dev_self_test(void)
{
    if (!g_driver) {
        hw_debug_str("NET_SELF_TEST=FAIL no-device\n");
        return -1;
    }
    g_iface.ip = NET_STATIC_IP;
    g_iface.netmask = NET_STATIC_MASK;
    g_iface.gateway = NET_STATIC_GATEWAY;
    uint8_t gw_mac[NET_MAC_LEN];
    bool resolved = false;
    for (unsigned attempt = 0; attempt < 3U && !resolved; ++attempt) {
        (void)net_arp_request(&g_iface, g_iface.gateway);
        for (uint32_t i = 0; i < SELF_TEST_POLLS && !resolved; ++i) {
            net_dev_poll();
            resolved = net_arp_lookup(&g_iface, g_iface.gateway, gw_mac);
            if (!resolved && (i & 255U) == 0U)
                hw_io_delay();
        }
    }
    if (!resolved) {
        hw_debug_str("NET_SELF_TEST=FAIL arp-timeout\n");
        return -2;
    }
    hw_debug_str("NET_ARP_GATEWAY mac=");
    debug_mac(gw_mac);
    hw_debug_str("\n");

    static const uint8_t payload[] = {'H', 'A', 'D', 'E', 'E', 'D', '-', 'P', 'I', 'N', 'G'};
    bool answered = false;
    for (uint16_t seq = 1; seq <= 3U && !answered; ++seq) {
        if (net_icmp_echo_send(&g_iface, g_iface.gateway, SELF_TEST_ECHO_IDENT, seq,
                               payload, sizeof payload) != NET_OK)
            continue;
        for (uint32_t i = 0; i < SELF_TEST_POLLS && !answered; ++i) {
            net_dev_poll();
            answered = g_iface.echo_reply_seen &&
                       g_iface.echo_reply_ident == SELF_TEST_ECHO_IDENT &&
                       g_iface.echo_reply_seq == seq;
            if (!answered && (i & 255U) == 0U)
                hw_io_delay();
        }
    }
    if (!answered) {
        hw_debug_str("NET_SELF_TEST=FAIL icmp-timeout\n");
        return -3;
    }
    hw_debug_str("NET_ICMP_GATEWAY seq_ok rx=");
    hw_debug_dec(g_iface.rx_frames);
    hw_debug_str(" tx=");
    hw_debug_dec(g_iface.tx_frames);
    hw_debug_str("\nNET_SELF_TEST=PASS\n");
    return 0;
}

int net_dev_stack_test(void)
{
    static uint8_t body[256];
    if (!g_driver || !g_clock) {
        hw_debug_str("NET_STACK_TEST=FAIL no-device-or-clock\n");
        return -1;
    }
    if (net_dev_dhcp() != 0) {
        hw_debug_str("NET_STACK_TEST=FAIL dhcp state=");
        hw_debug_str(dhcp_state_name(g_dhcp.state));
        hw_debug_str("\n");
        return -2;
    }
    hw_debug_str("NET_DHCP_BOUND ip=");
    debug_ipv4(g_iface.ip);
    hw_debug_str(" gateway=");
    debug_ipv4(g_iface.gateway);
    hw_debug_str(" dns=");
    debug_ipv4(g_iface.dns_server);
    hw_debug_str(" server=");
    debug_ipv4(g_dhcp.server_id);
    hw_debug_str(" lease_s=");
    hw_debug_dec(g_dhcp.lease_s);
    hw_debug_str("\n");
    /* A restricted QEMU network leases no gateway or DNS server, so the
     * on-link DHCP server is the host that is pinged. */
    const int rtt = net_dev_ping(g_dhcp.server_id, 1U, 3000U);
    if (rtt < 0) {
        hw_debug_str("NET_STACK_TEST=FAIL ping\n");
        return -3;
    }
    hw_debug_str("NET_PING_SERVER ms=");
    hw_debug_dec((uint64_t)rtt);
    hw_debug_str("\n");
    /* The DHCP server's resolver is not used: it would forward the query
     * off the machine. The test resolver is the guestfwd one, over TCP. */
    g_iface.dns_server = STACK_TEST_FORWARDER;
    uint32_t ip = 0U;
    const dns_failure_t why = net_dev_resolve(STACK_TEST_NAME, true, &ip);
    if (why != DNS_FAIL_NONE || ip != STACK_TEST_FORWARDER) {
        hw_debug_str("NET_STACK_TEST=FAIL dns ");
        hw_debug_str(dns_failure_text(why));
        hw_debug_str("\n");
        return -4;
    }
    hw_debug_str("NET_DNS name=" STACK_TEST_NAME " ip=");
    debug_ipv4(ip);
    hw_debug_str(" transport=tcp\n");
    const http_response_t *r = NULL;
    const http_failure_t hf =
        net_dev_fetch(ip, HTTP_PORT, STACK_TEST_NAME, STACK_TEST_PATH, body, sizeof body, &r);
    static const char want[] = STACK_TEST_BODY;
    bool same = r && r->body_len == sizeof want - 1U;
    for (size_t i = 0; same && i < sizeof want - 1U; ++i)
        same = body[i] == (uint8_t)want[i];
    if (hf != HTTP_FAIL_NONE || !r || r->status != 200 || !same) {
        hw_debug_str("NET_STACK_TEST=FAIL http ");
        hw_debug_str(http_failure_text(hf));
        hw_debug_str("\n");
        return -5;
    }
    hw_debug_str("NET_HTTP status=");
    hw_debug_dec((uint64_t)r->status);
    hw_debug_str(" bytes=");
    hw_debug_dec(r->body_len);
    hw_debug_str("\n");
    net_dev_release();
    hw_debug_str("NET_STACK_TEST=PASS\n");
    return 0;
}
