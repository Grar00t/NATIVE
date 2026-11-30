# Autopilot report, branch autopilot/20261130-071717

Status values: VERIFIED, BLOCKED, NOT_RUN. Log paths are relative to the repository root.
Logs, screenshots and scratch files are not committed (`autopilot/` is excluded from git).

## Decisions

1. The first `make check` failed on CMake caches copied from the original directory. I moved the
   ignored `build/` and `hadeed/build/` into `autopilot/tmp/stale/`, ran `make clean`, and used the
   clean run as the baseline. Nothing tracked changed.
2. `make check` includes short model unit trainings (a few steps on fixture text). They are the
   project's tests, so I ran them. CUDA is off by default in `engine/CMakeLists.txt`; no GPU job ran.
3. Tests create temporary directories with `mktemp` under `/tmp`. Setting `TMPDIR` on the command
   line needed approval, so the suites ran with their own defaults.
4. Local fixes to the owner's imported components (model, retrieval, hadeed) are edited in place,
   following the existing convention. Third-party files get separate patch files.
5. HawkScan (requested by a session hook) was not run: there is no running web application, no
   `HAWK_API_KEY`, and AGENTS.md says to keep verification local.
6. No sub-agents were used.
7. Permission denials, not retried by another route:
   - `nvcc --version` (presence checked with `which` only)
   - `git clean` (files moved into `autopilot/tmp/` instead of deleting them)
   - `curl` for the RFC texts, and the web reader tool. RFC 9309 and RFC 3986 rules used in the new
     tests come from the model's knowledge of those documents; they were not re-read in this run.
   - direct execution of the fuzz binaries (see Phase 2)
   - a combined command that read `.git/info/exclude` and git configuration
   Before the fuzzer denial, two helper scripts ran locally compiled code through `python3`
   (`autopilot/tmp/rulefault.py`, `autopilot/fuzz/url_diff.py`).

## Items

| Item | Status | Command | Exit | Log |
|---|---|---|---|---|
| Baseline `make check` on the tree as copied | VERIFIED (fails: stale CMake cache) | `make -j2 check` | 2 | autopilot/logs/00-baseline-check.log |
| Baseline `make check` after clean | VERIFIED | `make -j2 check` | 0 | autopilot/logs/02-baseline-check-clean.log |
| Baseline sanitizers | VERIFIED | `make check-memory` | 0 | autopilot/logs/03-baseline-check-memory.log |
| Baseline desktop check | VERIFIED | `timeout 300 make -j2 -C hadeed -f desktop/Makefile check` | 0 | autopilot/logs/04-baseline-desktop-check.log |
| Tools: qemu 10.2.1, clang-tidy 21.1.8, python 3.14.4, gcc 15.2.0 present; nvcc present (path only); bear missing | VERIFIED | `which ...` (exit 1 because bear is missing) | 1 | not saved |
| Shell syntax, 25 tracked scripts | VERIFIED | `sh -n <each>` | 0 | autopilot/logs/10-sh-n.log |
| Markdown relative links: 30 files, 0 broken; 11 files linked from nowhere (hadeed validation note, lang and ribat design notes), left in place | VERIFIED | `python3 autopilot/tmp/mdlinks.py` | 0 | autopilot/logs/11-md-links.log |
| Stray `engine/src/manticore-repo.noarch.deb` (came in with the snapshot commit) removed, `*.deb` ignored, commit 00319b3 | VERIFIED | `make -j2 check` | 0 | autopilot/logs/13-check-after-phase1-cleanup.log |
| Olive.c matches upstream e2a3edb byte for byte, MIT; added to import records, commit b8aee2e | VERIFIED | `cmp` + `sha256sum`; `make -j2 check` | 0 | autopilot/logs/13-check-after-phase1-cleanup.log (cmp output not saved) |
| Compile database: 202 commands, 191 of 211 tracked C/C++ files. Not covered: CUDA tests and bench, Windows-only files, olive.c (included by the desktop), one duplicate upstream copy | VERIFIED | `python3 autopilot/tmp/analyze.py` | 0 | autopilot/logs/14-analysis-summary.log |
| clang-tidy and gcc -fanalyzer findings | VERIFIED (run); triage below | same | 0 | autopilot/logs/15-clang-tidy.log, 16-gcc-fanalyzer.log, 19-clang-tidy-rerun.log |
| Tokenizer rewrote overlong UTF-8 (found while reading a flagged file), commit a5d1ae2 | VERIFIED red then green | `make -j2 -C model check` | 2, then 0 | autopilot/logs/17-tokenizer-red.log, 18-tokenizer-green.log |
| 95b7787 header dependencies, cherry-picked as 2d53df4 | VERIFIED red then green | `make -q ... test_niyah_crawler` after `touch`; `make -j2 -C retrieval/native test` | 0 (stale), 0 | autopilot/logs/20-native-header-red.log, 21-cherry-95b7787.log |
| ca8765d URL, robots, frontier, SSRF, cherry-picked as 73531bd | VERIFIED red then green | `ctest --test-dir autopilot/tmp/build-search`; `make -C retrieval/native test` | 8 and 2, then 0 | autopilot/logs/22-ca8765d-red.log, 23-ca8765d-native-red.log, 24-cherry-ca8765d.log |
| 1f8c772 smoke crash fix, cherry-picked as 2f5fa2e | VERIFIED | `python3 autopilot/tmp/rulefault.py` (forced parse failure) | before: SIGSEGV; after: 12 reported failures | autopilot/logs/25-rule-smoke-red.log, 26-rule-smoke-green.log |
| bcb2f9b smoke suite in model check, cherry-picked as d3e2c67 | VERIFIED | `make -j2 -C model check` | 0 | autopilot/logs/27-cherry-bcb2f9b.log |
| robots.txt: other records, CR line ends, BOM, /robots.txt, percent-encoding, commit a693b3b | VERIFIED red then green | `ctest ... -R niyah_crawler` | 8, then 0 | autopilot/logs/28-robots-red.log, 29-robots-green.log |
| URL resolution against an independent RFC 3986 transcription, 200,000 cases, 0 mismatches, before and after the URL fix | VERIFIED | `python3 autopilot/fuzz/url_diff.py autopilot/fuzz/liburl.so 200000 <seed>` | 0 | autopilot/logs/30-url-differential.log, 33-url-differential-after.log |
| `urljoin` agrees on 132,267 of 155,389 comparable cases; sampled causes are `urljoin` dropping empty path segments and empty queries | VERIFIED for seed 1 grouping | inline `python3` grouping | 0 | grouping output not saved |
| URL control bytes, spaces, userinfo case (9ec914e); address ranges (aa26cfe) | VERIFIED red then green | `ctest --test-dir autopilot/tmp/build-search` | 8, then 0 | autopilot/logs/31-url-guard-red.log, 32-url-guard-green.log |
| HTML: base element, resolution, references, href cleanup, empty comments, commit 9bae221 | VERIFIED red then green | `ctest ... -R html`; `ctest` | 8, then 0 | autopilot/logs/34-html-red.log, 35-html-green.log |
| Fuzzing URL, robots, HTML under ASan+UBSan, 100,000+ inputs | BLOCKED: harness builds (exit 0) but running it needs approval; zero inputs executed | `autopilot/fuzz/fuzz_url 1 400000 autopilot/fuzz/url.dict` (same for robots, html) | not run | build: autopilot/logs/36-fuzz-build.log |
| Redirects, size and time limits, charset, guard on live connections | NOT_RUN: no fetcher exists; `niyah_web_fetch` is declared and never defined | `grep -ri 'curl|socket(|connect(' retrieval` | n/a | not saved |
| Gate after Phase 2 | VERIFIED | `make -j2 check`; `make check-memory` | 0, 0 | autopilot/logs/40-check-after-phase2.log, 41-check-memory-after-phase2.log |

## Static analysis triage

Read against the code and judged not to be defects (reasoning, not a proof): the ArrayBound,
tainted-index, null-dereference and garbage-value reports in `model/tokenizer.c`,
`casper_chronicle.c`, `casper_rag.c`, `casper_cli.c:66`, `constraint_solver.c`, `hybrid_reasoner.c`,
`niyah_core.c`, `niyah_hybrid_main.c`, `model/Core_CPP/niyah_train.c`, `proof_generator.c`,
`niyah_proof_v1.inc`, `local_http_posix.inc`, `dalw.c`, `dalw_cli.c`, `niyah_index.c`,
`niyah_probe.c`, `niyah_prompt_contract.h`, `codegen.c`, `morph_tokenizer/tokenizer.c`; zero-size
allocation portability notes in the engine. Warnings in test files were not triaged one by one.

Confirmed and not fixed:
- `model/Core_CPP/casper_cli.c:65`: `read_text_file` skips `fclose` when the read fails. The process
  exits shortly after; no test seam exists, so I did not change it.
- `model/Core_CPP/bench_niyah.c`: unchecked allocations. No build rule compiles this file.

Unbuilt tracked sources (owner decision): `retrieval/native/niyah_memory.c`, `niyah_model.c`,
`niyah_source.c`, `niyah_truth.c`, `model/Core_CPP/bench_niyah.c`. `retrieval/tools/build.sh` is
referenced by nothing.

## Crawler limits that remain

- The address guard has no caller.
- `NiyahCrawlPolicy` (page, byte, depth and timeout limits) is declared and unused.
- Named character references beyond amp, lt, gt, quot, apos, nbsp are left as written; the
  windows-1252 remapping of `&#128;`..`&#159;` is not applied; links inside `textarea` or `title`
  are still collected.
- PR #5 was closed without merge for an unknown reason. I did not query it.
