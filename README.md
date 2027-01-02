# NATIVE

**Hadeed is an Arabic-first desktop that boots without a host operating
system.** It runs in QEMU today, offline unless you give it a network card: Arabic and English layouts, light
and dark themes, a terminal, a memory window, and a document window that
opens text and images from a read-only FAT32 disk. No account. No
subscription to keep it running.

حديد: سطح مكتب عربي أولًا، يقلع بدون نظام مضيف، ويشتغل اليوم في QEMU.

> **Observed 2026-12-30:** Gemma 4 31B (`G4Q1`, 17.27 GB streamed from a
> read-only `virtio-blk` disk) running inside Hadeed under QEMU/KVM (12 vCPUs,
> 512 MiB guest RAM, AVX2, no host OS in the guest):
>
> ```text
> prompt: عاصمة السعودية هي
> output: الرياض.
>
> SMP_ONLINE 12/12, workers=12, layers=60
> tok0 id=68890 (▁الرياض) ms=63922 bytes_read=17270895104
> tok1 id=236761 (.) ms=50095 bytes_read=34541776896
> G4_FULL_BOOT ok=1, POWER_OFF
> log sha256: d2bc46418018795f0e1d22eee7214980d06c40c616d3fd79b7bc5a0b1d37ac64
> ```
>
> Re-run: `./hadeed/fetch_vendor.sh` once (pinned third-party sources, not committed), then `make -C hadeed -f desktop/Makefile g4-full-boot G4Q_IMG=/path/to/model.g4q`. Reproduced 2027-01-02 with the same token IDs and byte counts at 86,337 ms / 87,332 ms; timings vary with host cache and load.

![Hadeed desktop](docs/images/hadeed-desktop.png)

Try the desktop:

~~~bash
./hadeed/fetch_vendor.sh
make -C hadeed -f desktop/Makefile run
~~~

Host requirements and controls are in the
[desktop README](hadeed/desktop/README.md). Verified claims and their checks
are in [STATUS.md](STATUS.md).

Honest limits: verified in QEMU, not yet on physical hardware. Theme,
language, and document edits are not saved across a reboot. This is not a
general Windows replacement.

Want a prepared package or a fixed-scope pilot instead of building it
yourself? See [COMMERCIAL.md](COMMERCIAL.md): pay once, optional
maintenance, no remote disablement.

## The rest of NATIVE

NATIVE contains an Arabic programming language that compiles to x86-64, two model runtimes written in C, a local text index, and a small BIOS kernel. The language tools and model runtimes run on the host. The kernel boots separately and runs its own memory and matrix checks.

## Niyah engine (C11)

A transformer engine in C11 with no dependency beyond the C library: BPE
tokenizer, CPU training (OpenMP and CUDA optional), generation, and a local
prompt server. Build and test it with one command (CMake 3.20+, a C11 compiler):

~~~sh
cmake -S engine -B build/engine -DCMAKE_BUILD_TYPE=Release && cmake --build build/engine -j && ctest --test-dir build/engine
~~~

Tests run locally before every push that touches `engine/`:
`scripts/ci_local.sh` builds with gcc, clang, ASan+UBSan and OpenMP and runs
`ctest` on each (install the hook once with
`ln -sf ../../scripts/pre-push .git/hooks/pre-push`).

Tokenizer v1 vs v2, measured on 12 CPU threads with a 37.6 MB Arabic + code
corpus ([full table and caveats](engine/docs/TOKENIZER_V2.md#benchmark-2026-12-22)):

| | v1 | v2 |
| --- | --- | --- |
| Train 37.6 MB → 32,768 vocab | 62.3 s, 1,559 MB peak | 3.4 s, 186 MB peak |
| Train 2.07 GB, streamed | not run | 23.8 s, 190 MB peak |
| Encode, 1 / 12 threads | 3.1 MB/s / single-threaded | 55 / 333 MB/s |
| Code, tokens per KB (fewer is better) | **181.5** | 339.0 |
| Arabic, tokens per KB (fewer is better) | **153.4** | 168.2 |

v2 trains and encodes much faster and adds reserved tokens for tool calls,
files and chat roles; v1 still packs text into fewer tokens, because its
merges cross spaces and line breaks.

From text to a reply in about 8 seconds on a 6-core desktop CPU (this checks
the pipeline; 30 updates produce noise, not language). It works in `build/demo`:

~~~sh
mkdir -p build/demo && cd build/demo && N=../engine
cat ../../README.md ../../engine/README.md ../../engine/docs/*.md > corpus.txt
$N/niyah tokenizer-train --corpus corpus.txt --tokenizer-out tok.bin --target-vocab 2000 --min-pair-frequency 2
$N/niyah shard --tokenizer tok.bin --corpus corpus.txt --shard-out shard.bin --sequence-length 128
$N/niyah-train new --tokenizer tok.bin --shard shard.bin --checkpoint-out m.ckpt --cursor-out m.cursor \
  --updates 30 --batch-size 4 --accumulation-steps 1 --model-seed 1 --data-seed 1 --context-length 160 \
  --embedding-dim 64 --layers 2 --heads 4 --kv-heads 4 --ffn-hidden-dim 256 --rms-norm-eps 1e-5 \
  --tie-word-embeddings 1 --learning-rate 3e-3 --beta1 0.9 --beta2 0.95 --epsilon 1e-8 \
  --weight-decay 0.1 --max-grad-norm 1 --warmup-steps 5
$N/niyah run --tokenizer tok.bin --checkpoint m.ckpt --prompt "The engine" --max-new-tokens 24 --temperature 0
~~~

Output files must not exist yet: delete `build/demo` to rerun. The full guide is in
[engine/README.md](engine/README.md).

| Part | License |
| --- | --- |
| Niyah engine (`engine/`) | [AGPL-3.0-only](engine/LICENSE), or a paid [commercial license](COMMERCIAL.md) |
| Hadeed kernel and desktop, language, Ribat | MIT (see [NOTICE.md](NOTICE.md)) |
| Other original NATIVE material | [MIRROR LICENSE v1.0](LICENSE) |
| Third-party files | Their own licenses, listed in [NOTICE.md](NOTICE.md) |

## Build and run

Use x86-64 Linux or WSL. The host build needs C11 and C++17 compilers, static C and math libraries, Make, CMake 3.20 or later, GNU binutils, NASM, and the WebAssembly Binary Toolkit (`wabt`). The boot test uses `qemu-system-x86_64`. Build on a Linux filesystem, including when using WSL.

~~~sh
make -j2
lang/niyahrun lang/examples/factorial.niy
build/engine/niyah calc '10/4'
~~~

The interpreter prints `RESULT=720`. The calculator prints `5/2`.

## Search the documentation

This example builds a searchable index from ten Markdown files in the checkout. It records each source path, byte length, and SHA-256 digest. Use --replace to rebuild an existing output path.

~~~sh
mkdir -p build
sh retrieval/index-docs.sh --replace build/manual.dalw
retrieval/lowlevel/dalw-cli verify build/manual.dalw
retrieval/lowlevel/dalw-cli search build/manual.dalw 5 checkpoint
~~~

`search` requires every parsed term. `search-any` ranks documents containing at least one. Both use the first 32 distinct query terms. Arabic queries use stemming by default. Set `DALW_EXACT=1` for surface forms or `DALW_EXACT=0` for stemming. The `search-any` receipts list the query term hashes in `terms` and the hashes present in that document in `matched_terms`. The desktop option is **Match any word**.

`dalw-cli verify SHARD EXPECTED_BODY_SHA256` compares the verified body with a 64-digit hexadecimal digest you kept separately. Use the `sha256` value printed by `verify` on a trusted copy. The final 32 trailer bytes are excluded from the digest. Set `DALW_VERIFY=1` to check the trailer during a command-line search. Without it, a shard is still refused when its length does not match its document table, as after truncation or appended bytes.

Both `info` and `verify` exit with an error if the shard report cannot be written to stdout.
The [local Arabic generation check](docs/dalw-arabic-generation.md) records prompt settings, retrieved byte ranges, answers and abstention failures.

Each matching document produces one line of JSON with its title, source, score, and receipt ID. To index your own UTF-8 TSV, use `dalw-cli index OUT.dalw IN.tsv`. Each row contains the source URL, title, source filename, byte offset, byte length, digest, and text. Offsets and lengths are unsigned decimal integers. The first invalid row stops the import. Add `--skip-invalid` to report and skip malformed rows.

### Inspect an index

~~~sh
cli=retrieval/lowlevel/dalw-cli
printf '%s\n' 'matrix' 'matrix kernel' | "$cli" batch-match build/manual.dalw
"$cli" fingerprints build/manual.dalw > manual-fingerprints.jsonl
"$cli" duplicates build/manual.dalw 3
"$cli" cite build/manual.dalw 0 README.md 'NATIVE contains'
~~~

`batch-match` reads one query per line and writes the matching document numbers in ascending order. It uses the existing postings by default. For repeated queries in one process, `--rows` builds bit rows once and checks candidates against the postings.

`fingerprints` exports a shard digest and a 64-bit SimHash for each nonempty document. Empty documents have a null fingerprint. `duplicates` lists document pairs within a Hamming distance of 0 to 3. Both document numbers refer to insertion order in this shard.

`cite` checks the SHA-256 of the document's recorded byte range in the file you supply. It reports the first literal match as a zero-based byte offset from the start of that file and a byte length. A missing quote, missing digest or changed source returns a failure.

### Terminal progress

Build `build/think` with `make build/think` on Linux or `tools\build-think.cmd` in a Windows x64 Visual Studio developer prompt. In a pipeline it copies stdin to stdout. Use `--count` to write the final byte count to stderr. `--demo` displays one cycle. Run `think run --help` for task mode.

The [agent guide](docs/agents.md) shows how to watch a growing file, wait for the writer's completion record, and add an agent to an active run by publishing its manifest.

### Desktop search

The desktop client opens local `.dalw` files and searches one or more indexes together. It supports Arabic and English. To build on x64 Windows, install the .NET 8 desktop SDK and an x86-64 MinGW C compiler in WSL. Run these commands from a Windows checkout. The build script uses the default WSL distribution and accepts an optional `-Distribution` argument.

~~~powershell
.\retrieval\ui\build.ps1
.\retrieval\ui\Niyah.App\bin\Release\net8.0-windows\Niyah.App.exe --language en
~~~

![Desktop search results for checkpoint in the project documentation](docs/images/local-search.png)

## Components

| Directory | Contents |
| --- | --- |
| `lang/` | Lexer, scalar type checker, interpreter, Linux ELF compiler, and a fixed-shape tensor frontend |
| `asm/` | Integer matrix kernels, an Arabic morphology codec, exact fractions, and byte-level model programs |
| `engine/` | FP32 transformer, tokenizer, optimizer, training checkpoints, and generation CLI. CPU is the default backend. OpenMP and CUDA are optional |
| `model/` | Raw FP32 model training and inference, a mapped GGUF decoder, and local query and proof tools |
| `retrieval/` | Index builder, search API, command-line tools, and desktop client |
| `hadeed/` | BIOS bootloader and x86-64 kernel with timer interrupts, page and heap allocators, a signed matrix self-test, and a desktop image with light and dark themes and English and Arabic layouts. See [the desktop](hadeed/desktop/README.md). |
| `ribat/` | Typed object IDs, streaming SHA-256 and versioned in-memory capabilities. See [Ribat in NATIVE](docs/ribat.md). |

## Verification

~~~sh
make check
make check-memory
~~~

`make check` runs the host tests, compares generated programs with the interpreter, checks static ELF linkage, and boots the kernel in QEMU. `make check-memory` rebuilds the host C and C++ tests with address and undefined-behavior checks. Both commands generate their own test data.

[Architecture](docs/architecture.md) · [Language reference](lang/docs/language.md) · [Engine commands](engine/docs/CLI.md) · [Verification](docs/verification.md) · [License notices](NOTICE.md)
