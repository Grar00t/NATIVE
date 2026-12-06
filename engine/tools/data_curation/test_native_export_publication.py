"""Publication failure regressions; native outputs below are declared test fixtures."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

import native_export as exporter
import native_gate
from test_native_export import count, fixture, row


class ClosingStream:
    def __init__(self, stream, error=None):
        self.stream, self.error, self.close_attempts = stream, error, 0

    def __getattr__(self, key):
        return getattr(self.stream, key)

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()

    def close(self):
        self.close_attempts += 1
        self.stream.close()
        if self.error is not None:
            raise self.error


def wrap_log(monkeypatch, name, error=None):
    original_open, opened = Path.open, []

    def tracked(path, *args, **kwargs):
        stream = original_open(path, *args, **kwargs)
        if path.name == name and args and args[0] in {"x", "wb"}:
            stream = ClosingStream(stream, error)
            opened.append(stream)
        return stream

    monkeypatch.setattr(Path, "open", tracked)
    return opened


def export_fixture(tmp_path, monkeypatch):
    records = [row(i) for i in range(8)] + [row(8, "validation"), row(9, "test")]
    candidates, receipt = fixture(tmp_path, records)
    inputs = {}
    for name in ("tokenizer", "token-auditor", "niyah-binary", "sft_to_corpus.py",
                 "corpus_common.py", "prep_kaggle_ar.py"):
        path = tmp_path / name
        path.write_text("synthetic-test-fixture", encoding="utf-8")
        inputs[name] = path
    args = exporter.parser().parse_args([
        "--candidates", str(candidates), "--curator-receipt", str(receipt),
        "--verification-report", str(receipt), "--tokenizer", str(inputs["tokenizer"]),
        "--token-auditor", str(inputs["token-auditor"]),
        "--niyah-binary", str(inputs["niyah-binary"]), "--converter", str(inputs["sft_to_corpus.py"]),
        "--output", str(tmp_path / "export"), "--tokenizer-identity", "a" * 64])
    monkeypatch.setattr(exporter, "require_verified_curation", lambda *a: exporter.identity(receipt))

    def simulated_native(argv, directory, expected_count, timeout=600):
        directory.mkdir()
        stdout, stderr = directory / "stdout.log", directory / "stderr.log"
        if directory.name == "token-audit":
            stdout.write_text("".join(json.dumps(count(r, i)) + "\n" for i, r in enumerate(records)),
                              encoding="utf-8")
            stderr.write_text(json.dumps({"status": "passed", "records": len(records),
                "context_length": 256, "tokenizer_identity": "a" * 64}), encoding="utf-8")
        elif directory.name.startswith("convert-"):
            corpus = Path(argv[argv.index("--output") + 1])
            corpus.write_text("synthetic-test-fixture\n", encoding="utf-8")
            stdout.write_text(f"wrote={expected_count} skipped=0 output={corpus}\n", encoding="utf-8")
            stderr.write_text("", encoding="utf-8")
        else:
            shard = Path(argv[argv.index("--shard-out") + 1])
            shard.write_bytes(b"synthetic-test-fixture")
            stdout.write_text(f"NIYAH_SHARD=PASS vocab=4000 tokens={expected_count * 13} "
                              f"samples={expected_count}\nNIYAH_SHARD_SUPERVISED=PASS delimiters=1\n",
                              encoding="utf-8")
            stderr.write_text("", encoding="utf-8")
        return {"command": argv, "exit_code": 0, "collected_count": None,
                "log_file": str(stdout), "test_only": True}

    monkeypatch.setattr(exporter, "command", simulated_native)
    return args


def test_success_receipt_observes_closed_export_log(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    logs = wrap_log(monkeypatch, "export.log")
    original = exporter.json_file

    def observe(path, value):
        if Path(path) == args.output / "receipt.json":
            assert len(logs) == 1 and logs[0].closed, "success published before log closure"
        return original(path, value)

    monkeypatch.setattr(exporter, "json_file", observe)
    receipt = exporter.export(args)
    assert receipt["exit_code"] == 0 and receipt["collected_count"] == 10
    assert receipt["outputs"]["export.log"]["sha256"] == hashlib.sha256(
        (args.output / "export.log").read_bytes()).hexdigest()
    assert not (args.output / "failure.json").exists()


def test_export_close_failure_cannot_leave_success_receipt(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    logs = wrap_log(monkeypatch, "export.log", OSError("fixture export log close failure"))
    with pytest.raises(OSError, match="fixture export log close failure"):
        exporter.export(args)
    assert logs and logs[0].closed
    assert not (args.output / "receipt.json").exists()
    failure = json.loads((args.output / "failure.json").read_text(encoding="utf-8"))
    assert type(failure["exit_code"]) is int and failure["exit_code"] == 1
    assert "close failure" in failure["error"]


def test_export_interruption_records_130_and_closes_log(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    logs = wrap_log(monkeypatch, "export.log")

    def interrupted(*args):
        raise KeyboardInterrupt("fixture interruption")

    monkeypatch.setattr(exporter, "load_candidates", interrupted)
    with pytest.raises(KeyboardInterrupt):
        exporter.export(args)
    assert logs and logs[0].closed
    assert not (args.output / "receipt.json").exists()
    failure = json.loads((args.output / "failure.json").read_text(encoding="utf-8"))
    assert failure["exit_code"] == 130


def test_command_interruption_reaps_actual_child_and_records_integer(tmp_path, monkeypatch):
    original_popen, children = subprocess.Popen, []

    def interrupt_wait(*args, **kwargs):
        child = original_popen(*args, **kwargs)
        children.append(child)
        original_wait = child.wait

        def wait(timeout=None):
            if timeout is not None:
                raise KeyboardInterrupt("fixture wait interruption")
            return original_wait(timeout=timeout)

        child.wait = wait
        return child

    monkeypatch.setattr(subprocess, "Popen", interrupt_wait)
    directory = tmp_path / "interrupted"
    try:
        with pytest.raises((KeyboardInterrupt, exporter.CommandFailed)):
            exporter.command([sys.executable, "-c", "import time; time.sleep(30)"], directory, 1)
        receipt = json.loads((directory / "receipt.json").read_text(encoding="utf-8"))
        assert receipt["exit_code"] == 130
        assert type(receipt["exit_code"]) is int and receipt["collected_count"] is None
        assert len(children) == 1 and children[0].poll() is not None
    finally:
        for child in children:
            if child.poll() is None:
                child.kill()
            child.wait()


def test_command_log_close_failure_is_not_spawn_error(tmp_path, monkeypatch):
    logs = wrap_log(monkeypatch, "stdout.log", OSError("fixture stdout close failure"))
    directory = tmp_path / "close"
    with pytest.raises(exporter.CommandFailed):
        exporter.command([sys.executable, "-c", "print('test fixture')"], directory, 1)
    receipt = json.loads((directory / "receipt.json").read_text(encoding="utf-8"))
    assert logs and logs[0].closed
    assert receipt["exit_code"] == 1
    assert "close failure" in receipt["error"]


def test_json_publication_failure_preserves_previous_complete_file(tmp_path, monkeypatch):
    path = tmp_path / "receipt.json"
    path.write_text('{"old": true}', encoding="utf-8")
    original = path.read_bytes()

    def fail_replace(*args):
        raise OSError("fixture atomic publication failure")

    monkeypatch.setattr(os, "replace", fail_replace)
    with pytest.raises(OSError, match="atomic publication failure"):
        exporter.json_file(path, {"exit_code": 0})
    assert path.read_bytes() == original
    assert {item.name for item in tmp_path.iterdir()} == {"receipt.json"}


def test_export_publication_failure_leaves_only_failure_receipt(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    original_replace = os.replace

    def fail_final(source, destination):
        if Path(destination) == args.output / "receipt.json":
            raise OSError("fixture final receipt publication failure")
        return original_replace(source, destination)

    monkeypatch.setattr(os, "replace", fail_final)
    with pytest.raises(OSError, match="final receipt publication failure"):
        exporter.export(args)
    assert not (args.output / "receipt.json").exists()
    failure = json.loads((args.output / "failure.json").read_text(encoding="utf-8"))
    assert failure["exit_code"] == 1
    assert not list(args.output.glob(".receipt.json.*.tmp"))


def test_export_primary_failure_survives_secondary_close_failure(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    wrap_log(monkeypatch, "export.log", OSError("fixture secondary close failure"))

    def broken(*args):
        raise ValueError("fixture primary content failure")

    monkeypatch.setattr(exporter, "load_candidates", broken)
    with pytest.raises(ValueError, match="primary content failure"):
        exporter.export(args)
    failure = json.loads((args.output / "failure.json").read_text(encoding="utf-8"))
    assert "primary content failure" in failure["error"]
    assert any("secondary close failure" in item for item in failure["cleanup_errors"])
    assert not (args.output / "receipt.json").exists()


def test_command_timeout_survives_secondary_close_failure(tmp_path, monkeypatch):
    wrap_log(monkeypatch, "stdout.log", OSError("fixture secondary close failure"))
    directory = tmp_path / "timeout-close"
    with pytest.raises(exporter.CommandFailed):
        exporter.command([sys.executable, "-c", "import time; time.sleep(30)"],
                         directory, 1, timeout=.1)
    receipt = json.loads((directory / "receipt.json").read_text(encoding="utf-8"))
    assert receipt["exit_code"] == 124 and receipt["error"] == "timeout"
    assert any("secondary close failure" in item for item in receipt["cleanup_errors"])


def test_export_error_after_atomic_replace_revokes_approval(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    original_replace = os.replace

    def replace_then_fail(source, destination):
        original_replace(source, destination)
        if Path(destination) == args.output / "receipt.json":
            raise OSError("fixture post-publication interruption")

    monkeypatch.setattr(os, "replace", replace_then_fail)
    with pytest.raises(OSError, match="post-publication interruption"):
        exporter.export(args)
    assert not (args.output / "receipt.json").exists()
    failure = json.loads((args.output / "failure.json").read_text(encoding="utf-8"))
    assert failure["exit_code"] == 1


def test_curation_change_after_gate_before_input_pin_is_rejected(tmp_path, monkeypatch):
    args = export_fixture(tmp_path, monkeypatch)
    curator = json.loads(args.curator_receipt.read_text(encoding="utf-8"))
    curator["collected_count"] = 10
    args.curator_receipt.write_text(json.dumps(curator), encoding="utf-8")
    args.verification_report = tmp_path / "verification.json"
    args.verification_report.write_text(json.dumps({
        "schema": 1, "status": "verified", "exit_code": 0, "fixture_records": 0,
        "collected_count": 10,
        "curator_receipt": exporter.identity(args.curator_receipt),
        "artifacts": {"native_candidates": {**exporter.identity(args.candidates), "records": 10}},
    }), encoding="utf-8")
    mutated = False

    def swap_after_actual_check(*paths):
        nonlocal mutated
        approved = native_gate.require_verified_curation(*paths)
        if not mutated:
            mutated = True
            curator["test_observation"] = "changed after gate returned its pinned identity"
            args.curator_receipt.write_text(json.dumps(curator), encoding="utf-8")
        return approved

    monkeypatch.setattr(exporter, "require_verified_curation", swap_after_actual_check)
    with pytest.raises(ValueError, match="changed"):
        exporter.export(args)
    assert mutated
    assert not (args.output / "receipt.json").exists()
    assert json.loads((args.output / "failure.json").read_text(encoding="utf-8"))["exit_code"] == 1
