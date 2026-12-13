#define _POSIX_C_SOURCE 200809L
#include "niyah_web.h"
#include "../search/niyah_url.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool c11_ipv4_public(uint32_t a) {
    const unsigned o1 = (a >> 24) & 255u;
    const unsigned o2 = (a >> 16) & 255u;
    const unsigned o3 = (a >> 8) & 255u;
    if (o1 == 0u || o1 == 10u || o1 == 127u) return false;
    if (o1 == 100u && o2 >= 64u && o2 <= 127u) return false;
    if (o1 == 169u && o2 == 254u) return false;
    if (o1 == 172u && o2 >= 16u && o2 <= 31u) return false;
    if (o1 == 192u && o2 == 168u) return false;
    if (o1 == 192u && o2 == 0u && (o3 == 0u || o3 == 2u)) return false;
    if (o1 == 192u && o2 == 88u && o3 == 99u) return false;
    if (o1 == 198u && o2 == 51u && o3 == 100u) return false;
    if (o1 == 203u && o2 == 0u && o3 == 113u) return false;
    if (o1 == 198u && (o2 == 18u || o2 == 19u)) return false;
    if (o1 >= 224u) return false;
    return true;
}

static uint32_t pack_u32(const uint8_t *b, size_t at) {
    return ((uint32_t)b[at] << 24) |
           ((uint32_t)b[at + 1] << 16) |
           ((uint32_t)b[at + 2] << 8) |
           (uint32_t)b[at + 3];
}

static bool c11_ipv6_public(const uint8_t *b) {
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(b, mapped, 12) == 0) return c11_ipv4_public(pack_u32(b, 12));
    static const uint8_t nat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
    if (memcmp(b, nat64, 12) == 0) return c11_ipv4_public(pack_u32(b, 12));
    if ((b[0] & 0xe0u) != 0x20u) return false;
    if (b[0] == 0x20u && b[1] == 0x02u) return c11_ipv4_public(pack_u32(b, 2));
    if (b[0] == 0x20u && b[1] == 0x01u) {
        if ((b[2] & 0xfeu) == 0u) return false;
        if (b[2] == 0x0du && b[3] == 0xb8u) return false;
    }
    if (b[0] == 0x3fu && b[1] == 0xffu && (b[2] & 0xf0u) == 0u) return false;
    return true;
}

int main(void) {
    char norm[256];
    if (!niyah_url_canonicalize("HTTPS://Example.COM:443/a/./b/../c#frag", norm, sizeof(norm))) {
        return 1;
    }
    if (strcmp(norm, "https://example.com/a/c") != 0) return 2;

    struct in_addr v4;
    if (inet_pton(AF_INET, "169.254.169.254", &v4) != 1 || c11_ipv4_public(ntohl(v4.s_addr))) {
        return 3;
    }
    if (inet_pton(AF_INET, "8.8.8.8", &v4) != 1 || !c11_ipv4_public(ntohl(v4.s_addr))) {
        return 4;
    }

    struct in6_addr v6;
    if (inet_pton(AF_INET6, "::ffff:127.0.0.1", &v6) != 1 || c11_ipv6_public(v6.s6_addr)) {
        return 5;
    }
    if (inet_pton(AF_INET6, "2001:4860:4860::8888", &v6) != 1 || !c11_ipv6_public(v6.s6_addr)) {
        return 6;
    }

    NiyahWebDocument doc;
    memset(&doc, 0, sizeof(doc));
    niyah_web_document_free(&doc);
    printf("test_niyah_web passed\n");
    return 0;
}
