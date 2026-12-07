# Local verification

Run from the repository root on x86-64 Linux or WSL.

| Command | Checks |
|---|---|
| `make check-host` | Engine, model training and loading, language interpreter and compiler, integer matrix kernels, search APIs and static ELF linkage |
| `make verify-nexus` | Three kernels. The two INT8 matrix kernels run on three paths each: a scalar oracle, AVX2 `vpmaddwd` and AMX `TDPBSSD`. The 16x64 by 64x16 matrix product checks its oracle on seven fixed inputs, then 4,096 fixed-seed inputs must match bit for bit. The attention-score kernel (Q·Kᵀ over the K cache, `docs/specs/nexus-phase1-attention.md`) must reject six T values outside its contract without writing, match seven closed-form inputs and four probes that read every dimension of every key, then match bit for bit on 4,096 inputs covering all sixteen valid T. The integer softmax kernel has a scalar and an AVX2 path. Its 256-entry exponential table must match x87 `F2XM1`, and it must reject 15 bad (T, M, causal position) triples without writing. It must match nine closed-form cases and every exponent step from 0 to 5,888, then 12,288 random cases against a reference model in the verifier, with masked keys 0, row sums within T/2 + 1 of 65,535, order, shift and reversal checks, and at most 0.001 error per element against an x87 softmax. The AVX2 path must match the scalar path bit for bit. Output buffers are poisoned, and bytes past the result must stay poisoned. A missing AVX2 or AMX path is reported and exits 77, which the target accepts unless `NEXUS_REQUIRE_AMX=1`. `make check-host` runs it |
| `make verify-nexus-mutants` | 45 one-line defects in the nexus kernels, among them K-cache layout errors, unsigned reads, a dropped `TILESTORED`, a removed softmax clamp or rounding constant, a changed table entry, causal mask errors, wrong strides and loosened contract checks. Each must make its verifier fail when built with GNU as and with clang; a mutant that changes no line or more than one line fails the run. Needs clang and a host with AVX2 and AMX |
| `make verify-nexus-toolchains` | Builds the nexus verifiers twice, assembled by GNU as and by clang, each linked by the same `ld` command, and requires byte-identical files. Needs clang |
| `make check-boot` | BIOS boot at 16, 64 and 320 MiB, timer interrupts, page allocation and mapping, heap reuse, matrix multiplication and guest exit 33 |
| `make test-qkv-gradients` | C11 finite differences for all three attention projections, finite 240-epoch checkpoints, and the second training step on a one-example corpus |
| `make -C hadeed -f desktop/Makefile check` | Desktop text layout with golden images, icon source parser, and the QEMU desktop: PS/2 input, theme pixel rectangles and Arabic text on screen. `make check-host` runs the text test only; it needs FreeType on the host |
| `make check-local-only` | Rejects workflow YAML in the checkout |
| `make check-memory` | Host C and C++ tests under AddressSanitizer and UndefinedBehaviorSanitizer in a temporary build tree |
| `make check-dalw-offline` | Arabic index, search, citation and shard pin under strace in a new network namespace, a traced control connection that must fail, a changed source byte that must fail citation, and a file audit. Without strace or a namespace it reports `UNMEASURED` and fails. Evidence stays in `build/dalw-offline`. See [Offline citation check](dalw-offline-check.md) |
| `make check` | Host tests followed by guest boot |

For one guest RAM size run `make -C hadeed runtime-test BOOT_RAM_MB=64`. The guest reports the page count after reserving the first 2 MiB. Physical allocation covers up to 256 MiB. The hosted allocator test also supplies overlapping, disabled, misaligned and out-of-range firmware entries.

Run `make -B -C hadeed EXTRA_CFLAGS=-fcf-protection=branch trace-verify` to check an image with branch protection enabled. The verifier recognizes the four-byte ENDBR64 function entry and checks the PIC and PIT instructions immediately after it. The boot test requires at least three timer interrupts.

To check the assembly trainer on a separate corpus, run `make -C asm test-training TRAINING_DATA=/absolute/path/to/data`. The directory must contain `corpus.txt` and `heldout.txt`, each longer than eight bytes. The target trains for 240 epochs, checks every exported FP32 parameter, and prints the training and held-out losses scaled by 1,000.

The trainer in `model/` reads two Arabic records and exports a checkpoint. The test repeats training with the same seed, CRLF and blank lines, compares both files byte for byte, then maps the checkpoint into the engine. The identity checks accept its SHA-256 and reject changed digests. To check another model of the reference shape as well, set both `NIYAH_MMAP_MODEL_PATH` (absolute path) and `NIYAH_MMAP_MODEL_SHA256`.

Model-file cases cover truncated and trailing bytes, unsupported versions, concurrent readers, and failures during allocation and publication. The failed-save case reopens the previous file and compares its bytes.

The search regressions cover Arabic paths and text, 64 indexes, result metadata larger than 16 KiB, invalid TSV offsets and lengths, read failures and existing output files. The in-memory index tests also exercise tied scores, empty documents, full-length text, and retrying after a failed allocation. HTML extraction tests cover quoted attributes, comments, script and style contents, and link limits. The URL tests include the normal and abnormal reference examples of RFC 3986, section 5.4, and reject links with other schemes such as `mailto:` and `javascript:`. The robots tests cover RFC 9309 groups, rule precedence and wildcards, and files with CRLF line endings or comments. The crawl frontier tests check that a URL already crawled is not queued again. The SSRF guard tests cover IPv4 and IPv6 ranges that must not be fetched, including IPv4 addresses carried inside IPv6 forms. IPv6 addresses outside global unicast and the two checked translation prefixes are refused. Extraction tests also cover the `base` element, link resolution, numeric character references and empty comments. The robots tests include percent-encoding comparison for non-ASCII paths.

The tree has no HTTP fetcher: `retrieval/native/niyah_web.h` declares one that no source implements. Redirects, response size and time limits, charset detection and the use of the address guard on live connections are therefore untested.

### Search measurements

Run `make bench-search` to time queries after building a 3,072-document fixture. Each row reports the median of 11 warm batches in nanoseconds per query. Timing excludes process startup, index construction, shard verification and output. The in-memory API sums matching query terms. The default shard search requires all distinct query terms. The optional any-word search sums BM25 contributions for the terms present in each document. Its regression test compares both modes with an exhaustive per-document scorer at six result limits.

For a result comparison, build the same harness against both revisions and run each binary with `--dump`. Use `cmp` on the two outputs. The dump contains document IDs, hexadecimal floating-point scores and the leading source receipt at six result limits. Arabic token-boundary changes and malformed UTF-8 have separate regression cases. The fixture measures latency and result parity. Relevance evaluation requires queries with independently judged documents.

The in-memory index uses 16-slot hash groups to look up terms and document IDs. Seven hash bits filter candidate keys before the full comparison. The scorer accumulates postings in windows of 256 document ordinals and visits only occupied windows. The public in-memory index structure has grown. Recompile applications that allocate it. Existing version 2 shard files use the same on-disk format.

On Windows, `retrieval/ui/build.ps1` builds the native search DLL, the desktop client and the command-line probe. Model weights and generated indexes are local test outputs.

### Batch matching and document fingerprints

The batch index has three banks of 1,024 rows. A rank-zero word covers 64 documents. The next two ranks fold two and four words by OR, preserving the bit position within each word. Every term uses rank zero. Terms present in at most one eighth of the documents also use rank one. Terms present in at most one sixty-fourth use all three. The number of words examined grows with the shard. Each surviving document must pass exact posting membership for every query term.

To compare the two paths, run `batch-match` with and without `--rows` on the same input file and compare stdout with `cmp`. Stderr reports setup and batch time separately. The batch time includes parsing and writing document IDs. The row path also reports the number of candidate IDs before verification.

SimHash uses every indexed term, including Arabic surface forms and stems. Each feature has integer weight `(1 + floor(log2(tf))) * (1 + floor(log2(N / df)))`. A positive vote sets the bit. A tie clears it. Four 16-bit bands select candidate pairs. The Hamming check uses POPCNT on x86-64 CPUs that support it. The portable path stops counting once the distance exceeds the requested radius. The export records the index digest because document frequencies depend on the shard. A distance threshold requires evaluation on labeled examples before use for deduplication.

The C11 regression constructs rank-row collisions, exercises the 64- and 128-document boundaries, and compares the exact IDs against a document-by-term table. A separate exhaustive pair comparison checks each radius from 0 through 3. Source tests cover Arabic text across a read-buffer boundary and a source changed after the quoted bytes.
