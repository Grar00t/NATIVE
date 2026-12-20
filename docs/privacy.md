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
| `hadeed/` desktop image | The operating system | Polled drivers for the Intel 82540EM (`kernel/e1000.c`) and legacy VirtIO network cards (`kernel/virtio_net.c`), and a small IPv4 stack (`kernel/net_stack.c`): ARP, ICMP echo replies and a UDP port dispatcher. No DNS, TCP or HTTP, and no socket calls. The interface gets the fixed QEMU user network address 10.0.2.15/24 with gateway 10.0.2.2. It only answers ARP and ping traffic addressed to it; it sends nothing on its own. The one exception is the gateway self test (one ARP request and up to three pings to the gateway), which runs only when QEMU passes the fw_cfg file `opt/hadeed/net-test`; on bare hardware the kernel never reads fw_cfg |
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
  card on an isolated user network to test the drivers.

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
  one is present; what it then sends is what the code in `kernel/net_dev.c` and
  `kernel/net_stack.c` sends, which this check does not trace. On a real
  network the fixed address 10.0.2.15 may belong to another machine. A real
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
