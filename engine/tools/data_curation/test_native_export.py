"""Tests use declared synthetic measurements; real counts require the native helper."""
import hashlib
import json
from pathlib import Path
import struct
import sys

import pytest

import native_export as exporter
from native_export import command, parser
from native_selection import framed_bytes, load_candidates, measurements, select, write_frame


def row(index=0, partition="train", group=None):
    key = hashlib.sha256(str(index).encode()).hexdigest()
    return {"prompt": "احسب " + str(index), "answer": "0", "_meta": {
        "id": key, "group": group or key, "partition": partition, "language": "ar",
        "source": "synthetic-test-fixture", "source_row": index, "synthetic": "test_only"}}


def count(item, index=0, pt=10, at=1, context=256):
    p, a = framed_bytes(item)
    return {"index": index, "prompt_bytes": len(p), "response_bytes": len(a),
            "prompt_tokens": pt, "response_tokens": at, "transitions": pt + at + 1,
            "tokens_with_bos_eos": pt + at + 2, "loss_start": pt, "supervised_targets": at + 1,
            "fits_context": pt + at + 1 <= context, "roundtrip": True, "shard_contract": True}


def fixture(tmp_path, rows):
    source = tmp_path / "native_candidates.jsonl"
    source.write_text("".join(json.dumps(r, ensure_ascii=False) + "\n" for r in rows), encoding="utf-8")
    receipt = tmp_path / "receipt.json"
    receipt.write_text(json.dumps({"exit_code": 0, "fatal_errors": [],
        "outputs": {source.name: {"sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
                                  "bytes": source.stat().st_size}},
        "output_counts": {"native_candidates": len(rows)}}), encoding="utf-8")
    return source, receipt


def test_candidates_are_bound_and_short_answer_preserved(tmp_path):
    original = [row()]
    source, receipt = fixture(tmp_path, original)
    assert load_candidates(source, receipt) == original
    source.write_text(source.read_text(encoding="utf-8") + "\n", encoding="utf-8")
    with pytest.raises(ValueError, match="matching curator"):
        load_candidates(source, receipt)


def test_split_group_overlap_is_rejected(tmp_path):
    first = row()
    source, receipt = fixture(tmp_path, [first, row(1, "test", first["_meta"]["group"])])
    with pytest.raises(ValueError, match="crosses partitions"):
        load_candidates(source, receipt)


def test_frame_uses_exact_utf8_and_native_prefix(tmp_path):
    item = row(); item["prompt"] = "قُلْ: ٠ 10\r\nنعم"
    output = tmp_path / "frame.bin"
    write_frame([item], output)
    raw = output.read_bytes(); p, a = framed_bytes(item)
    assert raw == b"NIYTOK1\n" + struct.pack("<II", len(p), len(a)) + p + a


@pytest.mark.parametrize("defect", ["count", "index", "bytes", "contract", "fit", "integer", "truncated", "identity"])
def test_native_measurement_corruption_fails(tmp_path, defect):
    rows = [row()]; item = count(rows[0])
    summary = {"status": "passed", "records": 1, "context_length": 256, "tokenizer_identity": "a" * 64}
    if defect == "count": summary["records"] = 2
    if defect == "index": item["index"] = 1
    if defect == "bytes": item["prompt_bytes"] += 1
    if defect == "contract": item["shard_contract"] = False
    if defect == "fit": item["fits_context"] = False
    if defect == "integer": item["response_tokens"] = True
    if defect == "identity": summary["tokenizer_identity"] = "b" * 64
    output = tmp_path / "stdout.log"; error = tmp_path / "stderr.log"
    output.write_text("" if defect == "truncated" else json.dumps(item) + "\n", encoding="utf-8")
    error.write_text(json.dumps(summary) + "\n", encoding="utf-8")
    with pytest.raises(ValueError):
        measurements(rows, output, error, 256, "a" * 64)


def test_exact_context_boundary_and_overlong_complete_record(tmp_path):
    rows = [row(), row(1)]
    items = [count(rows[0], 0, 200, 55), count(rows[1], 1, 200, 56)]
    output = tmp_path / "stdout.log"; error = tmp_path / "stderr.log"
    output.write_text("\n".join(json.dumps(i) for i in items), encoding="utf-8")
    error.write_text(json.dumps({"status": "passed", "records": 2, "context_length": 256,
                                "tokenizer_identity": "a" * 64}), encoding="utf-8")
    actual = measurements(rows, output, error, 256, "a" * 64)
    assert actual[0]["fits_context"] is True and actual[1]["fits_context"] is False


def test_selection_complete_batches_protects_groups_and_does_not_mutate():
    rows = [row(i) for i in range(19)] + [row(20, "validation"), row(21, "test"), row(22)]
    original = json.loads(json.dumps(rows))
    items = [count(r, i) for i, r in enumerate(rows)]
    items[-1] = count(rows[-1], len(rows) - 1, 256, 1)
    pools, evaluation, generation, excluded, stats = select(rows, items)
    assert len(pools["train"]) == 16 and len(pools["validation"]) == 4
    assert stats["fullpass_updates"] == 2 and len(stats["moved_train_ids_to_validation"]) == 3
    assert len(excluded) == 1 and excluded[0]["id"] == rows[-1]["_meta"]["id"]
    assert pools["test"] == evaluation["test"] == generation
    assert rows == original
    splits = [{r["_meta"]["group"] for r in pool} for pool in pools.values()]
    assert not (splits[0] & splits[1] or splits[0] & splits[2] or splits[1] & splits[2])


def test_group_members_are_never_moved_individually():
    group = "a" * 64
    rows = [row(i, group=group) for i in range(9)] + [row(10, "validation"), row(11, "test")]
    with pytest.raises(ValueError, match="splitting a source group"):
        select(rows, [count(r, i) for i, r in enumerate(rows)])


def test_missing_split_is_blocking():
    rows = [row(i) for i in range(8)]
    with pytest.raises(ValueError, match="split: validation"):
        select(rows, [count(r, i) for i, r in enumerate(rows)])


def test_command_timeout_kills_child_and_retains_failure_receipt(tmp_path):
    directory = tmp_path / "timeout"
    with pytest.raises(ValueError, match="failed"):
        command([sys.executable, "-c", "import time; time.sleep(30)"], directory, 1, timeout=.1)
    receipt = json.loads((directory / "receipt.json").read_text())
    assert receipt["exit_code"] == 124 and receipt["error"] == "timeout"


def test_parser_requires_all_native_inputs():
    with pytest.raises(SystemExit) as exc:
        parser().parse_args([])
    assert exc.value.code == 2


def test_no_empty_generation_file_is_published(tmp_path):
    path = tmp_path / "generation.jsonl"
    assert exporter.optional_generation(path, []) is None
    assert not path.exists()
    assert exporter.optional_generation(path, [row()]) == str(path)
    assert json.loads(path.read_text(encoding="utf-8"))["answer"] == "0"


def test_all_executable_sources_are_pinned_and_changes_block(tmp_path):
    paths = exporter.source_paths(tmp_path / "sft_to_corpus.py")
    assert {p.name for p in paths} == {
        "native_export.py", "native_selection.py", "quality.py", "streams.py", "array_reader.py",
        "native_gate.py", "evidence_snapshot.py", "receipt_contract.py",
        "sft_to_corpus.py", "corpus_common.py", "prep_kaggle_ar.py"}
    helper = tmp_path / "quality.py"
    helper.write_text("# test original\n", encoding="utf-8")
    pinned = [exporter.identity(helper)]
    exporter.check_inputs(pinned)
    helper.write_text("# test changed\n", encoding="utf-8")
    with pytest.raises(ValueError, match="source changed"):
        exporter.check_inputs(pinned)


def test_failed_child_receipt_is_retained_and_logs_bound(tmp_path):
    stages = []
    with pytest.raises(exporter.CommandFailed):
        exporter.run_stage(stages, [sys.executable, "-c", "print('fixture'); raise SystemExit(7)"],
                           tmp_path / "failed", 1)
    assert len(stages) == 1 and stages[0]["exit_code"] == 7
    assert stages[0]["collected_count"] is None
    assert stages[0]["stdout_identity"]["sha256"] == hashlib.sha256(
        Path(stages[0]["log_file"]).read_bytes()).hexdigest()


def test_malformed_successful_child_remains_in_failure_manifest(tmp_path, monkeypatch):
    # A simulated malformed auditor response must never become an accepted count.
    source, receipt = fixture(tmp_path, [row()])
    placeholders = {}
    for name in ("tokenizer", "token-auditor", "niyah-binary", "sft_to_corpus.py",
                 "corpus_common.py", "prep_kaggle_ar.py"):
        path = tmp_path / name
        path.write_text("test fixture", encoding="utf-8")
        placeholders[name] = path
    args = parser().parse_args([
        "--candidates", str(source), "--curator-receipt", str(receipt),
        "--verification-report", str(receipt),
        "--tokenizer", str(placeholders["tokenizer"]), "--token-auditor", str(placeholders["token-auditor"]),
        "--niyah-binary", str(placeholders["niyah-binary"]), "--converter", str(placeholders["sft_to_corpus.py"]),
        "--output", str(tmp_path / "export"), "--tokenizer-identity", "a" * 64])
    def malformed(argv, directory, expected_count, timeout):
        directory.mkdir()
        (directory / "stdout.log").write_text("not JSON", encoding="utf-8")
        (directory / "stderr.log").write_text("not JSON", encoding="utf-8")
        return {"command": argv, "exit_code": 0, "collected_count": None,
                "log_file": str(directory / "stdout.log")}
    monkeypatch.setattr(exporter, "command", malformed)
    monkeypatch.setattr(exporter, "require_verified_curation", lambda *args: exporter.identity(receipt))
    with pytest.raises(ValueError):
        exporter.export(args)
    failure = json.loads((args.output / "failure.json").read_text(encoding="utf-8"))
    assert len(failure["commands"]) == 1 and failure["commands"][0]["exit_code"] == 0
    assert failure["exit_code"] == 1 and not (args.output / "receipt.json").exists()


def test_supervised_native_cli_two_line_contract():
    raw = "NIYAH_SHARD=PASS vocab=4000 tokens=28 samples=2\r\nNIYAH_SHARD_SUPERVISED=PASS delimiters=1\r\n"
    assert exporter.shard_counts(raw, 2, 28) == {"vocab": 4000, "tokens": 28, "samples": 2}
    for invalid in (raw.splitlines()[0] + "\n", raw.replace("delimiters=1", "delimiters=0"),
                    raw.replace("samples=2", "samples=3"), raw.replace("tokens=28", "tokens=29")):
        with pytest.raises(ValueError, match="supervised shard"):
            exporter.shard_counts(invalid, 2, 28)
