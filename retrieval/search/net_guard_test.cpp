#include "net_guard.hpp"

#include <iostream>

namespace {

int failures = 0;

void check(const char *address, bool expected) {
    using niyah::search::ipv4_public;
    using niyah::search::ipv6_public;
    bool actual = false;
    in_addr v4{};
    in6_addr v6{};
    if (inet_pton(AF_INET, address, &v4) == 1) {
        actual = ipv4_public(ntohl(v4.s_addr));
    } else if (inet_pton(AF_INET6, address, &v6) == 1) {
        actual = ipv6_public(reinterpret_cast<const std::uint8_t *>(&v6));
    } else {
        std::cerr << "cannot parse " << address << '\n';
        ++failures;
        return;
    }
    if (actual != expected) {
        std::cerr << address << ": public=" << actual << ", expected " << expected << '\n';
        ++failures;
    }
}

}  // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
    for (const char *a : {"0.0.0.0", "10.1.2.3", "127.0.0.1", "100.64.0.1", "169.254.169.254",
                          "172.16.0.1", "172.31.255.255", "192.168.1.1", "192.0.0.1", "198.18.0.1",
                          "224.0.0.1", "255.255.255.255"})
        check(a, false);
    for (const char *a : {"8.8.8.8", "1.1.1.1", "172.32.0.1", "100.128.0.1", "198.20.0.1"})
        check(a, true);

    for (const char *a : {"::", "::1", "::ffff:127.0.0.1", "::ffff:169.254.169.254",
                          "64:ff9b::a9fe:a9fe", "fc00::1", "fd12::1", "fe80::1", "ff02::1",
                          // IPv4-compatible addresses, deprecated by RFC 4291.
                          "::127.0.0.1", "::a9fe:a9fe", "::8.8.8.8",
                          // Site-local addresses, deprecated by RFC 3879.
                          "fec0::1", "feff::1",
                          // 6to4 addresses that embed a non-public IPv4 address.
                          "2002:7f00:1::1", "2002:a9fe:a9fe::", "2002:c0a8:101::1",
                          // Local-use NAT64 prefix, RFC 8215.
                          "64:ff9b:1::a9fe:a9fe", "64:ff9b:1::808:808"})
        check(a, false);
    for (const char *a : {"2606:4700:4700::1111", "2001:4860:4860::8888", "::ffff:8.8.8.8",
                          "64:ff9b::808:808", "2002:808:808::1", "2a00:1450::1"})
        check(a, true);

    // Ranges the IANA special-purpose registries mark as not globally reachable:
    // documentation (RFC 5737) and the deprecated 6to4 relay prefix (RFC 7526).
    for (const char *a : {"192.0.2.1", "198.51.100.7", "203.0.113.9", "192.88.99.1"})
        check(a, false);
    for (const char *a : {"192.0.1.1", "198.51.101.1", "203.0.114.1", "192.88.98.1"})
        check(a, true);
    // Only 2000::/3 is global unicast (RFC 4291). Within it: Teredo and the other
    // IETF protocol assignments in 2001::/23, and documentation prefixes.
    for (const char *a : {"100::1", "5f00::1", "::ffff:0:127.0.0.1", "4000::1", "1fff::1",
                          "2001::1", "2001:0:a9fe:a9fe::1", "2001:1ff::1", "2001:db8::1",
                          "3fff::1", "3fff:fff::1", "2002:c000:201::1"})
        check(a, false);
    for (const char *a : {"2001:200::1", "2001:db9::1", "3fff:1000::1", "2000::1", "3ffe::1"})
        check(a, true);
    return failures == 0 ? 0 : 1;
}
