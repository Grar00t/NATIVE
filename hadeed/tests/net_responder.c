/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * net-responder dns|http LOG: the far end of one QEMU guestfwd connection.
 * QEMU starts it per connection with the guest's TCP stream on stdin and
 * stdout, so it opens no socket. dns answers DNS-over-TCP queries for the
 * test name with the forwarder's address (NXDOMAIN otherwise); http answers
 * one GET. Each request is appended to LOG for the Makefile to check. */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define TEST_NAME "hadeed.lan"
#define TEST_PATH "/hello.txt"
#define TEST_BODY "hello from the guestfwd responder\n"
/* The guestfwd address the kernel's net_dev_stack_test expects. */
static const unsigned char forwarder[4] = {10, 0, 2, 100};

static size_t read_full(unsigned char *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        const size_t r = fread(buf + got, 1, n - got, stdin);
        if (r == 0) break;
        got += r;
    }
    return got;
}

static int dns(FILE *log)
{
    unsigned char len[2], q[512], a[600];
    while (read_full(len, 2) == 2) {
        const size_t n = (size_t)len[0] << 8 | len[1];
        if (n < 17 || n > sizeof q || read_full(q, n) != n) return 1;
        char name[256];
        size_t at = 12, w = 0;
        while (at < n && q[at] && q[at] < 64 && at + 1 + q[at] <= n && w + q[at] + 1 < sizeof name) {
            if (w) name[w++] = '.';
            memcpy(name + w, q + at + 1, q[at]);
            w += q[at];
            at += 1 + q[at];
        }
        name[w] = '\0';
        if (at + 5 > n || q[at] != 0) return 1;
        at += 5;                                   /* root label, type, class */
        fprintf(log, "DNS %s\n", name);
        fflush(log);
        const int known = strcasecmp(name, TEST_NAME) == 0;
        memcpy(a, q, at);
        a[2] = 0x81;                               /* QR, RD */
        a[3] = known ? 0x80 : 0x83;                /* RA; NXDOMAIN when unknown */
        a[6] = 0; a[7] = known ? 1 : 0;
        a[8] = a[9] = a[10] = a[11] = 0;
        size_t out = at;
        if (known) {
            const unsigned char rr[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4};
            memcpy(a + out, rr, sizeof rr);
            out += sizeof rr;
            memcpy(a + out, forwarder, 4);
            out += 4;
        }
        const unsigned char framed[2] = {(unsigned char)(out >> 8), (unsigned char)out};
        fwrite(framed, 1, 2, stdout);
        fwrite(a, 1, out, stdout);
        fflush(stdout);
    }
    return 0;
}

static int http(FILE *log)
{
    char req[4096];
    size_t n = 0;
    int c;
    while (n + 1 < sizeof req && (c = getchar()) != EOF) {
        req[n++] = (char)c;
        if (n >= 4 && memcmp(req + n - 4, "\r\n\r\n", 4) == 0) break;
    }
    req[n] = '\0';
    char *eol = strstr(req, "\r\n");
    if (!eol) return 1;
    *eol = '\0';
    const char *host = strstr(eol + 2, "Host: ");
    char host_value[300] = "";
    if (host) sscanf(host + 6, "%299[^\r]", host_value);
    fprintf(log, "HTTP %s host=%s\n", req, host_value);
    fflush(log);
    if (strcmp(req, "GET " TEST_PATH " HTTP/1.0") == 0)
        printf("HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n\r\n%s",
               strlen(TEST_BODY), TEST_BODY);
    else
        printf("HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n");
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: net-responder dns|http LOG\n"); return 2; }
    FILE *log = fopen(argv[2], "a");
    if (!log) { perror(argv[2]); return 1; }
    const int rc = strcmp(argv[1], "dns") == 0 ? dns(log) : strcmp(argv[1], "http") == 0 ? http(log) : 2;
    fclose(log);
    return rc;
}
