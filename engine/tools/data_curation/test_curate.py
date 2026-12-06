import hashlib
import json
from pathlib import Path
import sqlite3
import pytest

from curate import adapt, audit


def test_full_scan_dedup_conflicts_holdout_and_hashes(tmp_path):
    train = tmp_path / "train.jsonl"
    held = tmp_path / "held.jsonl"
    samples = [
        {"prompt": "كم واحد؟", "answer": "1"},
        {"prompt": "كم واحد؟", "answer": "1", "timestamp": 99},
        {"prompt": "مختلف؟", "answer": "نعم"},
        {"prompt": "مختلف؟", "answer": "لا"},
        {"prompt": "فارغ؟", "answer": ""},
        {"prompt": "سليم", "answer": "0"},
    ]
    train.write_text("\n".join(json.dumps(x, ensure_ascii=False) for x in samples) + '\n{"bad":NaN}\n', encoding="utf-8")
    held.write_text(json.dumps(samples[0], ensure_ascii=False) + "\n", encoding="utf-8")
    before = train.read_bytes()
    policy = tmp_path / "policy.json"
    policy.write_text(json.dumps({"sources": [
        {"path": str(train), "training_allowed": True, "license": "test-fixture"},
        {"path": str(held), "training_allowed": True, "license": "test-fixture", "partition": "test"},
    ]}), encoding="utf-8")
    out = tmp_path / "output"
    result = audit(policy, out)
    assert result["exit_code"] == 0
    assert result["collected_count"] == 8
    assert result["input_counts"]["exact_duplicate_records"] == 2
    assert result["input_counts"]["invalid_records"] == 1
    assert result["output_counts"]["merged"] == 2
    rows = [json.loads(x) for x in (out / "test.jsonl").read_text(encoding="utf-8").splitlines()]
    assert any(row["messages"][0]["content"] == "كم واحد؟" for row in rows)
    trained = [json.loads(x) for x in (out / "train.jsonl").read_text(encoding="utf-8").splitlines()]
    assert all(row["messages"][0]["content"] != "كم واحد؟" for row in trained)
    assert train.read_bytes() == before
    for name, expected in result["outputs"].items():
        assert expected["sha256"] == hashlib.sha256((out / name).read_bytes()).hexdigest()
    with pytest.raises(FileExistsError):
        audit(policy, out)


def test_explicit_dataset_adapters_do_not_flatten_thinking():
    raw = {"question": "q", "answer": "a", "messages": [{"thinking": "analysis"}]}
    assert adapt(raw, "gsm8k") == {"prompt": "q", "answer": "a"}
    assert adapt({"input": "q", "output": "a"}, "physics") == {"prompt": "q", "answer": "a"}


def test_nemotron_final_answer_adapter_is_explicit_and_nonmutating():
    raw = {"messages": [{"role": "user", "content": "q"},
                        {"role": "assistant", "content": "a", "reasoning_content": "source trace"}], "tools": []}
    selected = adapt(raw, "nemotron_answer_only")
    assert selected["messages"][1] == {"role": "assistant", "content": "a"}
    assert raw["messages"][1]["reasoning_content"] == "source trace"
    raw["messages"][1]["tool_calls"] = []
    with pytest.raises(ValueError, match="unknown_message_fields"):
        adapt(raw, "nemotron_answer_only")


def fixture_run(tmp_path, sources):
    policy = []
    for index, (rows, settings) in enumerate(sources):
        path = tmp_path / (str(index) + ".jsonl")
        path.write_text("\n".join(json.dumps(row, ensure_ascii=False) for row in rows) + "\n", encoding="utf-8")
        policy.append({"path": str(path), **settings})
    config = tmp_path / "policy.json"
    config.write_text(json.dumps({"sources": policy}), encoding="utf-8")
    out = tmp_path / "output"
    return audit(config, out), out


def output_rows(out, name):
    return [json.loads(line) for line in (out / name).read_text(encoding="utf-8").splitlines()]


@pytest.mark.parametrize("benchmark", [
    {"prompt": "سؤال الاختبار المستقل", "instruction_id_list": ["format"], "kwargs": "{}"},
    {"prompt": "سؤال الاختبار المستقل", "canonical_solution": "return 0", "test": "code"},
    {"prompt": "سؤال الاختبار المستقل", "code": "return 0", "test_list": "[]"},
])
def test_heldout_prompt_protected_independently_of_sft_schema(tmp_path, benchmark):
    result, out = fixture_run(tmp_path, [
        ([benchmark], {"partition": "test", "training_allowed": False}),
        ([{"prompt": benchmark["prompt"], "answer": "جواب صحيح"}], {"training_allowed": True}),
    ])
    assert result["exit_code"] == 0
    assert result["input_counts"]["unsupported_or_invalid"] == 1
    assert result["input_counts"]["protected_prompts_indexed"] == 1
    assert not output_rows(out, "train.jsonl")
    assert output_rows(out, "test.jsonl")[0]["messages"][0]["content"] == benchmark["prompt"]
    assert any(row["kind"] == "heldout_prompt_index" for row in output_rows(out, "source_index.jsonl"))


def test_reference_only_holdout_participates_in_prompt_near_matching(tmp_path):
    shared = ("اشرح خطوات مراجعة البيانات المحلية وفحص القيم المفقودة وتحديد السجلات المتشابهة "
              "وحفظ الملفات الأصلية مع توثيق مصدر كل معلومة وقياس جودة النتائج قبل بدء التدريب "
              "ثم وضح طريقة فصل الأمثلة المستقلة لضمان عدم انتقال إجابات الاختبار إلى مجموعة التعلم ")
    heldout = shared + "بعناية"
    candidate = shared + "بدقة"
    result, out = fixture_run(tmp_path, [
        ([{"prompt": heldout, "instruction_id_list": []}], {"partition": "test", "training_allowed": False}),
        ([{"prompt": candidate, "answer": "وصف مستقل مختلف"}], {"training_allowed": True}),
    ])
    assert result["input_counts"]["near_prompt_pairs"] >= 1
    assert not output_rows(out, "train.jsonl")
    assert output_rows(out, "test.jsonl")[0]["messages"][0]["content"] == candidate
    assert any(row["scope"] == "prompt" for row in output_rows(out, "near_duplicates.jsonl"))


def test_duplicate_promotion_preserves_selected_source_provenance(tmp_path):
    record = {"prompt": "مصدر موثق", "answer": "جواب", "uuid": "source-id", "family_id": "family"}
    result, out = fixture_run(tmp_path, [
        ([record], {"training_allowed": False, "license": "unknown", "synthetic": "true"}),
        ([record], {"training_allowed": True, "license": "Apache-2.0", "synthetic": "false"}),
    ])
    metadata = output_rows(out, "merged.jsonl")[0]["_meta"]
    assert metadata["synthetic"] == "false"
    assert metadata["license"] == "Apache-2.0"
    assert Path(metadata["source"]).name == "1.jsonl"
    occurrences = [row for row in output_rows(out, "source_index.jsonl") if row["kind"] == "record"]
    assert [row["synthetic"] for row in occurrences] == ["true", "false"]
    assert all(row["source_record_id"] == "source-id" and row["family_id"] == "family" for row in occurrences)


def test_missing_input_produces_failed_receipt(tmp_path):
    config = tmp_path / "policy.json"
    config.write_text(json.dumps({"sources": [{"path": str(tmp_path / "missing.jsonl"), "training_allowed": True}]}))
    out = tmp_path / "output"
    result = audit(config, out)
    assert result["exit_code"] == 1
    assert result["collected_count"] == 0
    assert result["files"][0]["status"] == "failed_incomplete_scan"
    assert json.loads((out / "receipt.json").read_text())["fatal_errors"]


def test_hash_failure_is_receipted(tmp_path, monkeypatch):
    import curate
    original = curate.sha256_file
    def fail_input(path):
        if Path(path).name == "0.jsonl":
            raise OSError("simulated read failure")
        return original(path)
    monkeypatch.setattr(curate, "sha256_file", fail_input)
    result, out = fixture_run(tmp_path, [([{"prompt": "p", "answer": "a"}], {"training_allowed": True})])
    assert result["exit_code"] == 1
    assert "simulated read failure" in result["fatal_errors"][0]["error"]
    assert (out / "receipt.json").is_file()


def test_protected_quality_failure_keeps_no_full_answer_copy(tmp_path):
    answer = "CORRUPTED_ANSWER_\ufffd_DO_NOT_COPY"
    result, out = fixture_run(tmp_path, [
        ([{"prompt": "سؤال محفوظ", "answer": answer}], {"partition": "test", "training_allowed": False}),
    ])
    assert result["input_counts"]["quality_review"] == 1
    with sqlite3.connect(out / "index.sqlite") as db:
        assert db.execute("SELECT body FROM items").fetchall() == [("",)]
    for path in out.glob("*.jsonl"):
        assert answer not in path.read_text(encoding="utf-8")


def test_per_record_license_conflict_cannot_be_overridden_by_source(tmp_path):
    result, out = fixture_run(tmp_path, [
        ([{"prompt": "سؤال مرخص", "answer": "جواب", "license": "CC-BY-NC-4.0"}],
         {"training_allowed": True, "license": "CC-BY-4.0"}),
    ])
    assert not output_rows(out, "merged.jsonl")
    assert result["input_counts"]["row_license_conflicts_with_source_policy"] == 1
    entry = output_rows(out, "source_index.jsonl")[0]
    assert entry["row_license"] == "CC-BY-NC-4.0"
    assert entry["source_policy_license"] == "CC-BY-4.0"
    assert output_rows(out, "reference_index.jsonl")[0]["license"] == "CC-BY-NC-4.0"


def test_matching_per_record_license_and_synthetic_provenance(tmp_path):
    result, out = fixture_run(tmp_path, [
        ([{"prompt": "سؤال مرخص", "answer": "جواب", "license": "cc-by-4.0"}],
         {"training_allowed": True, "license": "CC-BY-4.0", "synthetic": "true"}),
    ])
    assert result["output_counts"]["merged"] == 1
    entry = output_rows(out, "source_index.jsonl")[0]
    assert entry["row_license"] == "cc-by-4.0"
    assert entry["synthetic"] == "true"


@pytest.mark.parametrize("existing", [False, True])
def test_atomic_json_replace_failure_preserves_previous_document_and_cleans_temp(tmp_path, monkeypatch, existing):
    import curate
    target = tmp_path / "progress.json"
    previous = b'{"files_completed": 7}'
    if existing:
        target.write_bytes(previous)

    def refuse_replace(temporary, destination):
        assert Path(destination) == target
        assert json.loads(Path(temporary).read_text(encoding="utf-8")) == {"text": "بيانات سليمة"}
        assert target.read_bytes() == previous if existing else not target.exists()
        raise PermissionError("simulated atomic publication failure")

    monkeypatch.setattr(curate.os, "replace", refuse_replace)
    with pytest.raises(PermissionError, match="publication failure"):
        curate.write_json(target, {"text": "بيانات سليمة"})
    assert target.read_bytes() == previous if existing else not target.exists()
    assert not list(tmp_path.glob(".*.tmp"))


def test_atomic_json_success_and_invalid_value_preserve_published_json(tmp_path):
    import curate
    target = tmp_path / "progress.json"
    curate.write_json(target, {"text": "العربية", "count": 1})
    before = target.read_bytes()
    with pytest.raises(ValueError):
        curate.write_json(target, {"bad": float("nan")})
    assert target.read_bytes() == before
    assert json.loads(before) == {"text": "العربية", "count": 1}
    assert not list(tmp_path.glob(".*.tmp"))


def test_heartbeat_is_time_limited_and_does_not_grant_acceptance(tmp_path):
    import curate
    now = [0.0]
    path = tmp_path / "heartbeat.json"
    beat = curate.Heartbeat(path, 4, interval=5.0, clock=lambda: now[0])
    assert beat.publish("scanning_source", 1, {"records": 10}, source="/source.jsonl", row=1)
    first = path.read_bytes()
    now[0] = 4.999
    assert not beat.publish("scanning_source", 1, {"records": 10}, row=10000)
    assert path.read_bytes() == first
    now[0] = 5.0
    assert beat.publish("scanning_source", 1, {"records": 10}, row=10001,
                        source_counts={"records": 10001})
    value = json.loads(path.read_text(encoding="utf-8"))
    assert value["current_source_row"] == 10001
    assert value["completed_file_counts"] == {"records": 10}
    assert value["files_completed"] == 1 and value["files_total"] == 4
    assert value["acceptance_granted"] is False
    assert "exit_code" not in value


def test_rejected_rows_publish_heartbeat_without_inflating_completed_file_progress(tmp_path, monkeypatch):
    import curate
    source = tmp_path / "source.jsonl"
    source.write_text('{\n{"unsupported":1}\n' + json.dumps({"prompt": "سؤال", "answer": "جواب"}) + "\n", encoding="utf-8")
    policy = tmp_path / "policy.json"
    policy.write_text(json.dumps({"sources": [{"path": str(source), "training_allowed": True}]}), encoding="utf-8")
    output = tmp_path / "output"
    now = [0.0]
    actual_heartbeat, actual_records = curate.Heartbeat, curate.records
    monkeypatch.setattr(curate, "Heartbeat", lambda path, total: actual_heartbeat(path, total, clock=lambda: now[0]))
    observed = []

    def watched_records(path, info):
        for row, obj, error in actual_records(path, info):
            now[0] += 6.0
            yield row, obj, error
            beat = json.loads((output / "heartbeat.json").read_text(encoding="utf-8"))
            assert beat["phase"] == "scanning_source"
            assert beat["current_source_row"] == row
            assert beat["files_completed"] == 0
            assert beat["current_source_counts"]["records"] == row
            assert not (output / "progress.json").exists()
            assert not (output / "receipt.json").exists()
            observed.append(row)

    monkeypatch.setattr(curate, "records", watched_records)
    result = curate.audit(policy, output)
    assert observed == [1, 2, 3]
    assert result["exit_code"] == 0 and result["collected_count"] == 3
    progress = json.loads((output / "progress.json").read_text(encoding="utf-8"))
    assert set(progress) == {"files_completed", "files_total", "counts", "fatal_errors"}
    assert progress["files_completed"] == 1 and progress["counts"]["records"] == 3
    assert "heartbeat.json" not in result["outputs"]


def test_final_receipt_is_published_after_sqlite_writer_closes(tmp_path, monkeypatch):
    import curate
    write_json = curate.write_json
    receipt_seen = []

    def inspect_publication(path, value):
        if Path(path).name == "receipt.json":
            assert not any((Path(path).parent / ("index.sqlite" + suffix)).exists()
                           for suffix in ("-wal", "-shm", "-journal"))
            receipt_seen.append(True)
        write_json(path, value)

    monkeypatch.setattr(curate, "write_json", inspect_publication)
    result, _ = fixture_run(tmp_path, [([{"prompt": "سؤال", "answer": "جواب"}], {"training_allowed": True})])
    assert result["exit_code"] == 0 and receipt_seen == [True]


def test_sqlite_close_failure_cannot_publish_success_receipt(tmp_path, monkeypatch):
    import curate
    connect = curate.sqlite3.connect

    class FailingClose:
        def __init__(self, *args, **kwargs):
            self.connection = connect(*args, **kwargs)

        def __getattr__(self, name):
            return getattr(self.connection, name)

        def close(self):
            self.connection.close()
            raise OSError("simulated database close failure")

    monkeypatch.setattr(curate.sqlite3, "connect", FailingClose)
    with pytest.raises(OSError, match="database close failure"):
        fixture_run(tmp_path, [([{"prompt": "سؤال", "answer": "جواب"}], {"training_allowed": True})])
    assert not (tmp_path / "output" / "receipt.json").exists()
