"""Export token-verified, complete Arabic SFT splits and native shard receipts."""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

from native_selection import load_candidates, measurements, select, write_frame
from native_gate import require_verified_curation
from quality import strict_json
from streams import sha256_file


def json_file(path, value):
    """Publish one complete JSON document only after the temporary writer closes."""
    path, temporary, failure = Path(path), None, None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                prefix="." + path.name + ".", suffix=".tmp", dir=path.parent,
                delete=False) as output:
            temporary = Path(output.name)
            output.write(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False))
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, path)
    except BaseException as exc:
        failure = exc
        raise
    finally:
        if temporary is not None:
            try:
                temporary.unlink(missing_ok=True)
            except OSError as exc:
                if failure is None:
                    raise
                failure.add_note("Temporary receipt cleanup failed: " + repr(exc))


def json_lines(path, rows):
    with Path(path).open("x", encoding="utf-8", newline="\n") as out:
        for row in rows:
            out.write(json.dumps(row, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + "\n")


def identity(path):
    path = Path(path).resolve(strict=True)
    return {"path": str(path), "bytes": path.stat().st_size, "sha256": sha256_file(path)}


class CommandFailed(ValueError):
    def __init__(self, directory, receipt):
        super().__init__("Native export command failed: " + str(directory))
        self.receipt = receipt


def source_paths(converter):
    local = Path(__file__).parent
    return [local / name for name in ("native_export.py", "native_selection.py", "quality.py",
                                      "native_gate.py", "evidence_snapshot.py", "receipt_contract.py",
                                      "streams.py", "array_reader.py")] + [
        Path(converter), Path(converter).with_name("corpus_common.py"),
        Path(converter).with_name("prep_kaggle_ar.py")]


def check_inputs(inputs):
    if inputs != [identity(p["path"]) for p in inputs]:
        raise ValueError("An input or executable source changed during native export")


def optional_generation(path, rows):
    if not rows:
        return None
    json_lines(path, rows)
    return str(path)


def shard_counts(raw, expected_samples, expected_tokens):
    matched = re.fullmatch(
        r"NIYAH_SHARD=PASS vocab=(\d+) tokens=(\d+) samples=(\d+)\r?\n"
        r"NIYAH_SHARD_SUPERVISED=PASS delimiters=1\r?\n?", raw)
    if (matched is None or int(matched[1]) <= 0 or int(matched[3]) != expected_samples
            or int(matched[2]) != expected_tokens):
        raise ValueError("Native supervised shard marker/count/token mismatch")
    return {"vocab": int(matched[1]), "tokens": int(matched[2]), "samples": int(matched[3])}


def command(argv, directory, expected_count, timeout=600):
    directory.mkdir(parents=True, exist_ok=False)
    stdout, stderr = directory / "stdout.log", directory / "stderr.log"
    process, code, error, failure = None, 1, None, None
    cleanup_errors = []
    start = time.monotonic()
    try:
        with stdout.open("wb") as out, stderr.open("wb") as err:
            try:
                process = subprocess.Popen(argv, stdout=out, stderr=err, stdin=subprocess.DEVNULL)
            except OSError as exc:
                code, error, failure = 127, repr(exc), exc
                raise
            try:
                code = process.wait(timeout=timeout)
                if type(code) is not int:
                    raise ValueError("Child exit code must be an integer")
            except subprocess.TimeoutExpired as exc:
                code, error, failure = 124, "timeout", exc
    except BaseException as exc:
        if failure is None:
            code, error, failure = failure_code(exc), repr(exc), exc
        elif exc is not failure:
            cleanup_errors.append(repr(exc))
            failure.add_note("Command log closure failed: " + repr(exc))
    finally:
        if process is not None:
            try:
                if process.poll() is None:
                    process.kill()
                process.wait()
            except BaseException as exc:
                cleanup_errors.append(repr(exc))
                if failure is None:
                    code, error, failure = failure_code(exc), repr(exc), exc
                else:
                    failure.add_note("Child cleanup failed: " + repr(exc))
        if type(code) is not int:
            code = 1
        receipt = {"command": argv, "exit_code": code, "collected_count": None,
                   "expected_count": expected_count,
                   "count_kind": "expected_until_output_verified", "log_file": str(stdout),
                   "stderr_file": str(stderr), "error": error,
                   "cleanup_errors": cleanup_errors,
                   "duration_seconds": round(time.monotonic() - start, 3)}
        try:
            receipt.update(stdout_identity=identity(stdout) if stdout.is_file() else None,
                           stderr_identity=identity(stderr) if stderr.is_file() else None)
            json_file(directory / "receipt.json", receipt)
        except BaseException as exc:
            if failure is None:
                raise
            failure.add_note("Command receipt could not be published: " + repr(exc))
            raise CommandFailed(directory, receipt) from failure
    if code != 0:
        raise CommandFailed(directory, receipt) from failure
    return receipt


def failure_code(error):
    if isinstance(error, KeyboardInterrupt):
        return 130
    if isinstance(error, CommandFailed):
        code = error.receipt.get("exit_code")
        return code if type(code) is int and code != 0 else 1
    if isinstance(error, SystemExit):
        return error.code if type(error.code) is int and error.code != 0 else 1
    return 1


def publish_failure(out, error, stages, cleanup_errors):
    """Never turn a failure to write evidence into a successful return."""
    try:
        # This directory belongs exclusively to the current export invocation.
        # A failure reported after atomic replacement must not leave an approval.
        (out / "receipt.json").unlink(missing_ok=True)
    except OSError as cleanup_error:
        cleanup_errors.append(repr(cleanup_error))
        error.add_note("Success receipt revocation failed: " + repr(cleanup_error))
    try:
        json_file(out / "failure.json", {"command": [sys.executable, *sys.argv],
                  "exit_code": failure_code(error), "error": repr(error), "commands": stages,
                  "collected_count": None, "cleanup_errors": cleanup_errors,
                  "log_file": str(out / "export.log")})
    except BaseException as publication_error:
        error.add_note("Failure receipt could not be published: " + repr(publication_error))


def run_stage(stages, *args, **kwargs):
    try:
        receipt = command(*args, **kwargs)
    except CommandFailed as exc:
        stages.append(exc.receipt)
        raise
    stages.append(receipt)
    return receipt


def verified_count(receipt, directory, count):
    receipt.update(collected_count=count, count_kind="verified_native_output")
    json_file(directory / "receipt.json", receipt)


def export(args):
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    audit_log, failure = None, None
    cleanup_errors = []
    started = time.monotonic()
    stages = []
    try:
        audit_log = (out / "export.log").open("x", encoding="utf-8")
        verified = require_verified_curation(args.verification_report, args.curator_receipt, args.candidates)
        sources = [identity(p) for p in source_paths(args.converter)]
        inputs = [identity(p) for p in (args.candidates, args.curator_receipt, args.tokenizer,
                                        args.token_auditor, args.converter, args.niyah_binary,
                                        args.verification_report)]
        rows = load_candidates(args.candidates, args.curator_receipt)
        audit_log.write("verified_curator_candidates=" + str(len(rows)) + "\n"); audit_log.flush()
        framed = out / "native-audit-input.bin"
        write_frame(rows, framed)
        directory = out / "token-audit"
        stage = run_stage(stages, [str(args.token_auditor), str(args.tokenizer), str(framed), str(args.context)],
                        directory, len(rows), timeout=args.audit_timeout)
        measured = measurements(rows, directory / "stdout.log", directory / "stderr.log",
                                args.context, args.tokenizer_identity)
        verified_count(stage, directory, len(measured))
        pools, evaluations, generation, excluded, stats = select(
            rows, measured, args.effective_batch, args.eval_limit, args.generation_limit)
        audit_log.write(json.dumps(stats, ensure_ascii=True) + "\n"); audit_log.flush()
        json_lines(out / "over-context.jsonl", excluded)
        for name, pool in pools.items():
            json_lines(out / (name + "-pool.jsonl"), pool)
        selected = {"train": pools["train"], **evaluations}
        for name, pool in selected.items():
            path = out / (name + ".jsonl")
            json_lines(path, pool)
            corpus = out / (name + ".txt")
            directory = out / ("convert-" + name)
            stage = run_stage(stages, [sys.executable, str(args.converter), "--input", str(path),
                             "--output", str(corpus)], directory, len(pool))
            raw = (directory / "stdout.log").read_text(encoding="utf-8")
            if re.search(r"(?m)^wrote=" + str(len(pool)) + r" skipped=0 output=", raw) is None:
                raise ValueError("Converter count mismatch: " + name)
            verified_count(stage, directory, len(pool))
            directory = out / ("shard-" + name)
            shard = out / (name + ".srd")
            stage = run_stage(stages, [str(args.niyah_binary), "shard", "--tokenizer", str(args.tokenizer),
                             "--corpus", str(corpus), "--shard-out", str(shard),
                             "--sequence-length", str(args.context), "--record-mode", "blank-line",
                             "--response-delimiter", "ج: "], directory, len(pool))
            raw = (directory / "stdout.log").read_text(encoding="utf-8")
            expected_tokens = sum(r["_meta"]["native_tokens"]["tokens_with_bos_eos"] for r in pool)
            stage["metrics"] = shard_counts(raw, len(pool), expected_tokens)
            verified_count(stage, directory, len(pool))
            audit_log.write("verified_shard=" + name + " samples=" + str(len(pool)) + "\n"); audit_log.flush()
        stats["generation_file"] = optional_generation(out / "generation-cases.jsonl", generation)
        check_inputs(inputs)
        check_inputs(sources)
        audit_log.write("status=outputs_ready\n"); audit_log.flush()
        receipt = {"schema": 1, "command": [sys.executable, *sys.argv], "exit_code": 0,
                   "collected_count": len(rows), "log_file": str(out / "export.log"),
                   "created_utc": datetime.now(timezone.utc).isoformat(),
                   "duration_seconds": round(time.monotonic() - started, 3),
                   "context_length": args.context, "tokenizer_identity": args.tokenizer_identity,
                   "inputs": inputs, "selection": stats, "commands": stages,
                   "curation_verification": verified,
                   "curator_receipt": identity(args.curator_receipt),
                   "native_candidates": identity(args.candidates),
                   "tokenizer_file": identity(args.tokenizer),
                   "semantic_correctness_verified": False,
                   "evaluation_policy": "First stable content hashes per frozen split, capped before training; test only after checkpoint selection",
                   "source_files": sources}
    except BaseException as exc:
        failure = exc
        if audit_log is not None:
            try:
                audit_log.write("status=failed error=" + repr(exc) + "\n")
            except BaseException as log_error:
                cleanup_errors.append(repr(log_error))
                failure.add_note("Failure log write failed: " + repr(log_error))
    finally:
        if audit_log is not None:
            try:
                audit_log.flush()
                os.fsync(audit_log.fileno())
            except BaseException as exc:
                if failure is None:
                    failure = exc
                else:
                    cleanup_errors.append(repr(exc))
                    failure.add_note("Export log flush failed: " + repr(exc))
            try:
                audit_log.close()
            except BaseException as exc:
                if failure is None:
                    failure = exc
                else:
                    cleanup_errors.append(repr(exc))
                    failure.add_note("Export log close failed: " + repr(exc))
    if failure is not None:
        publish_failure(out, failure, stages, cleanup_errors)
        raise failure
    # Every owned writer has closed before these final bindings are calculated.
    try:
        check_inputs(inputs)
        check_inputs(sources)
        final_verified = require_verified_curation(
            args.verification_report, args.curator_receipt, args.candidates)
        if final_verified != verified:
            raise ValueError("Curation verification changed during native export")
        receipt["outputs"] = {p.name: identity(p) for p in sorted(out.iterdir()) if p.is_file()}
        json_file(out / "receipt.json", receipt)
    except BaseException as exc:
        publish_failure(out, exc, stages, cleanup_errors)
        raise
    return receipt


def parser():
    p = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("candidates", "curator-receipt", "verification-report", "tokenizer", "token-auditor", "converter", "niyah-binary", "output"):
        p.add_argument("--" + name, type=Path, required=True)
    p.add_argument("--tokenizer-identity", required=True)
    for name, default in (("context", 256), ("effective-batch", 8), ("eval-limit", 64),
                          ("generation-limit", 16), ("audit-timeout", 1800)):
        p.add_argument("--" + name, type=int, default=default)
    return p


def main():
    args = parser().parse_args()
    try:
        result = export(args)
        print(json.dumps({"status": "passed", **result["selection"]}, ensure_ascii=True), flush=True)
        return 0
    except (Exception, KeyboardInterrupt, SystemExit) as exc:
        print("NATIVE_EXPORT_FAILED: " + str(exc), file=sys.stderr)
        return failure_code(exc)


if __name__ == "__main__":
    raise SystemExit(main())
