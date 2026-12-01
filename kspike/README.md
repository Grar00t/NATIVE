# KSpike Ethernet membership filter

`kspike.c` defines the Linux XDP program `kspike_xdp`. It compiles the same
`verification/mmr.c`, `verification/sha256.c`, and `packet.c` used by the host
tests. The protected EtherType is `0x88b5`, with the complete KSP1 wire format
in `kspike.h`. IPv4, IPv6, and other EtherTypes are passed through. Ethernet
frames shorter than 14 bytes, truncated VLAN tags, and more than two VLAN
tags are dropped.

The BPF build sets `NATIVE_BPF=1`. Most shared functions retain internal
linkage; the typed SHA compression and workspace entry points are global
BPF subprograms. The proof and SHA-round loops use `bpf_loop`; the digest
comparison preserves scalar XOR/OR reduction to bound verifier branching.
The host library retains its external C API and ordinary C loops.
The target kernel must support these helpers and subprograms.

The `kspike_policy` ARRAY map has one 40-byte value at key zero:
native-endian `uint32_t enabled`, native-endian `uint32_t leaf_count`, then
the trusted root's 32 bytes. The loader must obtain the root independently
of packet content, set `enabled` to exactly one, and freeze the policy map
before attaching. A newly created, zeroed policy drops protected frames.
Each proof must match the configured count and root. No root is read from
the packet. Updating policy requires loading and configuring a replacement
map/program and using an explicit replacement attachment. The map sets
`BPF_F_RDONLY_PROG`, so the program cannot write the trusted policy.

The `kspike_scratch` PERCPU_ARRAY map has one 1,400-byte value per CPU.
Program and map loading allocate kernel memory. The packet path makes no
allocation calls and has no userspace verification round trip. A CPU's
scratch is reused and all unused proof slots are cleared on every accepted
parse. The code emits no events and does not create sockets.

KSP1 authenticates membership of the 32-byte record. It does not implement
replay rejection, freshness, origin authentication, or authentication of
Ethernet addresses and VLAN identifiers. It does not intercept process
execution, OS signals, or arbitrary IPv4/IPv6 payloads. Linux XDP is separate
from Hadeed's freestanding kernel.

Use native XDP driver mode when attaching; generic XDP uses an SKB path.
The verifier must accept the actual object on the target kernel before it
can run. Host tests and compilation alone do not establish this. Run the
kernel packet tests before attaching to a network interface; those tests
must check actual XDP action results. No live interface is attached by the
host tests.
