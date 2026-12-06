"""Receipt gating and delegation tests; fake entries never perform model training."""
import json
import os
from pathlib import Path
import sys
from concurrent.futures import ThreadPoolExecutor

import pytest

import train_curated as training


def test_missing_data_receipt_cannot_start_controller_or_create_run(tmp_path, monkeypatch):
    args = training.parser().parse_args([
        "--export-receipt", str(tmp_path / "missing.json"), "--run-dir", str(tmp_path / "run")])
    def forbidden(command):
        pytest.fail("Controller must never be called without verified data")
    monkeypatch.setattr(training, "invoke_controller", forbidden)
    with pytest.raises(FileNotFoundError):
        training.launch(args)
    assert not args.run_dir.exists()


def test_new_launcher_intent_binds_shared_evidence_reader(tmp_path, monkeypatch):
    args, _ = configured_launcher(tmp_path, monkeypatch)
    assert training.launch(args) == 0
    intent = json.loads((args.run_dir / "curated-launch.json").read_text(encoding="utf-8"))
    helper = Path(training.__file__).with_name("evidence_snapshot.py")
    assert training.identity(helper) in intent["launcher_sources"]


@pytest.mark.parametrize("data", [
    {}, {"schema": 1, "exit_code": 1, "collected_count": 12},
    {"schema": 1, "exit_code": 0, "collected_count": 0},
    {"schema": True, "exit_code": 0, "collected_count": 12},
    {"schema": 1, "exit_code": False, "collected_count": 12}])
def test_incomplete_export_never_defaults_to_success(tmp_path, data):
    path = tmp_path / "receipt.json"
    path.write_text(json.dumps(data), encoding="utf-8")
    with pytest.raises(ValueError):
        training.verify_export(path)


def test_missing_native_arguments_block_before_launch(tmp_path):
    args = training.parser().parse_args([
        "--export-receipt", str(tmp_path / "receipt.json"), "--run-dir", str(tmp_path / "run")])
    with pytest.raises(ValueError, match="controller"):
        training.new_command(args, {})
    assert not args.run_dir.exists()


def test_same_process_delegation_preserves_exit_and_path(tmp_path):
    entry = tmp_path / "fixture_entry.py"
    entry.write_text("def main(argv):\n    return 7 if argv == ['--fixture'] else 2\n", encoding="utf-8")
    before = sys.path.copy()
    assert training.invoke_controller([sys.executable, str(entry), "--fixture"]) == 7
    assert sys.path == before


def test_keyboard_interrupt_propagates_for_native_cleanup(tmp_path):
    entry = tmp_path / "fixture_entry.py"
    entry.write_text("def main(argv):\n    raise KeyboardInterrupt()\n", encoding="utf-8")
    before = sys.path.copy()
    with pytest.raises(KeyboardInterrupt):
        training.invoke_controller([sys.executable, str(entry)])
    assert sys.path == before


@pytest.mark.parametrize("value", ["None", "False"])
def test_missing_integer_controller_exit_never_becomes_success(tmp_path, value):
    entry = tmp_path / "fixture_entry.py"
    entry.write_text("def main(argv):\n    return " + value + "\n", encoding="utf-8")
    with pytest.raises(ValueError, match="integer exit code"):
        training.invoke_controller([sys.executable, str(entry)])


def test_cli_gate_failure_is_nonzero(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(sys, "argv", ["train_curated.py", "--export-receipt", str(tmp_path / "missing.json"),
                                     "--run-dir", str(tmp_path / "run")])
    assert training.main() == 1
    assert "CURATED_TRAINING_BLOCKED" in capsys.readouterr().err


def configured_launcher(tmp_path, monkeypatch):
    """Stub only the data verifier to exercise launch-state recovery, not training."""
    entry = tmp_path / "fixture_controller.py"
    entry.write_text(
        "import json\nfrom pathlib import Path\n"
        "def main(argv):\n"
        "    root=Path(argv[argv.index('--run-dir')+1])\n"
        "    with (root/'fixture_calls.jsonl').open('a', encoding='utf-8') as out:\n"
        "        out.write(json.dumps(argv)+'\\n')\n"
        "    (root/'config.json').write_text('{}', encoding='utf-8')\n"
        "    return 0\n", encoding="utf-8")
    files = {}
    for name in ("monitored_core.py", "monitored_eval.py", "engine.py", "trainer", "validator",
                 "eval", "model.ckpt", "model.cur", "model.ckpt.pending", "model.ckpt.complete",
                 "tokenizer", "train.srd", "validation.srd", "test.srd", "export.json", "gate.json"):
        path = tmp_path / name
        path.write_text("explicit unit-test placeholder", encoding="utf-8")
        files[name] = path
    # API double for the already-tested native engine's immutable JSON writer.
    files["engine.py"].write_text(
        "import json, os, uuid\nfrom pathlib import Path\n"
        "def write_json(path, value, replace=False):\n"
        "    assert replace is False\n"
        "    path=Path(path); temp=path.with_name(path.name+'.tmp-'+uuid.uuid4().hex)\n"
        "    try:\n"
        "        with temp.open('x', encoding='utf-8') as out:\n"
        "            json.dump(value,out,ensure_ascii=False); out.flush(); os.fsync(out.fileno())\n"
        "        os.link(temp,path)\n"
        "    finally:\n"
        "        if temp.exists(): temp.unlink()\n", encoding="utf-8")
    report = {"curation_verification": training.identity(files["gate.json"]),
              "tokenizer_file": training.identity(files["tokenizer"]), "tokenizer_identity": "a" * 64,
              "outputs": {name: training.identity(files[name]) for name in ("train.srd", "validation.srd", "test.srd")},
              "selection": {"pool_counts": {"train": 16}, "evaluation_counts": {"validation": 2, "test": 2},
                            "generation_file": None}}
    monkeypatch.setattr(training, "verify_export", lambda path: report)
    base = ["--export-receipt", str(files["export.json"]), "--run-dir", str(tmp_path / "run")]
    first = base + ["--controller", str(entry), "--engine-script", str(files["engine.py"]),
                   "--train-binary", str(files["trainer"]), "--validator-binary", str(files["validator"]),
                   "--eval-binary", str(files["eval"]), "--checkpoint-in", str(files["model.ckpt"]),
                   "--cursor-in", str(files["model.cur"])]
    return training.parser().parse_args(first), base


def test_interrupted_first_launch_recovers_full_args_then_uses_short_resume(tmp_path, monkeypatch):
    first, base = configured_launcher(tmp_path, monkeypatch)
    actual = training.invoke_controller
    def interrupt(command):
        raise KeyboardInterrupt()
    monkeypatch.setattr(training, "invoke_controller", interrupt)
    with pytest.raises(KeyboardInterrupt):
        training.launch(first)
    intent = first.run_dir / "curated-launch.json"
    saved = intent.read_bytes()
    assert not (first.run_dir / "config.json").exists()
    monkeypatch.setattr(training, "invoke_controller", actual)
    assert training.launch(training.parser().parse_args(base)) == 0
    assert training.launch(training.parser().parse_args(base)) == 0
    calls = [json.loads(line) for line in (first.run_dir / "fixture_calls.jsonl").read_text(encoding="utf-8").splitlines()]
    assert "--engine-script" in calls[0]
    assert calls[1] == ["--run-dir", str(first.run_dir.resolve())]
    assert intent.read_bytes() == saved


@pytest.mark.parametrize("defect", ["controller", "source_inventory", "command", "native_input"])
def test_resume_binding_tampering_is_blocked(tmp_path, monkeypatch, defect):
    first, base = configured_launcher(tmp_path, monkeypatch)
    assert training.launch(first) == 0
    path = first.run_dir / "curated-launch.json"
    intent = json.loads(path.read_text(encoding="utf-8"))
    if defect == "controller":
        other = tmp_path / "other.py"
        other.write_text("raise AssertionError('must not execute')", encoding="utf-8")
        intent["controller"] = str(other)
    elif defect == "source_inventory":
        intent["launcher_sources"] = []
    elif defect == "command":
        intent["command"] += ["--max-updates", "1"]
    else:
        (tmp_path / "engine.py").write_text("changed input", encoding="utf-8")
    path.write_text(json.dumps(intent), encoding="utf-8")
    with pytest.raises(ValueError):
        training.launch(training.parser().parse_args(base))


def test_resume_never_silently_ignores_new_training_options(tmp_path, monkeypatch):
    first, base = configured_launcher(tmp_path, monkeypatch)
    assert training.launch(first) == 0
    with pytest.raises(ValueError, match="options are frozen"):
        training.launch(training.parser().parse_args(base + ["--max-updates", "1"]))


def test_interrupted_intent_publication_leaves_no_partial_intent(tmp_path, monkeypatch):
    first, _ = configured_launcher(tmp_path, monkeypatch)
    def interrupted_link(*args):
        raise KeyboardInterrupt()
    monkeypatch.setattr(os, "link", interrupted_link)
    with pytest.raises(KeyboardInterrupt):
        training.launch(first)
    assert not (first.run_dir / "curated-launch.json").exists()
    assert not list(first.run_dir.glob("*.tmp-*"))


def test_concurrent_first_launch_never_replaces_intent_or_delegates_twice(tmp_path, monkeypatch):
    first, _ = configured_launcher(tmp_path, monkeypatch)
    called = []
    def invoke(command):
        called.append(command)
        return 0
    monkeypatch.setattr(training, "invoke_controller", invoke)
    def attempt():
        try:
            return training.launch(first)
        except (ValueError, FileExistsError):
            return "blocked"
    with ThreadPoolExecutor(max_workers=2) as executor:
        outcomes = list(executor.map(lambda _: attempt(), range(2)))
    assert sorted(outcomes, key=str) == [0, "blocked"]
    assert len(called) == 1
    intent = json.loads((first.run_dir / "curated-launch.json").read_text(encoding="utf-8"))
    assert intent["command"] == called[0]


@pytest.mark.parametrize("error,expected", [(KeyboardInterrupt, 130), (RuntimeError, 1)])
def test_launcher_exception_receipt_matches_actual_cli_exit(tmp_path, monkeypatch, error, expected):
    from types import SimpleNamespace
    first, _ = configured_launcher(tmp_path, monkeypatch)

    def fail_controller(command):
        raise error("simulated controller interruption")

    monkeypatch.setattr(training, "invoke_controller", fail_controller)
    monkeypatch.setattr(training, "parser", lambda: SimpleNamespace(parse_args=lambda: first))
    assert training.main() == expected
    receipts = list(first.run_dir.glob("launcher-*/receipt.json"))
    assert len(receipts) == 1
    receipt = json.loads(receipts[0].read_text(encoding="utf-8"))
    assert receipt["exit_code"] == expected
    assert receipt["error_type"] == error.__name__
    assert Path(receipt["log_file"]).is_file()
    assert Path(receipt["stderr_file"]).is_file()


@pytest.mark.parametrize("exit_value,expected", [(None, 0), (7, 7), ("failed", 1), (True, 1), (False, 0)])
def test_launcher_system_exit_keeps_process_semantics_and_numeric_receipt(tmp_path, monkeypatch, exit_value, expected):
    first, _ = configured_launcher(tmp_path, monkeypatch)

    def exit_controller(command):
        raise SystemExit(exit_value)

    monkeypatch.setattr(training, "invoke_controller", exit_controller)
    with pytest.raises(SystemExit) as exc:
        training.launch(first)
    assert exc.value.code == exit_value
    receipt = json.loads(next(first.run_dir.glob("launcher-*/receipt.json")).read_text(encoding="utf-8"))
    assert type(receipt["exit_code"]) is int
    assert receipt["exit_code"] == expected
    assert receipt["error_type"] == "SystemExit"


def verified_export_fixture(tmp_path):
    """Synthetic format-only evidence for the export verifier, never training."""
    from test_native_gate import setup_report
    gate, curator, candidates, gate_data = setup_report(tmp_path)
    candidates.write_text("".join(json.dumps({"fixture_index": i}) + "\n" for i in range(10)))
    curator_data = json.loads(curator.read_text())
    curator_data["output_counts"]["native_candidates"] = 10
    curator.write_text(json.dumps(curator_data))
    gate_data["curator_receipt"] = training.identity(curator)
    gate_data["artifacts"]["native_candidates"] = {**training.identity(candidates), "records": 10}
    gate.write_text(json.dumps(gate_data))
    (tmp_path / "TEST_FIXTURE_README.txt").write_text("Synthetic format tests; no native execution.")
    token = tmp_path / "tokenizer.bin"
    token.write_bytes(b"synthetic fixture, not a tokenizer")
    outputs, stages = {}, []
    for name, count in (("train", 8), ("validation", 1), ("test", 1)):
        shard = tmp_path / (name + ".srd")
        shard.write_bytes(b"synthetic fixture, not a native shard")
        stdout, stderr = tmp_path / (name + ".stdout"), tmp_path / (name + ".stderr")
        stdout.write_text(f"NIYAH_SHARD=PASS vocab=4000 tokens={count * 13} samples={count}\n"
                          "NIYAH_SHARD_SUPERVISED=PASS delimiters=1\n", encoding="utf-8")
        stderr.write_text("", encoding="utf-8")
        outputs[shard.name] = training.identity(shard)
        stages.append({"command": ["test-fixture", "shard", "--shard-out", str(shard)],
                       "exit_code": 0, "collected_count": count, "count_kind": "verified_native_output",
                       "log_file": str(stdout), "stderr_file": str(stderr),
                       "stdout_identity": training.identity(stdout), "stderr_identity": training.identity(stderr),
                       "metrics": {"vocab": 4000, "tokens": count * 13, "samples": count}})
    body = {"schema": 1, "exit_code": 0, "collected_count": 10,
            "curation_verification": training.identity(gate), "curator_receipt": training.identity(curator),
            "native_candidates": training.identity(candidates), "tokenizer_file": training.identity(token),
            "inputs": [training.identity(token)], "source_files": [training.identity(Path(training.__file__))],
            "outputs": outputs, "commands": stages,
            "selection": {"text_truncated": False, "effective_batch": 8, "pool_counts": {"train": 8},
                          "evaluation_counts": {"validation": 1, "test": 1}, "fullpass_updates": 1,
                          "generation_file": None}}
    path = tmp_path / "export.json"
    path.write_text(json.dumps(body), encoding="utf-8")
    return path, body


def test_export_receipt_cannot_change_after_parse(tmp_path, monkeypatch):
    path, body = verified_export_fixture(tmp_path)
    assert training.verify_export(path) == body
    parse = training.strict_json

    def mutate_after_parse(text):
        approved = parse(text)
        before = path.stat()
        path.write_bytes(path.read_bytes().replace(b'"exit_code": 0', b'"exit_code": 1', 1))
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
        return approved

    monkeypatch.setattr(training, "strict_json", mutate_after_parse)
    with pytest.raises(ValueError, match="changed"):
        training.verify_export(path)


@pytest.mark.parametrize("when", ["after_verification", "after_intent"])
def test_launcher_never_rebinds_changed_export_before_delegation(tmp_path, monkeypatch, when):
    args, _ = configured_launcher(tmp_path, monkeypatch)
    hook = "verify_export" if when == "after_verification" else "publish_intent"
    original = getattr(training, hook)
    calls = []

    def mutate_after_boundary(*values):
        result = original(*values)
        before = args.export_receipt.stat()
        data = args.export_receipt.read_bytes()
        args.export_receipt.write_bytes(bytes([data[0] ^ 32]) + data[1:])
        os.utime(args.export_receipt, ns=(before.st_atime_ns, before.st_mtime_ns))
        return result

    monkeypatch.setattr(training, hook, mutate_after_boundary)
    monkeypatch.setattr(training, "invoke_controller", lambda command: calls.append(command))
    with pytest.raises(ValueError, match="changed"):
        training.launch(args)
    assert calls == []
    if when == "after_verification":
        assert not args.run_dir.exists()


@pytest.mark.parametrize("when", ["before_verification", "after_intent"])
def test_failure_marker_blocks_even_retained_success_receipt(tmp_path, monkeypatch, when):
    args, _ = configured_launcher(tmp_path, monkeypatch)
    marker = args.export_receipt.parent / "failure.json"
    calls = []
    if when == "before_verification":
        marker.write_text("", encoding="utf-8")
    else:
        original = training.publish_intent

        def mark_failed(*values):
            original(*values)
            marker.write_text("", encoding="utf-8")

        monkeypatch.setattr(training, "publish_intent", mark_failed)
    monkeypatch.setattr(training, "invoke_controller", lambda command: calls.append(command))
    with pytest.raises(ValueError, match="failure marker"):
        training.launch(args)
    assert calls == []
    if when == "before_verification":
        assert not args.run_dir.exists()


def test_export_verifier_rejects_failure_marker_before_acceptance(tmp_path):
    path, _ = verified_export_fixture(tmp_path)
    (path.parent / "failure.json").write_text("", encoding="utf-8")
    with pytest.raises(ValueError, match="failure marker"):
        training.verify_export(path)
