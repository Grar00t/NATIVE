/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "net_dev.h"

#include "e1000.h"
#include "hw_io.h"
#include "virtio_net.h"

#define NET_STATIC_IP NET_IPV4(10, 0, 2, 15)
#define NET_STATIC_MASK NET_IPV4(255, 255, 255, 0)
#define NET_STATIC_GATEWAY NET_IPV4(10, 0, 2, 2)
#define SELF_TEST_POLLS 3000000U
#define SELF_TEST_ECHO_IDENT 0x4844U

static net_iface_t g_iface;
static const net_driver_t *g_driver;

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
    struct pci_device devs[32];
    const int n = pci_scan(pci_cfg_read32, 0, devs, 32);
    const int stored = n < 0 ? 0 : (n < 32 ? n : 32);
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
    (void)net_iface_init(&g_iface, mac, NET_STATIC_IP, NET_STATIC_MASK,
                         NET_STATIC_GATEWAY, g_driver->transmit, 0);
    g_iface.link_up = g_driver->link_up();
    (void)net_object_publish(&g_iface, "net0");
    hw_debug_str("NET_UP driver=");
    hw_debug_str(g_driver->name);
    hw_debug_str(" mac=");
    debug_mac(g_iface.mac);
    hw_debug_str(" ip=");
    debug_ipv4(g_iface.ip);
    hw_debug_str(g_iface.link_up ? " link=up\n" : " link=down\n");
    return 0;
}

void net_dev_poll(void)
{
    if (!g_driver)
        return;
    const uint64_t rx = g_iface.rx_frames, tx = g_iface.tx_frames;
    (void)g_driver->poll(&g_iface);
    if (g_iface.rx_frames != rx || g_iface.tx_frames != tx)
        net_object_sync(&g_iface);
}

net_iface_t *net_dev_iface(void)
{
    return g_driver ? &g_iface : NULL;
}

int net_dev_self_test(void)
{
    if (!g_driver) {
        hw_debug_str("NET_SELF_TEST=FAIL no-device\n");
        return -1;
    }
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
