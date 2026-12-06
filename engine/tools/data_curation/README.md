# Local NIYAH data gates

This directory audits local datasets, verifies the completed evidence, exports
complete Arabic examples with the existing NIYAH tokenizer, and guards entry to
the native training controller. It does not download data, call a model API, or
start training as part of a data scan. Original datasets remain unchanged.

## Evidence and limits

- `curate.py` streams the explicit source policy, checks record schemas and text
  quality, records every source occurrence, and removes exact canonical duplicates.
- Near matching is approximate. It groups related records and protects their
  split membership; it does not establish that all semantic duplicates were found.
- Review flags can overlap. A record with a control character and a repeated
  sequence is one reviewed record with two reasons.
- Arabic diacritics and orthography are preserved. Empty or corrupted content is
  excluded, while short meaningful answers such as `0` or `نعم` are allowed.
- Unapproved source/license policies remain reference-only. Benchmark prompts
  retain holdout protection even when their rows cannot form an SFT pair.
- A structurally valid JSON record is not a verified answer. Source provenance,
  semantic correctness and model quality are separate questions.
- SHA-256 binds bytes. These receipts are unsigned and do not prove authorship or
  attest which process originally produced a file.

`progress.json` is updated after completed files. It is not an acceptance receipt.
`heartbeat.json` separately reports the current phase, source and row, with live
source counters kept separate from completed-file counters. Loop observations are
published at most once every five seconds, plus explicit phase/file transitions.
Rejected records also pass through this observation point. Publication is atomic;
readers see a complete previous or new JSON document. Heartbeats do not grant
acceptance, attribute correctness, or change the final receipt contract. A single
long read/hash/record operation can still delay the next heartbeat: no background
thread or timeout kills the scan. The final phase remains `finalizing`; completion
and acceptance must be determined through the final receipt and verifier.
The final curator receipt is published only after output streams and the SQLite
writer have closed successfully. Existing frozen curator snapshots and ongoing
processes must remain unchanged; use the updated code with fresh source-test
evidence for a new run.
The audit's `merged.jsonl` and split files are provisional artifacts until the
independent verifier and guarded native export succeed.
Wait for the auditor to exit and for its final `receipt.json`. A reused PID is not
proof of process identity; check the executable and command line before acting.
Do not terminate an active audit merely because a large file has no recent
file-complete update.

## Validate a completed scan

The PowerShell example uses the recorded run and pre-run source-test snapshot.
Choose a **new** output directory on every verification attempt.

```powershell
$Root = 'D:\Niyah.Engine'
$Data = 'D:\DATASETCLEAN\NIYAH-Curated-20261119-b4a16d29'
$Tools = 'D:\Tools\Niyah-Data-20261119'
$Verification = Join-Path $Data ('verification-' + [guid]::NewGuid().ToString('N'))
$VerifyArgs = @(
    (Join-Path $Root 'tools\data_curation\validate_receipt.py')
    '--receipt', (Join-Path $Data 'receipt.json')
    '--policy', (Join-Path $Tools 'source-policy-v2.json')
    '--source-gate', (Join-Path $Tools 'curator-gate-28c1f3ab\receipt.json')
    '--curator-source', (Join-Path $Tools 'curator')
    '--output', $Verification
)
python @VerifyArgs
if ($LASTEXITCODE -ne 0) { throw 'Curation verification rejected; do not export or train.' }
Get-Content -LiteralPath (Join-Path $Verification 'report.json') -Raw
```

The validator requires the real curator schema, complete policy coverage, the
earlier source-test evidence, per-file and ledger count reconciliation, clean
accepted content, output sizes/hashes/counts, split membership, and native subset
identity. Known fixture provenance and fake-native curator commands are rejected.
It also opens the completed `index.sqlite` read-only, binds its bytes before and
after the check, and reconciles exact/recorded-near prompt links and propagated
holdout protection. An active WAL/SHM/journal sidecar blocks validation; do not
delete these files to force approval while the writer may still need them.
Ordinary text mentioning a programming mock is not automatically contamination.
The report states its assurance limits explicitly. It does not reopen original
multi-GB sources to independently repeat their reported raw-file hashes.

Missing receipts, absent counters, incorrect types, zero accepted native examples,
failed commands, changed inputs or fixture evidence yield a nonzero exit and a
rejected report. Do not replace missing fields with successful zero values.

## Native token and shard export

`native_export.py --help` lists the required paths. In addition to the completed
curator receipt it requires `--verification-report`; `native_gate.py` binds that
successful report to the exact curator receipt and candidate file.

Supply the existing tokenizer, its native structured identity, a compiled
`niyah_token_audit` helper, the repository's `tools/sft_to_corpus.py`, and the
verified native `niyah.exe`. The helper calls the actual NIYAH encode/decode and
supervised-shard APIs. It checks byte round trips and BOS/EOS/loss-mask contracts.

Examples exceeding the checkpoint's 256-transition context are indexed as
exclusions, never silently truncated. Source/duplicate groups stay together.
Training is rounded down to complete batches of eight by moving eligible whole
singleton groups to validation, never by duplicating examples. Fixed validation,
test and optional generation subsets are selected deterministically.

The exporter checks the real native stdout markers and measured sample/token
counts, captures exit codes and logs, and pins all converter inputs and sources.
An executable existing, a file having a `.bin` extension, or a zero exit code
without expected native output is insufficient.

JSONL is training data. GGUF is a model format. NIYAH's native checkpoints and
shards are separate formats; this pipeline does not turn Qwen GGUF weights into
NIYAH weights or claim to recover an original training corpus from model weights.

## Guarded training and recovery

`train_curated.py --help` lists the first-run arguments. It requires a successful,
unchanged native export receipt, native trainer/pair-validator/evaluator binaries,
an existing checkpoint/cursor pair, and the monitored controller under
`scripts/monitored_training`. It validates the data before creating a training run.

Use a small real timing run before setting a larger model's chunk timeout. The
first chunk is fine-tuning with a fresh optimizer; subsequent chunks use strict
resume. Training has a finite full-pass ceiling and stops on validation regression
according to the controller's patience setting. Completion alone is not a quality
pass, and the original checkpoint can remain the selected result.

Resume a guarded run with only its frozen data receipt and run directory:

```powershell
python .\tools\data_curation\train_curated.py --export-receipt $ExportReceipt --run-dir $RunDir
if ($LASTEXITCODE -ne 0) { throw 'Training stopped; inspect the retained receipt and logs.' }
```

The wrapper delegates in the same Python process so the controller's `finally`
cleanup remains responsible for native children. Completed chunks are preserved.
Changes to frozen data, scripts, binaries or options block resumption.
Launcher receipts retain numeric exit codes when delegation raises: 130 for
keyboard interruption, 1 for ordinary exceptions, and Python's corresponding
numeric result for `SystemExit`. Exceptions still propagate to the existing CLI
handler; they are never converted into successful training evidence.

If interruption occurs before controller configuration exists, the wrapper
replays the original pinned arguments. A separate generic-controller limitation
remains: interruption between publishing `config.json` and `config-hash.json`
fails closed. Preserve that directory and its evidence; do not invent the missing
hash or delete evidence to force a resume. A fresh initialization is possible in
a new directory after confirming the old process and its child have exited.

## Local tests and receipts

```powershell
python -m pytest .\tools\data_curation -q --junitxml .\runs\data-gate-tests.xml
if ($LASTEXITCODE -ne 0) { throw 'Local tests failed or collected no tests.' }
```

The unit tests deliberately create temporary synthetic contract fixtures. They
prove rejection/recovery logic, not actual model training. In particular, fake
checkpoints from controller tests are not NIYAH weights and must never be passed
to production training. Production verification and training retain their own
commands, exit codes, measured counts, logs and file identities.

The local teacher helpers under `D:\Tools\Niyah-Data-20261119-models` are separate.
Their JSON grammar constrains structure, not factual accuracy. The observed
UTF-8/LF CPU Qwen pilot passed 10 of 12 unchanged oracle cases, so its acceptance
gate remained closed and no teacher examples were accepted or merged.

No physical Wi-Fi/Ethernet disconnection test is asserted by these code tests.
Publication remains subject to the employment/IP gate; local success does not
authorize a public push.
