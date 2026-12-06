"""Synthetic receipt tests; these do not authorize any real training run."""
import hashlib
import json
import os

import pytest

import native_gate
from native_gate import require_verified_curation


def identity(path):
    return {"path": str(path), "bytes": path.stat().st_size,
            "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def setup_report(tmp_path):
    candidates = tmp_path / "native_candidates.jsonl"
    candidates.write_text('{"fixture":"only binding tests"}\n', encoding="utf-8")
    receipt = tmp_path / "receipt.json"
    receipt.write_text(json.dumps({"exit_code": 0, "fatal_errors": [], "collected_count": 10,
                                  "output_counts": {"native_candidates": 1}}), encoding="utf-8")
    report = tmp_path / "verification.json"
    data = {"schema": 1, "status": "verified", "exit_code": 0, "fixture_records": 0,
            "collected_count": 10, "curator_receipt": identity(receipt),
            "artifacts": {"native_candidates": {**identity(candidates), "records": 1}}}
    report.write_text(json.dumps(data), encoding="utf-8")
    return report, receipt, candidates, data


def test_bound_verifier_report(tmp_path):
    report, receipt, candidates, _ = setup_report(tmp_path)
    assert require_verified_curation(report, receipt, candidates) == identity(report)


@pytest.mark.parametrize("field,value", [
    ("status", "running"), ("exit_code", 1), ("exit_code", False), ("fixture_records", 1),
    ("fixture_records", None), ("fixture_records", False), ("collected_count", 0), ("schema", True)])
def test_incomplete_or_fixture_report_never_authorizes_export(tmp_path, field, value):
    report, receipt, candidates, data = setup_report(tmp_path)
    data[field] = value
    report.write_text(json.dumps(data), encoding="utf-8")
    with pytest.raises(ValueError):
        require_verified_curation(report, receipt, candidates)


@pytest.mark.parametrize("which", ["receipt", "candidates"])
def test_post_verification_changes_block_export(tmp_path, which):
    report, receipt, candidates, _ = setup_report(tmp_path)
    path = receipt if which == "receipt" else candidates
    path.write_text(path.read_text(encoding="utf-8") + " ", encoding="utf-8")
    with pytest.raises(ValueError, match="changed"):
        require_verified_curation(report, receipt, candidates)


def test_missing_receipt_does_not_default_to_pass(tmp_path):
    report, receipt, candidates, _ = setup_report(tmp_path)
    receipt.unlink()
    with pytest.raises(FileNotFoundError):
        require_verified_curation(report, receipt, candidates)


@pytest.mark.parametrize("change", ["missing_errors", "boolean_total", "boolean_native"])
def test_incomplete_bound_curator_receipt_is_rejected(tmp_path, change):
    report, receipt, candidates, data = setup_report(tmp_path)
    saved = json.loads(receipt.read_text(encoding="utf-8"))
    if change == "missing_errors":
        saved.pop("fatal_errors")
    elif change == "boolean_total":
        saved["collected_count"] = True
        data["collected_count"] = 1
    else:
        saved["output_counts"]["native_candidates"] = True
    receipt.write_text(json.dumps(saved), encoding="utf-8")
    data["curator_receipt"] = identity(receipt)
    report.write_text(json.dumps(data), encoding="utf-8")
    with pytest.raises(ValueError, match="record counts"):
        require_verified_curation(report, receipt, candidates)


@pytest.mark.parametrize("which", ["report", "receipt", "candidates"])
def test_evidence_changed_after_parsing_is_not_accepted(tmp_path, monkeypatch, which):
    """A returned identity must describe the bytes that were actually checked."""
    report, receipt, candidates, _ = setup_report(tmp_path)
    paths = {"report": report, "receipt": receipt, "candidates": candidates}
    target = paths[which]
    old = target.read_bytes()
    replacement = {
        "report": old.replace(b'"verified"', b'"rejected"'),
        "receipt": old.replace(b'"exit_code": 0', b'"exit_code": 1'),
        "candidates": old.replace(b"binding tests", b"changed tests"),
    }[which]
    assert old != replacement and len(old) == len(replacement)
    before = target.stat()
    parse_json = native_gate.strict_json
    calls = 0

    def replace_after_parse(text):
        nonlocal calls
        value = parse_json(text)
        calls += 1
        if calls == (1 if which == "report" else 2):
            target.write_bytes(replacement)
            os.utime(target, ns=(before.st_atime_ns, before.st_mtime_ns))
        return value

    monkeypatch.setattr(native_gate, "strict_json", replace_after_parse)
    with pytest.raises(ValueError, match="changed"):
        require_verified_curation(report, receipt, candidates)


@pytest.mark.parametrize("which", ["report", "receipt", "artifacts", "output_counts"])
def test_non_object_evidence_is_rejected_cleanly(tmp_path, which):
    report, receipt, candidates, data = setup_report(tmp_path)
    if which == "report":
        report.write_text("[]", encoding="utf-8")
    elif which == "receipt":
        receipt.write_text("[]", encoding="utf-8")
        data["curator_receipt"] = identity(receipt)
        report.write_text(json.dumps(data), encoding="utf-8")
    elif which == "artifacts":
        data["artifacts"] = []
        report.write_text(json.dumps(data), encoding="utf-8")
    else:
        body = json.loads(receipt.read_text(encoding="utf-8"))
        body["output_counts"] = []
        receipt.write_text(json.dumps(body), encoding="utf-8")
        data["curator_receipt"] = identity(receipt)
        report.write_text(json.dumps(data), encoding="utf-8")
    with pytest.raises(ValueError):
        require_verified_curation(report, receipt, candidates)


@pytest.mark.parametrize("which", ["report", "receipt"])
@pytest.mark.parametrize("declaration", [
    {"test_only": True}, {"provenance": {"is_fixture": True}},
    {"generator": "fake_native.py"}, {"scope": "TEST_ONLY EVIDENCE"}])
def test_explicit_fixture_evidence_never_authorizes_export(tmp_path, which, declaration):
    report, receipt, candidates, data = setup_report(tmp_path)
    if which == "report":
        data.update(declaration)
    else:
        body = json.loads(receipt.read_text(encoding="utf-8"))
        body.update(declaration)
        receipt.write_text(json.dumps(body), encoding="utf-8")
        data["curator_receipt"] = identity(receipt)
    report.write_text(json.dumps(data), encoding="utf-8")
    with pytest.raises(ValueError, match="fixture|test-only"):
        require_verified_curation(report, receipt, candidates)


def test_false_fixture_flags_and_ordinary_words_do_not_trigger_rejection(tmp_path):
    report, receipt, candidates, data = setup_report(tmp_path)
    ordinary = {"test_only": False, "fixture": False,
                "description": "The words mock, fake, and fixture can be ordinary text."}
    data.update(ordinary)
    body = json.loads(receipt.read_text(encoding="utf-8"))
    body.update(ordinary)
    receipt.write_text(json.dumps(body), encoding="utf-8")
    data["curator_receipt"] = identity(receipt)
    report.write_text(json.dumps(data), encoding="utf-8")
    assert require_verified_curation(report, receipt, candidates) == identity(report)
