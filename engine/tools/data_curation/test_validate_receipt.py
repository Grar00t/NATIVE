"""Temporary synthetic contract tests, never real corpus/gate attestations.

The simulated passing receipts below deliberately exercise the positive
validation path. Their JUnit/log artifacts are fixture data, not evidence that
the source gate ran. All fixtures live in disposable directories bearing an
explicit TEST_FIXTURE_README and are never exported into training directories.
"""
from argparse import Namespace
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

from curate import audit
from receipt_contract import CODE_FILES, sha_value
from streams import sha256_file
from validate_receipt import parser, validate


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


class ReceiptFixture(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="niyah-validator-contract-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        (self.root / "TEST_FIXTURE_README.txt").write_text(
            "SYNTHETIC TEST FIXTURES ONLY. No original data, actual training, "
            "or real source-gate execution is represented here.\n", encoding="utf-8")
        self.runtime = self.root / "runtime"
        self.runtime.mkdir()
        for name in CODE_FILES:
            shutil.copyfile(Path(__file__).with_name(name), self.runtime / name)
        self.gate_dir = self.root / "source-gate"
        self.gate_dir.mkdir()
        cases = "".join('<testcase name="simulated-%d"/>' % i for i in range(60))
        (self.gate_dir / "pytest.xml").write_text(
            '<testsuites><testsuite tests="60" errors="0" failures="0" skipped="0">'
            + cases + "</testsuite></testsuites>", encoding="utf-8")
        (self.gate_dir / "pytest.log").write_text(
            "60 passed\n", encoding="utf-8")
        write_json(self.gate_dir / "receipt.json", {
            "command": [sys.executable, "-m", "pytest", "-q", str(self.runtime),
                        "--junitxml", str(self.gate_dir / "pytest.xml")],
            "exit_code": 0, "collected_count": 60,
            "counts": {"tests": 60, "errors": 0, "failures": 0, "skipped": 0},
            "log_file": str(self.gate_dir / "pytest.log"),
            "source_files": {name: sha256_file(self.runtime / name) for name in CODE_FILES},
            "created_utc": "2020-01-01T00:00:00+00:00"})
        regular = [{"prompt": "اكتب رقم الحالة " + str(i), "answer": str(i)} for i in range(12)]
        regular[0]["family_id"] = regular[1]["family_id"] = "first-family"
        regular += [dict(regular[1]), {"prompt": "سؤال\bتالف\ufffd", "answer": "خطأ"},
                    {"prompt": "هل يوجد جواب", "answer": ""}, {"unsupported": "schema"},
                    {"text": "هذا نص عربي محفوظ لقياس البنية فقط"},
                    {"prompt": "اشرح استخدام mock في اختبار برمجي", "answer": "محاكاة مكون للاختبار"}]
        blocks = [
            (regular, None),
            ([{"prompt": "اكتب رمز التحقق 200", "answer": "200"}], "validation"),
            ([dict(regular[0]), {"prompt": "اكتب رمز الاختبار 300", "answer": "300"}], "test"),
        ]
        sources = []
        for index, (rows, split) in enumerate(blocks):
            path = self.root / ("source-%d.jsonl" % index)
            path.write_text("".join(json.dumps(row, ensure_ascii=False) + "\n" for row in rows)
                            + ("{malformed}\n" if index == 0 else ""), encoding="utf-8")
            source = {"path": str(path), "scope": "record_audit", "training_allowed": True,
                      "license": "Apache-2.0", "synthetic": "procedural",
                      "dataset": "local-example", "family_namespace": "local-example"}
            if split:
                source["partition"] = split
            sources.append(source)
        self.policy_path = self.root / "expected-policy.json"
        self.policy_path.write_text(json.dumps({"version": 1, "sources": sources}), encoding="utf-8")
        self.run = self.root / "curation"
        self.rebuild()
        self.serial = 0

    def rebuild(self):
        """Re-run only the disposable, explicitly labeled synthetic fixtures."""
        if self.run.exists():
            shutil.rmtree(self.run)
        with redirect_stdout(io.StringIO()):
            audit(self.policy_path, self.run)
        receipt = self.receipt()
        receipt["command"] = [sys.executable, str(self.runtime / "curate.py"),
                              "--policy", str(self.policy_path), "--output", str(self.run)]
        self.save_receipt(receipt)

    def receipt(self):
        return json.loads((self.run / "receipt.json").read_text(encoding="utf-8"))

    def save_receipt(self, value):
        write_json(self.run / "receipt.json", value)

    def rows(self, name):
        return [json.loads(line) for line in (self.run / (name + ".jsonl")).read_text(encoding="utf-8").splitlines()]

    def replace_rows(self, name, rows):
        path = self.run / (name + ".jsonl")
        path.write_text("".join(json.dumps(row, ensure_ascii=False) + "\n" for row in rows), encoding="utf-8")
        receipt = self.receipt()
        receipt["outputs"][path.name] = {"bytes": path.stat().st_size, "sha256": sha256_file(path)}
        self.save_receipt(receipt)

    def check(self, expected=0, contains=None):
        self.serial += 1
        args = Namespace(receipt=self.run / "receipt.json", policy=self.policy_path,
                         source_gate=self.gate_dir / "receipt.json", curator_source=self.runtime,
                         output=self.root / ("verification-%d" % self.serial))
        result = validate(args)
        self.assertEqual(result["exit_code"], expected, result.get("error"))
        self.assertEqual(result["status"], "verified" if expected == 0 else "rejected")
        if contains:
            self.assertIn(contains, result["error"])
        self.assertEqual(json.loads((args.output / "report.json").read_text(encoding="utf-8")), result)
        self.assertTrue(Path(result["log_file"]).is_file())
        return result

    def reconcile_header_fixtures(self, receipt):
        """Update simulated summaries so a negative test reaches the deeper check."""
        aggregate = Counter()
        for file in receipt["files"]:
            aggregate.update(file["counts"])
        receipt["input_counts"] = {**dict(aggregate), **{
            key: value for key, value in receipt["input_counts"].items()
            if key in {"near_pairs", "near_prompt_pairs"}}}
        self.save_receipt(receipt)
        progress = json.loads((self.run / "progress.json").read_text(encoding="utf-8"))
        progress["counts"] = dict(aggregate)
        write_json(self.run / "progress.json", progress)
        (self.run / "audit.log").write_text("".join(json.dumps(row) + "\n" for row in receipt["files"]),
                                           encoding="utf-8")

class ReceiptValidationTests(ReceiptFixture):
    def test_complete_contract_counts_and_hashes(self):
        result = self.check()
        self.assertEqual(result["fixture_records"], 0)
        self.assertGreater(result["fixture_provenance_checks"], 0)
        self.assertEqual(result["curator_receipt"]["sha256"], sha256_file(self.run / "receipt.json"))
        self.assertEqual(result["artifacts"]["native_candidates"]["records"], len(self.rows("native_candidates")))
        self.assertFalse(result["semantic_correctness_verified"])
        self.assertFalse(result["digitally_signed"])
        self.assertFalse(result["original_source_payloads_reopened"])
        self.assertNotEqual(result["policy"]["sha256"], result["run_policy_copy"]["sha256"])

    def test_quality_flags_overlap_without_double_counting_review_rows(self):
        result = self.check()
        quality = result["quality_review"]
        self.assertEqual(quality["quality_review_records"], 2)
        self.assertEqual(quality["control_character_records"], 1)
        self.assertEqual(quality["quality_flag_occurrences"], 3)
        self.assertEqual(quality["records_with_multiple_flags"], 1)

    def test_arbitrary_mock_word_is_legitimate_content(self):
        self.assertTrue(any("mock" in str(row) for row in self.rows("merged")))
        self.check()

    def test_original_payloads_are_not_reopened(self):
        for source in json.loads(self.policy_path.read_text())["sources"]:
            path = Path(source["path"])
            path.rename(path.with_suffix(".preserved"))
        self.check()

    def test_missing_receipt_rejected_with_report(self):
        (self.run / "receipt.json").unlink()
        self.check(1, "FileNotFoundError")

    def test_missing_counts_are_not_assumed_zero(self):
        receipt = self.receipt(); del receipt["input_counts"]; self.save_receipt(receipt)
        self.check(1, "Missing counter object")

    def test_zero_collected_count_rejected(self):
        receipt = self.receipt(); receipt["collected_count"] = 0; self.save_receipt(receipt)
        self.check(1, "collected_count")

    def test_boolean_counts_rejected(self):
        receipt = self.receipt(); receipt["files"][0]["counts"]["records"] = True; self.save_receipt(receipt)
        self.check(1, "Invalid integer")

    def test_incomplete_progress_rejected(self):
        path = self.run / "progress.json"
        progress = json.loads(path.read_text()); progress["files_completed"] -= 1; write_json(path, progress)
        self.check(1, "completed-file progress")

    def test_missing_expected_source_rejected(self):
        receipt = self.receipt(); receipt["files"].pop(); self.save_receipt(receipt)
        self.check(1, "per-file scan receipts")

    def test_failed_file_status_rejected(self):
        receipt = self.receipt(); receipt["files"][0]["status"] = "failed_incomplete_scan"; self.save_receipt(receipt)
        self.check(1, "not fully scanned")

    def test_actual_artifact_hash_checked(self):
        path = self.run / "train.jsonl"
        path.write_bytes(path.read_bytes().replace(b"\n", b" \n", 1))
        receipt = self.receipt(); receipt["outputs"][path.name]["bytes"] = path.stat().st_size
        self.save_receipt(receipt)
        self.check(1, "Artifact hash mismatch")

    def test_policy_copy_mismatch_rejected(self):
        path = self.run / "policy.json"
        policy = json.loads(path.read_text()); policy["sources"][0]["training_allowed"] = False
        write_json(path, policy)
        self.check(1, "policy JSON differs")

    def test_fixture_provenance_rejected(self):
        rows = self.rows("merged"); rows[0]["_meta"]["synthetic"] = "test_only"
        self.replace_rows("merged", rows)
        result = self.check(1, "test-fixture provenance")
        self.assertEqual(result["fixture_records"], 1)

    def test_pytest_curator_command_rejected(self):
        receipt = self.receipt(); receipt["command"] = [sys.executable, "-m", "pytest", "-q"]
        self.save_receipt(receipt); self.check(1, "actual curator command")

    def test_fake_native_curator_command_rejected(self):
        receipt = self.receipt(); receipt["command"][1] = str(self.runtime / "fake_native.py")
        self.save_receipt(receipt); self.check(1, "fixture or a different")

    def test_source_gate_hash_tamper_rejected(self):
        path = self.runtime / "quality.py"
        path.write_bytes(path.read_bytes() + b"\n# altered after gate\n")
        self.check(1, "differs from tested snapshot")

    def test_source_gate_junit_failure_rejected(self):
        path = self.gate_dir / "pytest.xml"
        path.write_text(path.read_text().replace('failures="0"', 'failures="1"'))
        self.check(1, "XML totals differ")

    def test_quality_review_tally_mismatch_rejected(self):
        receipt = self.receipt(); receipt["files"][0]["counts"]["quality_review"] += 1
        self.reconcile_header_fixtures(receipt)
        self.check(1, "quality_review")

    def test_control_flag_tally_mismatch_rejected(self):
        receipt = self.receipt(); receipt["files"][0]["counts"]["control_character"] += 3
        self.reconcile_header_fixtures(receipt)
        self.check(1, "control_character")

    def test_duplicate_quarantine_row_rejected(self):
        rows = self.rows("quarantine_index"); rows.append(rows[0])
        self.replace_rows("quarantine_index", rows)
        self.check(1, "UNIQUE")

    def test_missing_split_member_rejected(self):
        rows = self.rows("train"); self.assertTrue(rows)
        self.replace_rows("train", rows[1:])
        self.check(1, "missing from the train/validation/test union")

    def test_native_not_accepted_subset_rejected(self):
        rows = self.rows("native_candidates"); rows[0]["answer"] += " زيادة"
        self.replace_rows("native_candidates", rows)
        self.check(1, "exact subset")

    def test_accepted_control_character_rejected(self):
        rows = self.rows("merged")
        row = next(row for row in rows if "messages" in row)
        row["messages"][0]["content"] += "\b"
        self.replace_rows("merged", rows)
        self.check(1, "quality-review condition")

    def test_group_leakage_rejected_even_with_consistent_file_hashes(self):
        rows = self.rows("merged")
        counts = Counter(row["_meta"]["group"] for row in rows)
        chosen = next(row for row in rows if counts[row["_meta"]["group"]] > 1)
        original = chosen["_meta"]["partition"]
        chosen["_meta"]["partition"] = "train" if original != "train" else "test"
        target_id = chosen["_meta"]["id"]
        self.replace_rows("merged", rows)
        for split in ("train", "validation", "test"):
            self.replace_rows(split, [row for row in rows if row["_meta"]["partition"] == split])
        native = self.rows("native_candidates")
        for row in native:
            if row["_meta"]["id"] == target_id:
                row["_meta"] = dict(chosen["_meta"])
        self.replace_rows("native_candidates", native)
        self.check(1, "group crosses dataset splits")

    def test_parser_requires_real_contract_inputs(self):
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            parser().parse_args([])

    def test_hash_shape_rejects_invented_signature(self):
        with self.assertRaises(ValueError):
            sha_value("digitally-signed", "fixture")

    def test_declared_simulated_source_gate_log_rejected(self):
        (self.gate_dir / "pytest.log").write_text(
            "SIMULATED TEST CONTRACT, NOT A REAL GATE\n60 passed\n", encoding="utf-8")
        result = self.check(1, "Declared simulated or test-only evidence")
        self.assertEqual(result["fixture_records"], 1)

    def test_declared_fixture_source_gate_receipt_rejected(self):
        path = self.gate_dir / "receipt.json"
        receipt = json.loads(path.read_text()); receipt["test_only"] = True
        write_json(path, receipt)
        self.check(1, "Structured test-fixture provenance")

    def test_declared_simulated_curator_receipt_rejected(self):
        receipt = self.receipt(); receipt["note"] = "TEST-ONLY EVIDENCE"
        self.save_receipt(receipt)
        self.check(1, "Declared simulated or test-only evidence")


if __name__ == "__main__":
    unittest.main()
