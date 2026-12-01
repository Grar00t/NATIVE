// net_guard.hpp: reject connections to non-public addresses (SSRF guard). C++17, header-only.
// Use from a libcurl CURLOPT_OPENSOCKETFUNCTION so it runs for EVERY connection (redirects, DNS results).
#pragma once
#include <cstdint>
#include <cstring>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace niyah::search {

inline bool ipv4_public(std::uint32_t a) {  // host byte order
    const unsigned o1 = (a >> 24) & 255u, o2 = (a >> 16) & 255u, o3 = (a >> 8) & 255u;
    if (o1 == 0 || o1 == 10 || o1 == 127) return false;
    if (o1 == 100 && o2 >= 64 && o2 <= 127) return false;   // CGNAT
    if (o1 == 169 && o2 == 254) return false;               // link-local + cloud metadata
    if (o1 == 172 && o2 >= 16 && o2 <= 31) return false;
    if (o1 == 192 && o2 == 168) return false;
    if (o1 == 192 && o2 == 0 && (o3 == 0 || o3 == 2)) return false;  // protocol assignments, documentation
    if (o1 == 192 && o2 == 88 && o3 == 99) return false;    // deprecated 6to4 relay
    if (o1 == 198 && o2 == 51 && o3 == 100) return false;   // documentation
    if (o1 == 203 && o2 == 0 && o3 == 113) return false;    // documentation
    if (o1 == 198 && (o2 == 18 || o2 == 19)) return false;
    if (o1 >= 224) return false;                            // multicast, reserved, broadcast
    return true;
}

// Only global unicast (2000::/3) and the two translation prefixes that carry a
// checked IPv4 address are public. Everything else is refused, which covers
// ::, ::1, IPv4-compatible, unique local, link-local, site-local, multicast,
// local-use NAT64 (64:ff9b:1::/48), discard and segment routing prefixes.
inline bool ipv6_public(const std::uint8_t *b) {  // 16 bytes
    auto v4 = [&](int at) {
        return ipv4_public(std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 |
                           std::uint32_t(b[at + 2]) << 8 | std::uint32_t(b[at + 3]));
    };
    static const std::uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (std::memcmp(b, mapped, 12) == 0) return v4(12);     // ::ffff:a.b.c.d
    static const std::uint8_t nat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
    if (std::memcmp(b, nat64, 12) == 0) return v4(12);      // 64:ff9b::/96
    if ((b[0] & 0xe0) != 0x20) return false;
    if (b[0] == 0x20 && b[1] == 0x02) return v4(2);         // 2002::/16, 6to4 carries an IPv4 address
    if (b[0] == 0x20 && b[1] == 0x01) {
        if ((b[2] & 0xfe) == 0) return false;               // 2001::/23, protocol assignments, Teredo
        if (b[2] == 0x0d && b[3] == 0xb8) return false;     // 2001:db8::/32, documentation
    }
    if (b[0] == 0x3f && b[1] == 0xff && (b[2] & 0xf0) == 0) return false;  // 3fff::/20, documentation
    return true;
}

inline bool sockaddr_public(const sockaddr *sa) {
    if (!sa) return false;
    if (sa->sa_family == AF_INET) {
        const auto *p = reinterpret_cast<const sockaddr_in *>(sa);
        return ipv4_public(ntohl(p->sin_addr.s_addr));
    }
    if (sa->sa_family == AF_INET6) {
        const auto *p = reinterpret_cast<const sockaddr_in6 *>(sa);
        return ipv6_public(reinterpret_cast<const std::uint8_t *>(&p->sin6_addr));
    }
    return false;  // unknown family: refuse
}

}  // namespace niyah::search
