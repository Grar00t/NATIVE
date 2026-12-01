# Fixed-capacity verification

This is a new C11 module. The audited NATIVE base commit
`14b2e45d3ebc251573cbf6d53b3cd07523d76b48` contains no Rust crate, MMR
implementation, or XDP program. Its KSpike reference is the host JSON FFI
contract in `model/include/casper_ffi.h`. No existing Rust proof vulnerability
was reproduced or patched.

## MMR contract

`mmr.h` exports append, root calculation, and proof verification. All mutable
storage belongs to the caller. There is no allocator, OS call, file access,
clock, or network operation in `mmr.c` or `sha256.c`.

| Object | Capacity or size on the tested x86-64 C ABI |
|---|---:|
| Record / digest | 32 bytes |
| Height slots | 16 |
| Maximum records | 65,535 |
| `MmrState` | 516 bytes |
| `MmrProof` | 1,044 bytes |
| `MmrWorkspace` | 324 bytes |
| `KSpikePolicy` | 40 bytes |
| `KSpikeScratch` | 1,400 bytes per CPU |

Bit `h` of `leaf_count` determines whether height `h` is occupied. An occupied
all-zero digest participates in append and bagging. Unoccupied state slots and
unused proof slots must contain zero bytes. Digest content never substitutes
for occupancy or the bag's initialized flag.

Proof peaks appear in descending height order, including the target peak.
Siblings appear from the leaf upward. The verifier derives the target peak,
its index in the bag, sibling count, and total peak count from `leaf_count`
and `leaf_index`. Supplied metadata must match. Roots and proofs share one
bagging function. A full accumulator returns `MMR_FULL` without mutation.

SHA-256 inputs are domain separated:

| Operation | Bytes hashed |
|---|---|
| Leaf | `00 || record[32]` |
| Internal node | `01 || left[32] || right[32]` |
| Bag join | `02 || left[32] || right[32]` |
| Root | `03 || BE32(leaf_count) || bag[32]` |

Bagging starts at the rightmost peak, then folds peaks to its left. An empty
bag is zero; its root is the root-domain hash with count zero. Empty inclusion
proofs are rejected. This defines a new format; it is not wire-compatible with
an unspecified preexisting MMR format.

The hash implementation accepts messages of at most 65 bytes and uses a
16-word circular schedule. It is not a general streaming SHA API. Expected
hashes in `oracle.py` come from Python's independent `hashlib` implementation.

## Local commands

```sh
make check-verification
make -C verification sanitize
make check-kspike-bpf
make check-kspike-kernel
make check
make check-memory
```

`check-verification` runs C tests, an independent Python oracle, a linked
`-nostdlib -static` executable with zero undefined symbols, and cleanup safety
tests. The freestanding executable exercises a valid proof, a false peak
mapping, an accepted KSP1 frame, and a forged frame. Its only OS operation is
the test entry point's exit system call. The library has no entry point.

The host build needs a C11 compiler, GNU binutils, Make, Bash, and Python 3.
There are no downloaded packages or build-time fetches. `sanitize` additionally
requires the compiler's ASan/UBSan runtime. LeakSanitizer cannot run under this
workspace's ptrace arrangement; the recorded ASan/UBSan run explicitly uses
`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1`. The default remains leak-enabled.

The BPF build separately requires a Clang build with the BPF target and Linux
UAPI headers. Override `BPF_CC` and `BPF_ARCH_INCLUDE` when needed. It targets
BPF ISA v3 and uses BTF maps, bounded loops and read-only hash constants; actual
kernel acceptance must be established on the intended kernel. BPF-specific bounded callbacks, typed global SHA subprograms and scalar
digest reduction constrain verifier exploration; unused host APIs are omitted.

`kernel_test.py` uses `bpftool`, BPF privileges, and an existing writable bpffs
mount. For each independent fixture policy it loads the object, initializes and
freezes the policy map, and compares actual `BPF_PROG_TEST_RUN` results. It
creates fresh pins and removes those pins afterward. It neither attaches an
interface nor uses live-frame mode. Fixtures shorter than the 14-byte Ethernet
header remain host-only because the kernel may reject them before XDP runs.
Missing tools, a rejected load, or a wrong action returns nonzero.

## Boundaries

The new verification core and packet parser have fixed storage and no dynamic
allocation calls. Existing model, retrieval and desktop components still have
heap allocations; this change does not convert those applications. No Rust
crate is introduced, so `no_std` / `no_main` attributes are not applicable.

The XDP policy applies only to the KSP1 Ethernet protocol specified in
[`kspike.h`](../kspike/kspike.h). See [KSpike](../kspike/README.md) for the map
ABI, VLAN behavior, trusted-root requirement, and replay limitation. Linux XDP
is not an implementation of Hadeed's NIC driver or process-execution policy.

Array maps allocate kernel memory when loaded; packet handling uses the
preallocated values. This does not eliminate CPU/memory traffic or establish
zero latency. Host tests do not prove verifier acceptance or NIC attachment.
Actual command exits and source digests are recorded in
[`receipt.json`](../autopilot/mmr-xdp/receipt.json) (initial revision) and
[`v8-receipt.json`](../autopilot/mmr-xdp/v8-receipt.json) (owner-reported
380 kernel XDP cases passed; no interface attached).

## Cleanup

```sh
./clean_native_repo.sh
./clean_native_repo.sh --apply
```

Dry-run is the default. The script removes only recognized untracked compiler
outputs and explicit generated paths within bounded build locations. It
preflights symlinks and protects both index-tracked and HEAD-tracked files.
Stop concurrent builds before applying. Unknown shards, datasets, and mock
source remain because filename matching does not establish that they are
disposable. No existing source or data file was removed in this change.

## Kernel references

- [Array map initialization and per-CPU storage](https://docs.kernel.org/bpf/map_array.html)
- [Kernel program test execution](https://docs.kernel.org/bpf/bpf_prog_run.html)
- [BPF verifier](https://docs.kernel.org/bpf/verifier.html)
- [XDP driver and generic paths](https://docs.kernel.org/networking/af_xdp.html)
