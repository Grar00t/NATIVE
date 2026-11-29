# Offline citation check

`make check-dalw-offline` tests whether `dalw-cli` can index, search, cite and verify an Arabic passage with no network access, and whether it refuses a citation after one byte of the source changes. The figures and numbers below come from a run on 29 November 2026 at commit c6b05be.

~~~sh
make check-dalw-offline
~~~

The target needs a working `strace` and either root or unprivileged user namespaces. Before the first run it traces a shell. An installed `strace` that cannot trace, for example because a seccomp policy refuses `ptrace`, counts as missing and its error is printed. Without a tracer or a namespace the script still runs both citation cases, reports network coverage and the file audit as `UNMEASURED`, prints `null` for the counts it could not take and exits 1. For that reason it is not part of `make check`. Each run replaces `build/dalw-offline/`, which keeps the traces, the output and exit code of every command, and `harness/summary.txt`.

## Passage

![Byte layout of offsets 2166 to 2206 in docs/dalw-arabic-generation.md. The quote 4173 sits at 2200 to 2203 and the period at 2204, which the tamper case changes to an exclamation mark](images/dalw-offline-bytes.svg)

The passage «رمز خزانة سدرة هو 4173.» occupies bytes 2168 to 2204 of `docs/dalw-arabic-generation.md`. The byte 24 mentioned in that document refers to the source file of the 26 November evaluation, not to this file. The script finds the only copy of the passage between guillemets and checks it against values written into the script: 37 bytes, SHA-256 `a7b544b2565492404f40a743944dbeda640ec6d31f6cef834ca4abb156b2a1db`, and `4173` at passage bytes 32 to 35. None of these values come from `dalw-cli`.

The index holds three documents. The first two are the other guillemet passages in the same file, «من هو مخترع المحرك البخاري؟» and «جيمس واط». With one document the expected ID would always be 0. With three, the search has to return document 2.

## Intact citation

| Command | Exit | Checked against |
|---|---|---|
| `index sidra.dalw corpus.tsv` | 0 | 3 documents indexed |
| `search sidra.dalw 10 سدرة` | 0 | One hit: document 2, offset 2168, length 37 and the passage SHA-256 |
| `cite sidra.dalw 2 docs/dalw-arabic-generation.md 4173` | 0 | A receipt built by the script, and the 4 bytes read at the receipt offset |
| `verify sidra.dalw 367c…b273` | 0 | A pin computed with `sha256sum` |
| `verify` with the last pin digit changed | 1 | No stdout, `shard differs from the expected digest` on stderr |

The receipt:

~~~json
{"shard":"367c67089ffbb245ceb61364041fa5b0cb3e9dd847537fb4eeb84e8ae17ab273","doc":2,"source_sha256":"a7b544b2565492404f40a743944dbeda640ec6d31f6cef834ca4abb156b2a1db","source_offset":2168,"source_length":37,"offset":2200,"length":4}
~~~

A shard ends with the SHA-256 of all preceding bytes. The pin is `sha256sum` of the first 1,674 of the 1,706 shard bytes, so `verify` is checked against a digest that `dalw-cli` did not print.

## Tamper case

The script copies the source to `$EV/workspace/docs/dalw-arabic-generation.md` and changes byte 2204 from `.` to `!`. `cmp -l` reports that single byte. The file name, the file size, the shard and the digits `4173` stay the same.

| Run | Exit | Stdout | Stderr |
|---|---|---|---|
| `verify` with the same pin | 0 | `docs=3 terms=21 tokens=12 bytes=1706 verified=1 sha256=367c…b273` | empty |
| `cite` against the changed copy | 1 | empty | `source digest mismatch` |
| `cite` after restoring the period | 0 | identical to the intact receipt | empty |

The shard does not contain the source file, so the pinned verification still passes. `cite` reads the recorded range, hashes it and rejects a mismatch before it looks for the quote. The changed period fails the citation even though the cited digits did not change.

## Network

![make check-dalw-offline runs the script in a new network namespace. Inside it, strace follows a network probe before and after eight dalw-cli runs. The evidence directory lists what dalw-cli wrote and what the script wrote](images/dalw-offline-run.svg)

The script runs itself again under `unshare -n`. The new namespace has only `lo`, which is down, and no IPv4 routes. This kernel has no IPv6 stack. On a kernel with IPv6, a new namespace lists two default routes on `lo` with the reject flag, `RTF_REJECT`. They refuse traffic, so isolation fails only on a default route without that flag. The route parser must classify three fixed tables correctly before its reading of the kernel counts. Each `dalw-cli` run starts with an empty environment apart from `HOME` and `PATH`, reads stdin from `/dev/null` and runs under `strace -f -ff`, which writes one trace per process.

`build/net-probe` is the control. It connects to 192.0.2.1 port 80, and a forked child tries 2001:db8::1 port 80. Both addresses are reserved for documentation. The IPv4 attempt must fail with `ENETUNREACH`. The IPv6 attempt counts as refused when `socket` fails with `EAFNOSUPPORT`, because the kernel has no IPv6, or when `connect` fails with `ENETUNREACH` or `EADDRNOTAVAIL`, because the namespace has no route or no usable IPv6 source address. Without a working tracer the probe still runs and its exit code is recorded, but the trace counts print `null` and the checks that need a trace are skipped. The probe runs through the same wrapper before and after the `dalw-cli` runs:

~~~
connect(3, {sa_family=AF_INET, sin_port=htons(80), sin_addr=inet_addr("192.0.2.1")}, 16) = -1 ENETUNREACH (Network is unreachable)
socket(AF_INET6, SOCK_STREAM, IPPROTO_IP) = -1 EAFNOSUPPORT (Address family not supported by protocol)
~~~

The counter that finds 3 socket operations in each probe run finds none in any of the 8 `dalw-cli` runs, and none of those runs started a child process. The probe never runs outside a namespace, so the check sends no packets from the host.

## Files

`dalw-cli` created one file, `work/sidra.dalw`, with `openat(AT_FDCWD, "sidra.dalw", O_WRONLY|O_CREAT|O_EXCL|O_TRUNC, 0666)`. Directory snapshots taken before and after each run show the same single change, and HOME stayed empty. The only files opened for reading were the TSV, the shard and the two copies of the source. No traced path refers to SQLite.

## Failure tests

The script was run against these broken setups. Each one made it exit 1.

| Setup | Result |
|---|---|
| Wrapper that runs the probe before `dalw-cli` | `ATTEMPTS_OBSERVED`, 24 socket operations counted although all failed |
| Wrapper that writes `$HOME/.dalw-cache` | File audit `INCONSISTENT` |
| `cite` that always reads the unchanged source | Tamper case fails: exit 0 with a receipt |
| `cite` that reports offset 2199 | Intact case fails: the bytes at 2199 are not `4173` |
| `STRACE=/nonexistent` | Both citation cases pass, network `UNMEASURED` with attempt count `null`, 8 control checks skipped |
| `strace` installed, `ptrace` refused by a seccomp filter | Both citation cases pass, network and file audit `UNMEASURED`, `PTRACE_TRACEME: Operation not permitted` printed, probe exit 0 recorded, 8 control checks skipped and none failed |
| IPv6 `connect` returns `EINPROGRESS`, as on a routed network | IPv6 control check fails, probe exits 1 |
| IPv6 `connect` returns `EAFNOSUPPORT` | IPv6 control check fails: that error is accepted only from `socket` |
| `UNSHARE=/nonexistent` | Network `UNMEASURED`, probe not started, 10 control checks skipped |

The route parser was also given an IPv6 table with the two reject defaults from a new namespace, which counts as isolated, and tables with a gateway default or an unreadable flags field, which do not. With IPv6 `connect` forced to return `EADDRNOTAVAIL`, as in a new namespace on a kernel with IPv6, the control passes and the network result is `VERIFIED_OFFLINE`. The forced errors came from a seccomp filter on a probe whose IPv6 child uses an IPv4 socket, so that strace records a real `connect` with an IPv6 address on this kernel.

## Reported run on a kernel with IPv6

On 29 November 2026 the target was run at commit 5cb68ba, the merge of these changes, inside a Debian x86-64 guest under QEMU. The guest kernel had IPv6, `ptrace` worked and strace was version 6.13. The results below were reported with an evidence archive, `NATIVE-5cb68ba-Dalw-IPv6-ptrace-proof.zip`, SHA-256 `ad02e93a65bc077c0bb17c90fa43ea838d56cecc2c43a8d640077c1701e07976`. The archive was not checked when this page was written.

- `make check-dalw-offline` exited 0 and reported `VERIFIED_OFFLINE`.
- Separately, strace recorded a successful TCP connection on `::1` with one byte sent each way, so the guest's IPv6 stack worked.
- In the isolated namespace, the probe's forked child connected to 2001:db8::1 and failed with `EADDRNOTAVAIL`, before and after the `dalw-cli` runs.
- The 8 `dalw-cli` runs were traced and made no network system calls. `sidra.dalw` was the only file written in the checked working directory and HOME.
- The quote was read at byte 2200 with length 4. After the period at byte 2204 changed, `cite` exited 1 without a receipt. Restoring the period gave the same receipt byte for byte.
- On the QEMU host, where `ptrace` was blocked, the check reported `UNMEASURED` with attempt count `null` and `make` exited 2.

## Limits

A matching SHA-256 shows that two byte ranges are equal. It does not show who wrote the passage or that 4173 answers the question correctly.

strace records the system calls of the traced processes. The result covers `index`, `search`, `cite` and `verify` on these inputs. `search-any`, `batch-match`, `duplicates` and `fingerprints` did not run.

In the container used for the main run the kernel has no IPv6 support, so the IPv6 attempt failed when the socket was created and no IPv6 `connect` was traced there. The IPv4 attempt is the evidence that its namespace has no route. The reported run on a kernel with IPv6 covers the `connect` path.

Measured with strace 6.8 on Linux 6.18.44 x86-64, running as root. `dalw-cli` SHA-256 `ca40b1e865a85a5015017ab204026e1691e881828a711f23405629144049d116`, source file SHA-256 `e600c8a90be06d868b7b0e135ca4c3e7b1fa1ed0a576b40822ef3d492d04628e`.
