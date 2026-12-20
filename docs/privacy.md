# Network code and telemetry

`make check` runs [`tests/check-no-telemetry.sh`](../tests/check-no-telemetry.sh)
and a test that plants violations in a copy of the tree and requires the check
to fail on each one.

```bash
make check-no-telemetry
sh tests/check-no-telemetry.sh --list   # every match, grouped, with digests
```

## What is in the tree

| Part | Where it runs | Network behaviour found |
|---|---|---|
| `hadeed/` text image | The operating system | No network match in any source file. No network driver or stack |
| `hadeed/` desktop image | The operating system | Polled drivers for the Intel 82540EM (`kernel/e1000.c`) and legacy VirtIO network cards (`kernel/virtio_net.c`), and a hand-written IPv4 stack with no socket API: ARP, ICMP echo and UDP (`kernel/net_stack.c`), a DHCP client (`kernel/dhcp.c`), TCP (`kernel/tcp.c`), an A-record DNS resolver over UDP and TCP (`kernel/dns.c`) and a plain HTTP/1.0 GET client (`kernel/http.c`). No TLS. The interface starts with no address and answers nothing. It sends only when the user types a terminal command: `dhcp` broadcasts DHCP requests and then renews the lease on its own until `dhcp release`; `ping`, `resolve` and `fetch` reach the host typed, with DNS going to the server the lease names; `fetch` sends the request line, `Host`, `User-Agent: Hadeed/1`, `Accept` and `Connection` headers and nothing else. No command runs at boot. Two self tests run only when QEMU passes a fw_cfg file: `opt/hadeed/net-test` (static address 10.0.2.15, one ARP request and up to three pings to 10.0.2.2) and `opt/hadeed/net-stack-test` (DHCP, a ping, DNS and an HTTP GET against `tests/net_responder.c`); on bare hardware the kernel never reads fw_cfg |
| `model/Core_CPP/casper_rag.c` and `local_http_posix.inc`, linked into `niyah-query` and `niyah-hybrid` | Host tools | An HTTP client for a local search proxy. It accepts only `127.0.0.1:<port>` from the `SEARXNG_HOST` environment variable, which has no default. It uses no proxy and follows no redirect. The proxy it talks to may itself contact other machines |
| `retrieval/` crawler code | Host libraries and tests | URL normalization, `robots.txt` matching, link extraction, a queue and an address classifier. No code fetches a page: `niyah_web_fetch` is declared and never defined |
| `retrieval/native/niyah_telemetry.c` | Host library | Appends event counters to a local file chosen by its caller, and does nothing unless enabled. It sends nothing. Only its test calls it |
| `tests/net_probe.c`, `model/tests/test_local_http.c` | Tests | Open sockets to show that isolation blocks them, and to test the local client |

**The crawler is a host tool and is not part of the operating system image.** The
check lists the inputs of both image builds with a dry run of their make rules.
Every input must be under `hadeed/`, except `asm/src/gemm_i8.s`, and no source
under `hadeed/` may include a file of a host component.

## What the check fails on

It scans every text file in the tree except Markdown documents, licence texts,
`docs/images/`, run records under `autopilot/`, build output directories, and
the check, its test and its list.

| Category | Matches |
|---|---|
| `net` | Socket, name lookup and HTTP library calls and headers, network libraries, managed network classes, download commands and build time fetches, network module imports and socket system call names |
| `nic` | The PCI configuration ports and the names of some common network cards: network card driver code |
| `host` | Addresses with a network scheme, IPv4 and quoted IPv6 literals, quoted names ending in a common domain suffix, and the wildcard and loopback address constants |
| `ident` | Names that suggest telemetry, analytics, crash upload, update checks, device or installation identifiers, beacons or usage statistics |

A match is allowed only by a line in
[`tests/telemetry-allowlist.tsv`](../tests/telemetry-allowlist.tsv) with a path,
a category, a digest of the matches and a written reason. Adding, removing or
changing a match changes the digest. A line that no longer applies also fails.
One directory entry covers the vendored bidirectional text library.

Two rules have no exception:

- A `net` or `ident` match in a file that goes into an operating system image
  fails even with a list entry. Network card driver code (`nic`) in an image
  source needs a reviewed list entry, like any other match.
- Every emulator start found in the tree must carry either `-nic none`, or a
  user network backend with `restrict=on` (`-netdev user,...,restrict=on`),
  which gives the guest no route to the host or beyond. Any other backend, or a
  network card without an isolated backend, fails. The boot tests start with
  `-nic none`: `hadeed/tests/boot.sh`, run by `make check`, and
  `hadeed/desktop/check.cpp`, run by the desktop check. `make -C hadeed -f
  desktop/Makefile net-boot` starts the desktop image once with each supported
  card on an isolated user network to test the drivers. `net-stack-boot` does
  the same with QEMU's own DHCP server, and `guestfwd` rules that hand TCP
  connections to one test address on ports 53 and 80 to `tests/net_responder.c`
  through its standard input and output; the DNS server that QEMU would
  forward to the host's resolver is never queried. `net-stack-test` runs the
  stack on the host between two simulated interfaces, with no socket.

## What a pass shows

For the files in the tree at the time of the run: the patterns above match
nothing outside the reviewed list; no socket, HTTP or identifier match is in an
image source, and network card code there is reviewed; the image builds take no
input from a host component; and every emulator start the check recognizes
removes the network card or isolates it. A passing boot test shows
that the image reaches its success state on a machine without a network card.

## What it cannot show

- It matches text. Names or addresses assembled at run time, split or encoded
  strings, addresses written as numbers or bytes, macros that hide a call, and
  identifiers with other names pass.
- Raw system calls by number, in assembly or through a generic call function,
  are not matched. A driver that reaches a card through memory mapped registers
  under other names is not matched.
- It does not read binary files, such as fonts, images or model weights.
- It does not look inside anything outside the tree: the C library, the
  compiler, build tools and their own reporting, the libraries and runtime used
  by the desktop client in `retrieval/ui`, or model files obtained later.
- It reads sources, not behaviour. Booting without a network card shows that the
  image does not need one. The desktop image does drive a supported card when
  one is present; what it then sends is what the code in `kernel/net_dev.c`,
  `kernel/net_stack.c`, `kernel/dhcp.c`, `kernel/tcp.c`, `kernel/dns.c` and
  `kernel/http.c` sends, which this check does not trace. After `dhcp` on a
  real network the machine is visible there: its MAC address goes to the DHCP
  server, names typed into `resolve`, `ping` or `fetch` go to the leased DNS
  server in clear text, and `fetch` traffic is plain HTTP that anyone on the
  path can read and change. A real
  machine has firmware, boot ROMs and management hardware that can use the
  network and that this repository does not control.
- A build that skips `make check` skips this check, and anyone who can edit the
  sources can edit the list. Review changes to the list.
- An emulator started through a script variable with none of the recognized
  options, or by a tool outside the tree, is not seen.
- A future user program loader changes the question. What a loaded program may
  do will depend on the system call interface, which does not exist yet.

For one host tool there is also a run time observation: `make
check-dalw-offline` traces the search command line tool inside an isolated
network namespace. It is not part of `make check`. See
[dalw-offline-check.md](dalw-offline-check.md).
