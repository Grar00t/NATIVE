/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
/*
 * Deterministic harness for the native object pool, UAX #9 LTR isolation
 * and olive.c -> VBE pixel conversion. Freestanding builds write to the
 * QEMU ISA debug console (port 0xe9). Building with
 * -DHADEED_HARNESS_HOSTED and linking kernel/native_object.c gives a host
 * executable that prints the same lines and exits with the failure count.
 * Building with -DHADEED_HARNESS_COMPAT (the desktop kernel does) adds the
 * PE32+ loader self-test and the SysV -> Microsoft x64 trampoline checks,
 * which need compat/ linked in.
 */
#include "audio_ring.h"
#include "bidi_isolate.h"
#include "native_object.h"
#include "net_stack.h"
#include "olive_vbe_bridge.h"

#ifdef HADEED_HARNESS_HOSTED
#include <stdio.h>
static void harness_putc(char c)
{
    putchar((unsigned char)c);
}
#else
#define HARNESS_DEBUG_PORT 0xe9U
static void harness_putc(char c)
{
    __asm__ volatile("outb %0, %1"
                     :
                     : "a"((uint8_t)c), "Nd"((uint16_t)HARNESS_DEBUG_PORT));
}
#endif

static uint32_t g_harness_failures;

static void harness_puts(const char *s)
{
    while (*s)
        harness_putc(*s++);
}

static void harness_check(bool ok, const char *name)
{
    harness_puts(ok ? "[HARNESS PASS] " : "[HARNESS FAIL] ");
    harness_puts(name);
    harness_putc('\n');
    if (!ok)
        ++g_harness_failures;
}

static bool bytes_equal(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static void test_object_pool(void)
{
    native_object_system_init();
    harness_check(native_object_live_count() == 0U, "OBJECT_INIT_EMPTY");

    native_object_t *file = native_object_alloc(NATIVE_OBJ_KIND_FILE, "KERNEL.BIN");
    harness_check(file && file->id != 0U && file->kind == NATIVE_OBJ_KIND_FILE &&
                      bytes_equal(file->name, "KERNEL.BIN", 11U),
                  "OBJECT_ALLOC_FILE");
    if (!file)
        return;
    file->attr.file.size_bytes = 229376U;
    file->attr.file.drive_letter = 'C';
    const uint32_t file_id = file->id;

    native_object_t *found = native_object_get_by_id(file_id);
    harness_check(found == file && found->attr.file.size_bytes == 229376U &&
                      found->attr.file.drive_letter == 'C',
                  "OBJECT_GET_BY_ID");

    native_object_t *nic = native_object_alloc(NATIVE_OBJ_KIND_NET_ADAPTER, "adapter0");
    harness_check(nic && nic != file && nic->id != file_id &&
                      native_object_live_count() == 2U,
                  "OBJECT_ALLOC_SECOND");

    harness_check(native_object_alloc(NATIVE_OBJ_KIND_FREE, "x") == NULL &&
                      native_object_alloc(NATIVE_OBJ_KIND_COUNT, "x") == NULL,
                  "OBJECT_REJECT_BAD_KIND");

    harness_check(native_object_free(file) && !native_object_free(file) &&
                      native_object_get_by_id(file_id) == NULL,
                  "OBJECT_FREE_INVALIDATES_ID");

    native_object_t *reused = native_object_alloc(NATIVE_OBJ_KIND_WINDOW, "shell");
    harness_check(reused == file && reused->id != file_id &&
                      native_object_get_by_id(file_id) == NULL &&
                      reused->attr.window.width == 0,
                  "OBJECT_SLOT_REUSE_NEW_GENERATION");

    harness_check(native_object_get_by_id(0U) == NULL &&
                      native_object_get_by_id(NATIVE_OBJ_POOL_SIZE + 1U) == NULL,
                  "OBJECT_GET_REJECTS_BAD_ID");

    uint32_t filled = native_object_live_count();
    while (native_object_alloc(NATIVE_OBJ_KIND_DEVICE, "dev"))
        ++filled;
    harness_check(filled == NATIVE_OBJ_POOL_SIZE &&
                      native_object_live_count() == NATIVE_OBJ_POOL_SIZE,
                  "OBJECT_POOL_EXHAUSTION");

    char long_name[NATIVE_OBJ_NAME_MAX + 16U];
    for (size_t i = 0; i < sizeof long_name - 1U; ++i)
        long_name[i] = 'A';
    long_name[sizeof long_name - 1U] = '\0';
    native_object_system_init();
    native_object_t *trunc = native_object_alloc(NATIVE_OBJ_KIND_ERROR, long_name);
    harness_check(trunc && trunc->name[NATIVE_OBJ_NAME_MAX - 1U] == '\0' &&
                      trunc->name[NATIVE_OBJ_NAME_MAX - 2U] == 'A',
                  "OBJECT_NAME_TRUNCATED");
}

static void test_bidi_isolation(void)
{
    static const char expect_drive[] = UTF8_LRI "C:\\" UTF8_PDI;
    char buf[32];
    size_t n = bidi_isolate_ltr_token("C:\\", buf, sizeof buf);
    harness_check(n == sizeof expect_drive - 1U &&
                      bytes_equal(buf, expect_drive, sizeof expect_drive),
                  "BIDI_LTR_DRIVE");

    static const char expect_hex[] = UTF8_LTR_LITERAL("0x5A4D");
    n = bidi_isolate_ltr_token("0x5A4D", buf, sizeof buf);
    harness_check(n == 12U && bytes_equal(buf, expect_hex, sizeof expect_hex),
                  "BIDI_LTR_HEX");

    n = bidi_isolate_ltr_token("HADEED:\\>", buf, sizeof buf);
    harness_check(n == 15U && buf[0] == '\xE2' && buf[1] == '\x81' &&
                      buf[2] == '\xA6' && buf[12] == '\xE2' &&
                      buf[13] == '\x81' && buf[14] == '\xA9' && buf[15] == '\0',
                  "BIDI_LTR_PROMPT");

    char exact[11];
    n = bidi_isolate_ltr_token("MiB", exact, sizeof exact);
    harness_check(n == 9U && exact[9] == '\0', "BIDI_LTR_EXACT_FIT");

    char small[9];
    small[0] = 'Z';
    n = bidi_isolate_ltr_token("KERNEL.BIN", small, sizeof small);
    harness_check(n == 0U && small[0] == '\0', "BIDI_LTR_REJECT_OVERFLOW");

    n = bidi_isolate_ltr_token("", buf, sizeof buf);
    harness_check(n == 6U && bytes_equal(buf, UTF8_LRI UTF8_PDI, 7U),
                  "BIDI_LTR_EMPTY");

    harness_check(bidi_isolate_ltr_token(NULL, buf, sizeof buf) == 0U &&
                      buf[0] == '\0' &&
                      bidi_isolate_ltr_token("x", NULL, 8U) == 0U,
                  "BIDI_LTR_NULL_ARGS");
}

static void test_pixel_bridge(void)
{
    harness_check(olive_abgr_to_vbe_xrgb(0xFF112233U) == 0x00332211U,
                  "PIXEL_ABGR_TO_XRGB");
    harness_check(olive_abgr_to_vbe_xrgb(0xFF0000FFU) == 0x00FF0000U &&
                      olive_abgr_to_vbe_xrgb(0xFFFF0000U) == 0x000000FFU &&
                      olive_abgr_to_vbe_xrgb(0x8000FF00U) == 0x0000FF00U,
                  "PIXEL_PRIMARIES_KEEP_COLOUR");

    enum { CW = 4, CH = 3, CS = 5, FW = 6, FH = 4, FS = 8 };
    uint32_t canvas[CS * CH];
    uint32_t fb[FS * FH];
    for (uint32_t i = 0; i < CS * CH; ++i)
        canvas[i] = 0xFF000000U | (i + 1U);
    for (uint32_t i = 0; i < FS * FH; ++i)
        fb[i] = 0xDEADBEEFU;

    uint32_t w = blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb,
                                                      FW, FH, FS, 1, 1);
    harness_check(w == CW * CH && fb[1 * FS + 1] == (1U << 16) &&
                      fb[3 * FS + 4] == ((uint32_t)(2 * CS + 3 + 1) << 16) &&
                      fb[0] == 0xDEADBEEFU && fb[1 * FS + 5] == 0xDEADBEEFU,
                  "BLIT_PLACED");

    for (uint32_t i = 0; i < FS * FH; ++i)
        fb[i] = 0xDEADBEEFU;
    w = blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb, FW, FH,
                                             FS, 4, -1);
    harness_check(w == 2U * 2U && fb[0 * FS + 4] == ((uint32_t)(CS + 1) << 16) &&
                      fb[1 * FS + 5] == ((uint32_t)(2 * CS + 2) << 16) &&
                      fb[0 * FS + 6] == 0xDEADBEEFU && fb[2 * FS + 4] == 0xDEADBEEFU,
                  "BLIT_CLIPPED");

    harness_check(blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb,
                                                       FW, FH, FS, FW, 0) == 0U &&
                      blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CS, fb,
                                                           FW, FH, FS, -CW, 0) == 0U &&
                      blit_olive_canvas_to_vbe_framebuffer(canvas, CW, CH, CW - 1U,
                                                           fb, FW, FH, FS, 0, 0) == 0U &&
                      blit_olive_canvas_to_vbe_framebuffer(NULL, CW, CH, CS, fb,
                                                           FW, FH, FS, 0, 0) == 0U,
                  "BLIT_REJECTS_OFFSCREEN_AND_BAD_ARGS");
}

/* ---- network stack, driven with hand-built frames ---- */

static uint8_t g_tx_frame[NET_FRAME_MAX];
static size_t g_tx_len;
static uint32_t g_tx_count;

static int capture_tx(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    for (size_t i = 0; i < len && i < sizeof g_tx_frame; ++i)
        g_tx_frame[i] = frame[i];
    g_tx_len = len;
    ++g_tx_count;
    return 0;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)(v >> 16));
    put16(p + 2, (uint16_t)v);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)get16(p) << 16) | get16(p + 2);
}

static const uint8_t k_our_mac[NET_MAC_LEN] = {0x02, 0, 0, 0, 0, 0x01};
static const uint8_t k_peer_mac[NET_MAC_LEN] = {0x02, 0, 0, 0, 0, 0x99};
static const uint8_t k_gw_mac[NET_MAC_LEN] = {0x02, 0, 0, 0, 0, 0x77};
#define K_OUR_IP NET_IPV4(192, 168, 7, 2)
#define K_PEER_IP NET_IPV4(192, 168, 7, 9)
#define K_GW_IP NET_IPV4(192, 168, 7, 1)
#define K_REMOTE_IP NET_IPV4(172, 16, 4, 4)

static void eth_build(uint8_t *f, const uint8_t *dst, const uint8_t *src, uint16_t type)
{
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) {
        f[i] = dst[i];
        f[6 + i] = src[i];
    }
    put16(f + 12, type);
}

static size_t arp_build(uint8_t *f, uint16_t op, const uint8_t *sha, uint32_t spa,
                        uint32_t tpa, const uint8_t *dst)
{
    eth_build(f, dst, sha, NET_ETHERTYPE_ARP);
    uint8_t *a = f + NET_ETH_HLEN;
    put16(a, 1U);
    put16(a + 2, NET_ETHERTYPE_IPV4);
    a[4] = 6U;
    a[5] = 4U;
    put16(a + 6, op);
    for (unsigned i = 0; i < NET_MAC_LEN; ++i) {
        a[8 + i] = sha[i];
        a[18 + i] = 0U;
    }
    put32(a + 14, spa);
    put32(a + 24, tpa);
    return NET_ETH_HLEN + 28U;
}

static uint8_t *ipv4_build(uint8_t *f, uint32_t src, uint32_t dst, uint8_t proto,
                           size_t payload)
{
    eth_build(f, k_our_mac, k_peer_mac, NET_ETHERTYPE_IPV4);
    uint8_t *ip = f + NET_ETH_HLEN;
    ip[0] = 0x45U;
    ip[1] = 0U;
    put16(ip + 2, (uint16_t)(NET_IPV4_HLEN + payload));
    put16(ip + 4, 0x1234U);
    put16(ip + 6, 0U);
    ip[8] = 64U;
    ip[9] = proto;
    put16(ip + 10, 0U);
    put32(ip + 12, src);
    put32(ip + 16, dst);
    put16(ip + 10, net_checksum(ip, NET_IPV4_HLEN));
    return ip + NET_IPV4_HLEN;
}

static uint16_t udp_sum(uint32_t src, uint32_t dst, const uint8_t *udp, size_t len)
{
    static uint8_t buf[12 + NET_MTU];
    put32(buf, src);
    put32(buf + 4, dst);
    buf[8] = 0U;
    buf[9] = NET_IP_PROTO_UDP;
    put16(buf + 10, (uint16_t)len);
    for (size_t i = 0; i < len; ++i)
        buf[12 + i] = udp[i];
    return net_checksum(buf, 12U + len);
}

static size_t icmp_echo_build(uint8_t *f, uint16_t ident, uint16_t seq)
{
    static const uint8_t data[] = {'p', 'i', 'n', 'g', '!'};
    uint8_t *icmp = ipv4_build(f, K_PEER_IP, K_OUR_IP, NET_IP_PROTO_ICMP,
                               NET_ICMP_HLEN + sizeof data);
    icmp[0] = 8U;
    icmp[1] = 0U;
    put16(icmp + 2, 0U);
    put16(icmp + 4, ident);
    put16(icmp + 6, seq);
    for (size_t i = 0; i < sizeof data; ++i)
        icmp[8 + i] = data[i];
    put16(icmp + 2, net_checksum(icmp, NET_ICMP_HLEN + sizeof data));
    return NET_ETH_HLEN + NET_IPV4_HLEN + NET_ICMP_HLEN + sizeof data;
}

static struct {
    uint32_t calls, src_ip;
    uint16_t src_port, dst_port;
    uint8_t payload[16];
    size_t len;
} g_udp_seen;

static void udp_record(void *ctx, net_iface_t *iface, uint32_t src_ip, uint16_t src_port,
                       uint16_t dst_port, const uint8_t *payload, size_t len)
{
    (void)ctx;
    (void)iface;
    ++g_udp_seen.calls;
    g_udp_seen.src_ip = src_ip;
    g_udp_seen.src_port = src_port;
    g_udp_seen.dst_port = dst_port;
    g_udp_seen.len = len;
    for (size_t i = 0; i < len && i < sizeof g_udp_seen.payload; ++i)
        g_udp_seen.payload[i] = payload[i];
}

static void test_net_stack(void)
{
    static net_iface_t nif;
    static uint8_t f[NET_FRAME_MAX];
    (void)net_iface_init(&nif, k_our_mac, K_OUR_IP, NET_IPV4(255, 255, 255, 0), K_GW_IP,
                         capture_tx, NULL);
    static const uint8_t bcast[NET_MAC_LEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    uint8_t mac[NET_MAC_LEN];

    g_tx_count = 0U;
    size_t n = arp_build(f, 1U, k_peer_mac, K_PEER_IP, K_OUR_IP, bcast);
    net_rx_kind_t kind = net_input(&nif, f, n);
    const uint8_t *a = g_tx_frame + NET_ETH_HLEN;
    harness_check(kind == NET_RX_ARP && g_tx_count == 1U && g_tx_len == NET_ETH_MIN_FRAME &&
                      bytes_equal((const char *)g_tx_frame, (const char *)k_peer_mac, 6U) &&
                      get16(g_tx_frame + 12) == NET_ETHERTYPE_ARP && get16(a + 6) == 2U &&
                      bytes_equal((const char *)a + 8, (const char *)k_our_mac, 6U) &&
                      get32(a + 14) == K_OUR_IP && get32(a + 24) == K_PEER_IP &&
                      net_arp_lookup(&nif, K_PEER_IP, mac) &&
                      bytes_equal((const char *)mac, (const char *)k_peer_mac, 6U),
                  "NET_ARP_REQUEST_REPLY");

    g_tx_count = 0U;
    n = arp_build(f, 1U, k_gw_mac, K_GW_IP, NET_IPV4(192, 168, 7, 50), bcast);
    kind = net_input(&nif, f, n);
    harness_check(kind == NET_RX_IGNORED && g_tx_count == 0U && !net_arp_lookup(&nif, K_GW_IP, mac),
                  "NET_ARP_IGNORES_OTHER_TARGET");

    g_tx_count = 0U;
    n = icmp_echo_build(f, 0xbeefU, 7U);
    kind = net_input(&nif, f, n);
    const uint8_t *ip = g_tx_frame + NET_ETH_HLEN;
    const uint8_t *icmp = ip + NET_IPV4_HLEN;
    harness_check(kind == NET_RX_ICMP_ECHO_REQUEST && g_tx_count == 1U &&
                      bytes_equal((const char *)g_tx_frame, (const char *)k_peer_mac, 6U) &&
                      net_checksum(ip, NET_IPV4_HLEN) == 0U && get32(ip + 12) == K_OUR_IP &&
                      get32(ip + 16) == K_PEER_IP && icmp[0] == 0U && get16(icmp + 4) == 0xbeefU &&
                      get16(icmp + 6) == 7U && bytes_equal((const char *)icmp + 8, "ping!", 5U) &&
                      net_checksum(icmp, NET_ICMP_HLEN + 5U) == 0U,
                  "NET_ICMP_ECHO_REPLY");

    g_tx_count = 0U;
    const uint64_t dropped = nif.rx_dropped;
    n = icmp_echo_build(f, 1U, 1U);
    f[NET_ETH_HLEN + 10] ^= 0x01U;
    kind = net_input(&nif, f, n);
    harness_check(kind == NET_RX_DROPPED && g_tx_count == 0U && nif.rx_dropped == dropped + 1U,
                  "NET_DROP_BAD_IP_CHECKSUM");

    n = icmp_echo_build(f, 1U, 1U);
    harness_check(net_input(&nif, f, n - 4U) == NET_RX_DROPPED &&
                      net_input(&nif, f, NET_ETH_HLEN - 1U) == NET_RX_DROPPED && g_tx_count == 0U,
                  "NET_DROP_TRUNCATED");

    static const uint8_t msg[] = {'h', 'e', 'l', 'l', 'o'};
    uint8_t *udp = ipv4_build(f, K_PEER_IP, K_OUR_IP, NET_IP_PROTO_UDP, NET_UDP_HLEN + sizeof msg);
    put16(udp, 40000U);
    put16(udp + 2, 7000U);
    put16(udp + 4, (uint16_t)(NET_UDP_HLEN + sizeof msg));
    put16(udp + 6, 0U);
    for (size_t i = 0; i < sizeof msg; ++i)
        udp[8 + i] = msg[i];
    put16(udp + 6, udp_sum(K_PEER_IP, K_OUR_IP, udp, NET_UDP_HLEN + sizeof msg));
    n = NET_ETH_HLEN + NET_IPV4_HLEN + NET_UDP_HLEN + sizeof msg;
    g_udp_seen.calls = 0U;
    const net_rx_kind_t unbound = net_input(&nif, f, n);
    const bool bound = net_udp_bind(&nif, 7000U, udp_record, NULL) &&
                       !net_udp_bind(&nif, 7000U, udp_record, NULL);
    kind = net_input(&nif, f, n);
    harness_check(unbound == NET_RX_IGNORED && bound && kind == NET_RX_UDP &&
                      g_udp_seen.calls == 1U && g_udp_seen.src_ip == K_PEER_IP &&
                      g_udp_seen.src_port == 40000U && g_udp_seen.dst_port == 7000U &&
                      g_udp_seen.len == sizeof msg &&
                      bytes_equal((const char *)g_udp_seen.payload, "hello", 5U) &&
                      net_udp_unbind(&nif, 7000U) && net_input(&nif, f, n) == NET_RX_IGNORED,
                  "NET_UDP_DISPATCH");

    g_tx_count = 0U;
    const int pending = net_udp_send(&nif, K_REMOTE_IP, 5000U, 53U, msg, sizeof msg);
    const bool asked = g_tx_count == 1U && get16(g_tx_frame + 12) == NET_ETHERTYPE_ARP &&
                       get16(g_tx_frame + NET_ETH_HLEN + 6) == 1U &&
                       get32(g_tx_frame + NET_ETH_HLEN + 24) == K_GW_IP;
    n = arp_build(f, 2U, k_gw_mac, K_GW_IP, K_OUR_IP, k_our_mac);
    (void)net_input(&nif, f, n);
    const int sent = net_udp_send(&nif, K_REMOTE_IP, 5000U, 53U, msg, sizeof msg);
    ip = g_tx_frame + NET_ETH_HLEN;
    udp = g_tx_frame + NET_ETH_HLEN + NET_IPV4_HLEN;
    harness_check(pending == NET_ERR_ARP_PENDING && asked && sent == NET_OK &&
                      bytes_equal((const char *)g_tx_frame, (const char *)k_gw_mac, 6U) &&
                      get32(ip + 16) == K_REMOTE_IP && ip[9] == NET_IP_PROTO_UDP &&
                      get16(udp + 2) == 53U &&
                      udp_sum(K_OUR_IP, K_REMOTE_IP, udp, NET_UDP_HLEN + sizeof msg) == 0U,
                  "NET_UDP_SEND_VIA_GATEWAY");

    native_object_system_init();
    const bool published = net_object_publish(&nif, "net0");
    const native_object_t *obj = native_object_get_by_id(nif.object_id);
    harness_check(published && obj && obj->kind == NATIVE_OBJ_KIND_NET_ADAPTER &&
                      bytes_equal(obj->name, "net0", 5U) &&
                      bytes_equal((const char *)obj->attr.net.mac, (const char *)k_our_mac, 6U) &&
                      obj->attr.net.ipv4_address == K_OUR_IP &&
                      obj->attr.net.rx_packets == nif.rx_frames &&
                      obj->attr.net.tx_packets == nif.tx_frames && obj->attr.net.mtu == NET_MTU,
                  "NET_NATIVE_OBJECT_BINDING");
    native_object_system_init();
}

/* ---- PCM ring buffer ---- */

static void test_audio_ring(void)
{
    static audio_ring_t ring;
    static int16_t buf[(AUDIO_RING_FRAMES + 16U) * AUDIO_CHANNELS];
    audio_ring_init(&ring);

    const int16_t three[6] = {1, -1, 2, -2, 3, -3};
    int16_t out[8];
    const uint32_t w = audio_ring_write(&ring, three, 3U);
    const uint32_t r = audio_ring_read(&ring, out, 3U);
    harness_check(w == 3U && r == 3U && out[0] == 1 && out[1] == -1 && out[4] == 3 &&
                      out[5] == -3 && audio_ring_queued(&ring) == 0U,
                  "AUDIO_RING_WRITE_READ");

    for (uint32_t i = 0; i < AUDIO_RING_FRAMES * AUDIO_CHANNELS; ++i)
        buf[i] = (int16_t)(i & 0x7fff);
    (void)audio_ring_write(&ring, buf, AUDIO_RING_FRAMES - 2U);
    (void)audio_ring_read(&ring, buf, AUDIO_RING_FRAMES - 2U);
    const int16_t five[10] = {10, 11, 12, 13, 14, 15, 16, 17, 18, 19};
    int16_t back[10];
    (void)audio_ring_write(&ring, five, 5U);
    const uint32_t got = audio_ring_read(&ring, back, 5U);
    bool same = got == 5U;
    for (unsigned i = 0; i < 10U; ++i)
        same = same && back[i] == five[i];
    harness_check(same, "AUDIO_RING_WRAP");

    for (uint32_t i = 0; i < (AUDIO_RING_FRAMES + 16U) * AUDIO_CHANNELS; ++i)
        buf[i] = 5;
    const uint32_t fit = audio_ring_write(&ring, buf, AUDIO_RING_FRAMES + 16U);
    harness_check(fit == AUDIO_RING_FRAMES && audio_ring_space(&ring) == 0U &&
                      audio_ring_write(&ring, three, 1U) == 0U,
                  "AUDIO_RING_FULL_REJECTS");

    audio_ring_init(&ring);
    (void)audio_ring_write(&ring, three, 2U);
    for (unsigned i = 0; i < 8U; ++i)
        out[i] = 99;
    const uint32_t taken = audio_ring_read(&ring, out, 4U);
    harness_check(taken == 2U && out[2] == 2 && out[3] == -2 && out[4] == 0 && out[5] == 0 &&
                      out[6] == 0 && out[7] == 0 && ring.underrun_frames == 2U,
                  "AUDIO_RING_UNDERRUN_SILENCE");

    uint32_t phase = 0;
    audio_square_wave(buf, 200U, 441U, 1000, &phase);
    bool square = true;
    for (uint32_t i = 0; i < 200U; ++i) {
        const int16_t want = (i % 100U) < 50U ? 1000 : -1000;
        square = square && buf[i * 2U] == want && buf[i * 2U + 1U] == want;
    }
    harness_check(square && phase == 0U, "AUDIO_SQUARE_WAVE_441HZ");
}

#ifdef HADEED_HARNESS_COMPAT
#include "win32_abi.h"

extern int compat_self_test(void (*log_fn)(const char *));

/*
 * Microsoft x64 guest functions for win32_call_guest. harness_guest_args
 * packs the low byte of RCX, RDX, R8 and R9 into RAX. harness_guest_frame
 * spills all four arguments into the caller-provided 32-byte shadow space,
 * as a real MS x64 callee may, then returns the caller's RSP at the CALL.
 */
__asm__(".text\n"
        ".p2align 4\n"
        "harness_guest_args:\n"
        "    movzbl %cl, %eax\n"
        "    movzbl %dl, %edx\n"
        "    shll $8, %edx\n"
        "    orl %edx, %eax\n"
        "    movzbl %r8b, %r8d\n"
        "    shll $16, %r8d\n"
        "    orl %r8d, %eax\n"
        "    movzbl %r9b, %r9d\n"
        "    shll $24, %r9d\n"
        "    orl %r9d, %eax\n"
        "    ret\n"
        ".p2align 4\n"
        "harness_guest_frame:\n"
        "    movq %rcx, 8(%rsp)\n"
        "    movq %rdx, 16(%rsp)\n"
        "    movq %r8, 24(%rsp)\n"
        "    movq %r9, 32(%rsp)\n"
        "    leaq 8(%rsp), %rax\n"
        "    ret\n");

extern char harness_guest_args[];
extern char harness_guest_frame[];

static void harness_quiet_log(const char *s)
{
    (void)s;
}

static void test_win32_bridge(void)
{
    harness_check(compat_self_test(harness_quiet_log) == 0,
                  "PE32PLUS_LOADER_SELF_TEST");

    const uint64_t packed =
        win32_call_guest(harness_guest_args, 0x11U, 0x22U, 0x33U, 0x44U);
    harness_check(packed == 0x44332211U, "TRAMPOLINE_MS_X64_ARG_ORDER");

    volatile uint64_t canary_a = 0xC0FFEE0011223344ULL;
    const uint64_t rsp_at_call =
        win32_call_guest(harness_guest_frame, 1U, 2U, 3U, 4U);
    volatile uint64_t canary_b = 0x5566778899AABBCCULL;
    harness_check((rsp_at_call & 15U) == 0U &&
                      canary_a == 0xC0FFEE0011223344ULL &&
                      canary_b == 0x5566778899AABBCCULL,
                  "TRAMPOLINE_ALIGN_AND_SHADOW_SPACE");
}
#endif

uint32_t run_baremetal_exclusive_harness(void)
{
    g_harness_failures = 0U;
    harness_puts("HADEED EXCLUSIVE HARNESS BEGIN\n");
    test_object_pool();
    test_bidi_isolation();
    test_pixel_bridge();
    test_net_stack();
    test_audio_ring();
#ifdef HADEED_HARNESS_COMPAT
    test_win32_bridge();
#endif
    harness_puts(g_harness_failures ? "HADEED EXCLUSIVE HARNESS FAILED\n"
                                    : "HADEED EXCLUSIVE HARNESS OK\n");
    return g_harness_failures;
}

#ifdef HADEED_HARNESS_HOSTED
int main(void)
{
    return (int)run_baremetal_exclusive_harness();
}
#endif
