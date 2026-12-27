/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "tls.h"

#include <bearssl.h>

#define TLS_CONNECT_TIMEOUT_MS 10000U
#define TLS_IO_TIMEOUT_MS      10000U
#define TLS_HEADER_SCRATCH     4096U

/* Lightweight X.509 certificate public-key extractor using BearSSL's own
 * br_x509_decoder_context so real TLS 1.2 handshakes verify the server's
 * ephemeral key signature with the server certificate's RSA/EC public key. */
typedef struct {
    const br_x509_class *vtable;
    br_x509_decoder_context dc;
    int got_ee_cert;
    int err;
} tls_x509_ctx_t;

static void x509_start_chain(const br_x509_class **ctx, const char *server_name)
{
    tls_x509_ctx_t *xc = (tls_x509_ctx_t *)(void *)ctx;
    (void)server_name;
    xc->got_ee_cert = 0;
    xc->err = 0;
}

static void x509_start_cert(const br_x509_class **ctx, uint32_t length)
{
    tls_x509_ctx_t *xc = (tls_x509_ctx_t *)(void *)ctx;
    (void)length;
    if (!xc->got_ee_cert) {
        br_x509_decoder_init(&xc->dc, NULL, NULL);
    }
}

static void x509_append(const br_x509_class **ctx, const unsigned char *buf, size_t len)
{
    tls_x509_ctx_t *xc = (tls_x509_ctx_t *)(void *)ctx;
    if (!xc->got_ee_cert) {
        br_x509_decoder_push(&xc->dc, buf, len);
    }
}

static void x509_end_cert(const br_x509_class **ctx)
{
    tls_x509_ctx_t *xc = (tls_x509_ctx_t *)(void *)ctx;
    if (!xc->got_ee_cert) {
        xc->got_ee_cert = 1;
        xc->err = br_x509_decoder_last_error(&xc->dc);
    }
}

static unsigned x509_end_chain(const br_x509_class **ctx)
{
    const tls_x509_ctx_t *xc = (const tls_x509_ctx_t *)(const void *)ctx;
    if (!xc->got_ee_cert) return BR_ERR_X509_EMPTY_CHAIN;
    return (unsigned)xc->err;
}

static const br_x509_pkey *x509_get_pkey(const br_x509_class *const *ctx, unsigned *usages)
{
    tls_x509_ctx_t *xc = (tls_x509_ctx_t *)(void *)ctx;
    if (usages != NULL) {
        *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
    }
    return br_x509_decoder_get_pkey(&xc->dc);
}

static const br_x509_class g_tls_x509_vtable = {
    sizeof(tls_x509_ctx_t),
    x509_start_chain,
    x509_start_cert,
    x509_append,
    x509_end_cert,
    x509_end_chain,
    x509_get_pkey
};

/* Static BearSSL contexts (zero heap, keeps kernel stack small). */
static br_ssl_client_context g_sc;
static tls_x509_ctx_t g_xc;
static uint8_t g_iobuf[BR_SSL_BUFSIZE_BIDI];

typedef struct {
    tcp_stack_t *tcp;
    int conn_id;
    void (*poll_fn)(void);
    uint32_t (*clock_ms)(void);
} tls_io_ctx_t;

static int tls_low_read(void *ctx, unsigned char *buf, size_t len)
{
    tls_io_ctx_t *io = (tls_io_ctx_t *)ctx;
    const uint32_t start = io->clock_ms();
    while (io->clock_ms() - start < TLS_IO_TIMEOUT_MS) {
        io->poll_fn();
        const size_t got = tcp_read(io->tcp, io->conn_id, buf, len);
        if (got > 0U) return (int)got;
        if (tcp_at_eof(io->tcp, io->conn_id) ||
            tcp_state(io->tcp, io->conn_id) == TCP_CLOSED) {
            return -1;
        }
    }
    return -1;
}

static int tls_low_write(void *ctx, const unsigned char *buf, size_t len)
{
    tls_io_ctx_t *io = (tls_io_ctx_t *)ctx;
    const uint32_t start = io->clock_ms();
    while (io->clock_ms() - start < TLS_IO_TIMEOUT_MS) {
        io->poll_fn();
        const tcp_state_t st = tcp_state(io->tcp, io->conn_id);
        if (st == TCP_CLOSED || st == TCP_FIN_WAIT_1 || st == TCP_FIN_WAIT_2) {
            return -1;
        }
        const size_t put = tcp_write(io->tcp, io->conn_id, buf, len);
        if (put > 0U) return (int)put;
    }
    return -1;
}

static uint64_t tls_rdtsc(void)
{
    uint32_t lo = 0U, hi = 0U;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static void tls_seed_entropy(br_ssl_engine_context *eng, uint32_t (*clock_ms)(void))
{
    uint8_t seed[32];
    uint64_t mix = tls_rdtsc() ^ ((uint64_t)clock_ms() * 0x9E3779B97F4A7C15ULL);
    for (size_t i = 0U; i < sizeof(seed); ++i) {
        mix ^= tls_rdtsc();
        mix = mix * 6364136223846793005ULL + 1442695040888963407ULL;
        seed[i] = (uint8_t)(mix >> 56);
    }
    br_ssl_engine_inject_entropy(eng, seed, sizeof(seed));
}

static size_t tls_append_str(char *dst, size_t pos, size_t cap, const char *s)
{
    while (s && *s && pos + 1U < cap) dst[pos++] = *s++;
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static uint32_t tls_parse_http_status(const uint8_t *hdr, size_t len)
{
    size_t i = 0U;
    while (i < len && hdr[i] != ' ' && hdr[i] != '\r' && hdr[i] != '\n') ++i;
    while (i < len && hdr[i] == ' ') ++i;
    uint32_t code = 0U;
    for (int d = 0; d < 3 && i < len && hdr[i] >= '0' && hdr[i] <= '9'; ++d, ++i) {
        code = code * 10U + (uint32_t)(hdr[i] - '0');
    }
    return code;
}

int tls_https_get(tcp_stack_t *tcp,
                  void (*poll_fn)(void),
                  uint32_t (*clock_ms)(void),
                  uint32_t ip,
                  uint16_t port,
                  const char *host,
                  const char *path,
                  uint8_t *body,
                  size_t body_cap,
                  size_t *out_len,
                  uint32_t *out_status)
{
    if (out_len) *out_len = 0U;
    if (out_status) *out_status = 0U;
    if (!tcp || !poll_fn || !clock_ms || !host || !host[0] || !path || !path[0]) {
        return -1;
    }

    const int cid = tcp_open(tcp, ip, port ? port : 443U, clock_ms());
    if (cid < 0) return -2;

    const uint32_t start = clock_ms();
    while (tcp_state(tcp, cid) == TCP_SYN_SENT) {
        if (clock_ms() - start >= TLS_CONNECT_TIMEOUT_MS) {
            tcp_abort(tcp, cid);
            return -3;
        }
        poll_fn();
    }
    if (tcp_state(tcp, cid) != TCP_ESTABLISHED) {
        tcp_release(tcp, cid);
        return -4;
    }

    g_xc.vtable = &g_tls_x509_vtable;
    g_xc.got_ee_cert = 0;
    g_xc.err = 0;
    br_ssl_client_init_full(&g_sc, NULL, NULL, 0U);
    br_ssl_engine_set_x509(&g_sc.eng, &g_xc.vtable);
    br_ssl_engine_set_buffer(&g_sc.eng, g_iobuf, sizeof(g_iobuf), 1);
    tls_seed_entropy(&g_sc.eng, clock_ms);
    if (!br_ssl_client_reset(&g_sc, host, 0)) {
        tcp_close(tcp, cid);
        tcp_release(tcp, cid);
        return -5;
    }

    tls_io_ctx_t io = { tcp, cid, poll_fn, clock_ms };
    br_sslio_context ioc;
    br_sslio_init(&ioc, &g_sc.eng, tls_low_read, &io, tls_low_write, &io);

    char req[512];
    size_t rlen = 0U;
    rlen = tls_append_str(req, rlen, sizeof(req), "GET ");
    rlen = tls_append_str(req, rlen, sizeof(req), path);
    rlen = tls_append_str(req, rlen, sizeof(req), " HTTP/1.0\r\nHost: ");
    rlen = tls_append_str(req, rlen, sizeof(req), host);
    rlen = tls_append_str(req, rlen, sizeof(req), "\r\nUser-Agent: Hadeed/1.0\r\nConnection: close\r\n\r\n");

    if (br_sslio_write_all(&ioc, req, rlen) != 0 || br_sslio_flush(&ioc) != 0) {
        tcp_close(tcp, cid);
        tcp_release(tcp, cid);
        return -6;
    }

    static uint8_t hdr_buf[TLS_HEADER_SCRATCH];
    size_t hdr_len = 0U;
    int in_body = 0;
    size_t body_len = 0U;
    uint8_t chunk[1024];

    for (;;) {
        const int got = br_sslio_read(&ioc, chunk, sizeof(chunk));
        if (got < 0) break;
        if (got == 0) continue;
        size_t off = 0U;
        if (!in_body) {
            for (size_t i = 0U; i < (size_t)got; ++i) {
                if (hdr_len < sizeof(hdr_buf)) hdr_buf[hdr_len++] = chunk[i];
                if (hdr_len >= 4U &&
                    hdr_buf[hdr_len - 4U] == '\r' && hdr_buf[hdr_len - 3U] == '\n' &&
                    hdr_buf[hdr_len - 2U] == '\r' && hdr_buf[hdr_len - 1U] == '\n') {
                    in_body = 1;
                    off = i + 1U;
                    break;
                }
            }
        }
        if (in_body && off < (size_t)got && body != NULL && body_len < body_cap) {
            size_t take = (size_t)got - off;
            if (take > body_cap - body_len) take = body_cap - body_len;
            for (size_t i = 0U; i < take; ++i) body[body_len + i] = chunk[off + i];
            body_len += take;
        }
    }

    if (br_ssl_engine_current_state(&g_sc.eng) != BR_SSL_CLOSED) {
        (void)br_sslio_close(&ioc);
    }
    tcp_close(tcp, cid);
    tcp_release(tcp, cid);

    if (!in_body) return -7;
    const uint32_t status = tls_parse_http_status(hdr_buf, hdr_len);
    if (status == 0U) return -8;
    if (out_status) *out_status = status;
    if (out_len) *out_len = body_len;
    return 0;
}
