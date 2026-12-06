"""Verify complete unsigned curator receipts before native export or training.

Original source payloads are not reopened. This checks the pinned policy, the
recorded pre-run source gate, every derivative byte/hash/record, and reconciled
provenance/count ledgers. It cannot prove authorship or semantic truth, and a
SHA-256 fingerprint is not a digital signature or process attestation.
"""
import argparse
from collections import Counter
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import sqlite3
import sys
import tempfile
import time

from receipt_contract import (ArtifactReader, BASE_COUNTS, FixtureGuard, NEAR_COUNTS,
                              OUTPUTS, QUALITY_FLAGS, counter_map, file_identity,
                              integer, normalized_license, path_key,
                              require, sha_value, source_gate)
from receipt_ledger import Ledger
from receipt_prompts import PromptChecks
from receipt_records import RecordChecks
from evidence_snapshot import Snapshot
from quality import strict_json


RUNTIME_FILES = ("validate_receipt.py", "receipt_contract.py",
                 "receipt_ledger.py", "receipt_records.py", "receipt_prompts.py",
                 "evidence_snapshot.py")


def metadata_snapshot(path):
    snapshot = Snapshot.capture(path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
    value = strict_json(snapshot.data.decode("utf-8-sig"))
    require(isinstance(value, dict), "Expected JSON object: " + str(path))
    return snapshot, value


def command_contract(receipt, receipt_path, policy_path, source_dir):
    command = receipt.get("command")
    require(isinstance(command, list) and len(command) == 6
            and all(isinstance(x, str) for x in command), "Missing actual curator command")
    basename = re.split(r"[\\/]", command[0])[-1].lower()
    require(re.fullmatch(r"python(?:\d+(?:\.\d+)*)?(?:\.exe)?", basename),
            "Curator receipt command is not a Python execution")
    require(path_key(command[1]) == path_key(Path(source_dir) / "curate.py"),
            "Curator receipt command is a fixture or a different source program")
    options = command[2:]
    require(set(options[::2]) == {"--policy", "--output"}, "Curator command options differ")
    values = dict(zip(options[::2], options[1::2]))
    require(path_key(values["--policy"]) == path_key(policy_path)
            and path_key(values["--output"]) == path_key(Path(receipt_path).parent),
            "Curator command does not bind this policy and output directory")


def header(receipt, policy, progress, guard):
    guard.inspect(receipt, "curator receipt")
    guard.evidence(receipt, "curator receipt")
    require(type(receipt.get("exit_code")) is int and receipt["exit_code"] == 0,
            "Curator receipt is missing or does not report success")
    require(receipt.get("fatal_errors") == [] and progress.get("fatal_errors") == [],
            "Curation has fatal or unreported scan errors")
    sources = policy.get("sources")
    require(isinstance(sources, list) and sources, "Expected nonempty policy.sources")
    count = len(sources)
    require(integer(receipt.get("source_count"), "source_count", 1) == count
            and integer(progress.get("files_total"), "files_total", 1) == count
            and integer(progress.get("files_completed"), "files_completed", 1) == count,
            "Source count and completed-file progress differ from the full policy")
    files = receipt.get("files")
    require(isinstance(files, list) and len(files) == count, "Missing per-file scan receipts")
    aggregate = Counter()
    for source, info in zip(sources, files):
        require(isinstance(source, dict) and isinstance(info, dict), "Invalid source policy or file receipt")
        guard.inspect(source, "source policy")
        require({"path", "scope", "training_allowed", "license", "synthetic"} <= set(source),
                "Source policy lacks an explicit scope, permission, or provenance")
        require(source["scope"] in {"record_audit", "metadata_only"}
                and type(source["training_allowed"]) is bool
                and isinstance(source["synthetic"], str), "Invalid source policy values")
        normalized_license(source["license"])
        require(path_key(info.get("path")) == path_key(source["path"]) and info.get("policy") == source,
                "Per-file source path or policy differs from the expected inventory")
        require(set(info) <= {"path", "policy", "bytes", "sha256", "status", "counts", "container",
                             "declared_rows", "columns", "utf8_bom", "array_reader"},
                "Unknown or failed per-file receipt fields")
        integer(info.get("bytes"), "source bytes"); sha_value(info.get("sha256"), "reported source")
        counts = counter_map(info.get("counts"), BASE_COUNTS | QUALITY_FLAGS, "file counts")
        if source["scope"] == "metadata_only":
            require(info.get("status") == "excluded_from_language_training"
                    and not counts and source["training_allowed"] is False,
                    "Metadata-only source was scanned or promoted into training")
        else:
            require(info.get("status") == "scanned_all_records"
                    and info.get("container") in {"csv", "parquet", "jsonl", "json_array",
                                                   "json_array_despite_jsonl_extension"},
                    "A source was not fully scanned by a supported reader")
        aggregate.update(counts)
    measured = {k: v for k, v in aggregate.items() if v}
    declared = counter_map(receipt.get("input_counts"), BASE_COUNTS | QUALITY_FLAGS | NEAR_COUNTS,
                           "input_counts")
    require({k: v for k, v in declared.items() if k not in NEAR_COUNTS} == measured,
            "Aggregate input counts differ from per-file receipts")
    require(counter_map(progress.get("counts"), BASE_COUNTS | QUALITY_FLAGS, "progress counts") == measured,
            "Final source progress counts differ from completed file receipts")
    require(integer(receipt.get("collected_count"), "collected_count", 1) == measured.get("records"),
            "Collected count is absent, zero, or inconsistent with the full scan")
    require(receipt.get("semantic_correctness_verified") is False,
            "Structural curation cannot claim semantic correctness")
    integer(receipt.get("near_candidate_limit_hits"), "near candidate limit hits")
    integer(receipt.get("near_comparisons"), "near comparisons")
    for key in ("near_duplicate_scope", "exact_heldout_scope", "licenses"):
        require(isinstance(receipt.get(key), str) and receipt[key], "Missing declared verification scope")
    return sources, files, declared


def verify(args, log, guard):
    receipt_path, policy_path = args.receipt.resolve(), args.policy.resolve()
    root = receipt_path.parent
    captured = [metadata_snapshot(p) for p in
                (receipt_path, policy_path, root / "policy.json", root / "progress.json")]
    snapshots = [snapshot for snapshot, _ in captured]
    bindings = [snapshot.identity for snapshot in snapshots]
    receipt, policy, run_policy, progress = [value for _, value in captured]
    require(policy_path != (root / "policy.json").resolve(),
            "Expected policy must be supplied independently of its run copy")
    require(policy == run_policy, "Run policy JSON differs from the pinned original")
    sources, files, declared = header(receipt, policy, progress, guard)
    command_contract(receipt, receipt_path, policy_path, args.curator_source)
    gate = source_gate(args.source_gate, args.curator_source, receipt, guard)
    log("source_gate_verified tests=" + str(gate["tests"]) + " source_files=" + str(len(gate["sources"])))
    reader = ArtifactReader(root, receipt.get("outputs"))
    require(path_key(receipt.get("log_file")) == path_key(root / "audit.log"),
            "Curator log path differs from this run")
    for index, row in enumerate(reader.rows("audit.log", manifest=False)):
        require(index < len(files) and row == files[index], "Audit log differs from per-file receipts")
    require(reader.artifacts["audit.log"]["records"] == len(files), "Audit log is incomplete")
    with tempfile.TemporaryDirectory(prefix="verification-index-", dir=args.output) as temporary:
        db = sqlite3.connect(Path(temporary) / "index.sqlite", uri=True)
        try:
            ledger = Ledger(db, sources, files, guard)
            ledger.source_index(reader.rows("source_index"))
            log("source_index_records=" + str(reader.artifacts["source_index"]["records"]))
            ledger.quarantine_index(reader.rows("quarantine_index"))
            actual = ledger.reconcile_files()
            require(actual == receipt["collected_count"], "Actual source-ledger total differs")
            prompts = PromptChecks(ledger, root)
            checks = RecordChecks(ledger, prompts)
            checks.merged(reader.rows("merged"))
            checks.references(reader.rows("reference_index"))
            for name in ("train", "validation", "test"):
                checks.split(name, reader.rows(name))
            checks.native(reader.rows("native_candidates"))
            checks.near_pairs(reader.rows("near_duplicates"))
            output_counts = checks.finish()
            prompt_protection = prompts.finish()
            index_binding = prompts.binding
            allowed = {"merged", "train", "validation", "test", "reference_index", "native_candidates"}
            require(counter_map(receipt.get("output_counts"), allowed, "output_counts") == output_counts,
                    "Actual derivative line counts differ from output_counts")
            require(output_counts.get("native_candidates", 0) > 0, "No valid native candidates were measured")
            require({k: declared.get(k, 0) for k in NEAR_COUNTS}
                    == {k: checks.near[k] for k in NEAR_COUNTS}, "Near-duplicate counters differ from their ledger")
            require(sum(checks.near.values()) <= receipt["near_comparisons"],
                    "Reported near pairs exceed the recorded comparisons")
            exclusion_keys = {"not_arabic", "not_single_pair", "delimiter_collision",
                              "blank_line_format_unrepresentable"}
            require(counter_map(receipt.get("native_exclusions_before_token_count"), exclusion_keys,
                                "native exclusions") == dict(checks.native_exclusions),
                    "Native exclusions differ from accepted record content")
            flags = {key: sum(c[key] for c in ledger.observed) for key in QUALITY_FLAGS}
            quality = {"quality_review_records": sum(c["quality_review"] for c in ledger.observed),
                       "quality_flag_occurrences": sum(flags.values()),
                       "records_with_multiple_flags": ledger.multiple_flags,
                       "control_character_records": flags["control_character"], "flags": flags}
        finally:
            db.close()
    reader.unchanged()
    prompts.no_sidecars()
    require(file_identity(index_binding["path"]) == index_binding,
            "Curator index changed during verification")
    for snapshot in snapshots:
        snapshot.require_unchanged()
    gate_bindings = [gate["receipt"], gate["junit"], gate["log"]] + gate["sources"]
    if "inventory" in gate:
        gate_bindings.append(gate["inventory"])
    for binding in gate_bindings:
        require(file_identity(binding["path"]) == binding, "Bound evidence changed during verification")
    require(guard.checked_records > 0 and guard.fixture_records == 0, "Fixture scan was not completed")
    log("verified_records=" + str(actual) + " native_candidates=" + str(output_counts["native_candidates"]))
    return {"schema": 1, "status": "verified", "exit_code": 0,
            "fixture_records": guard.fixture_records, "fixture_provenance_checks": guard.checked_records,
            "collected_count": actual, "source_count": len(sources), "curator_receipt": bindings[0],
            "policy": bindings[1], "run_policy_copy": bindings[2], "progress": bindings[3],
            "source_gate": gate, "artifacts": reader.artifacts, "output_counts": output_counts,
            "curator_index": index_binding, "prompt_protection": prompt_protection,
            "quality_review": quality, "semantic_correctness_verified": False,
            "digitally_signed": False, "original_source_payloads_reopened": False,
            "assurance": "Unsigned post-run structural and SHA-256 integrity checks; not authorship, a digital signature, or proof of the process that created the files.",
            "scope_limits": [
                "Original multi-GB source payloads and their reported SHA-256 values were not independently rehashed.",
                "Current curator sources match the earlier local test snapshot; this is not a signed process attestation.",
                "Near candidate discovery was not rerun; recorded prompt-edge hashes/similarities, propagated protection, full-record group membership, and split separation were checked.",
                "Unavailable heldout prompts are reconciled against ledger bounds; missing original prompts cannot be reconstructed from the output ledgers.",
                "Source licenses are checked against the supplied local policy; this is not an independent legal determination."]}


def validate(args):
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    log_path = args.output / "verification.log"
    report = {"schema": 1, "status": "rejected", "exit_code": 1,
              "fixture_records": None, "collected_count": None,
              "semantic_correctness_verified": False, "digitally_signed": False}
    started = time.monotonic()
    guard = FixtureGuard()
    own_sources = [file_identity(Path(__file__).with_name(name)) for name in RUNTIME_FILES]
    with log_path.open("x", encoding="utf-8") as stream:
        def log(message):
            stream.write(message + "\n"); stream.flush()
        try:
            report = verify(args, log, guard)
            require(own_sources == [file_identity(p["path"]) for p in own_sources],
                    "Verifier source changed during verification")
        except Exception as exc:
            report.update(status="rejected", exit_code=1, error=type(exc).__name__ + ": " + str(exc))
            report["fixture_records"] = guard.fixture_records if guard.checked_records else None
            log("rejected=" + report["error"])
        log("status=" + report["status"])
    report.update(command=[sys.executable, *sys.argv], log_file=str(log_path),
                  log_identity=file_identity(log_path), verifier_sources=own_sources,
                  created_utc=datetime.now(timezone.utc).isoformat(),
                  duration_seconds=round(time.monotonic() - started, 3))
    temporary = args.output / "report.json.tmp"
    temporary.write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    temporary.replace(args.output / "report.json")
    return report


def parser():
    result = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("receipt", "policy", "source-gate", "curator-source", "output"):
        result.add_argument("--" + name, type=Path, required=True)
    return result


def main():
    args = parser().parse_args()
    try:
        report = validate(args)
        print(json.dumps({"status": report["status"], "exit_code": report["exit_code"],
                          "collected_count": report["collected_count"],
                          "report": str(args.output / "report.json")}), flush=True)
        return report["exit_code"]
    except Exception as exc:
        print("RECEIPT_VERIFICATION_REJECTED: " + str(exc), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
