"""Synthetic race/schema fixtures; these files never attest a real source gate."""
import json
import os
from pathlib import Path
import shutil
import sys
from unittest import mock
import xml.etree.ElementTree as ET

import receipt_contract as contract
import test_validate_receipt as fixtures
from streams import sha256_file


class SourceGateRaceTests(fixtures.ReceiptFixture):
    def gate(self):
        return contract.source_gate(self.gate_dir / "receipt.json", self.runtime,
                                    self.receipt())

    def replace_after_validation(self, path, old, new):
        real_parse = contract.parse_utc
        replaced = False

        def parse(value, label):
            nonlocal replaced
            if not replaced:
                before = path.stat()
                raw = path.read_bytes()
                self.assertIn(old, raw)
                replacement = raw.replace(old, new, 1)
                self.assertEqual(len(raw), len(replacement))
                path.write_bytes(replacement)
                os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
                replaced = True
            return real_parse(value, label)

        with mock.patch.object(contract, "parse_utc", side_effect=parse):
            with self.assertRaisesRegex(ValueError, "changed"):
                self.gate()
        self.assertTrue(replaced)

    def test_junit_changed_after_validation_is_rejected(self):
        self.replace_after_validation(self.gate_dir / "pytest.xml",
                                      b'failures="0"', b'failures="1"')

    def test_log_changed_after_validation_is_rejected(self):
        self.replace_after_validation(self.gate_dir / "pytest.log",
                                      b"60 passed", b"60 failed")

    def test_receipt_changed_after_validation_is_rejected(self):
        self.replace_after_validation(self.gate_dir / "receipt.json",
                                      b'"exit_code": 0', b'"exit_code": 1')

    def test_source_changed_after_validation_is_rejected(self):
        self.replace_after_validation(self.runtime / "quality.py",
                                      b"import json", b"import math")

    def test_legacy_contract_retains_exact_sixty_count(self):
        self.assertEqual(self.gate()["tests"], 60)
        receipt = json.loads((self.gate_dir / "receipt.json").read_text())
        receipt["collected_count"] = 61
        fixtures.write_json(self.gate_dir / "receipt.json", receipt)
        with self.assertRaisesRegex(ValueError, "60-test"):
            self.gate()


class SourceGateV2Tests(fixtures.ReceiptFixture):
    """Explicitly simulated v2 contracts, never actual execution receipts."""

    def setUp(self):
        super().setUp()
        for path in Path(__file__).parent.glob("*.py"):
            shutil.copyfile(path, self.runtime / path.name)
        self.nodeids = ["test_curate.py::simulated_%d" % i for i in range(7)]
        fixtures.write_json(self.gate_dir / "test_inventory.json", {
            "schema": 1, "collector": "pytest_collection_finish", "nodeids": self.nodeids})
        suites = ET.Element("testsuites")
        suite = ET.SubElement(suites, "testsuite", tests="7", errors="0", failures="0", skipped="0")
        for nodeid in self.nodeids:
            case = ET.SubElement(suite, "testcase", name=nodeid)
            properties = ET.SubElement(case, "properties")
            ET.SubElement(properties, "property", name="niyah_nodeid", value=nodeid)
        ET.ElementTree(suites).write(self.gate_dir / "pytest.xml", encoding="utf-8")
        (self.gate_dir / "pytest.log").write_text("7 passed in 0.02s\n", encoding="utf-8")
        source_files = {p.name: sha256_file(p) for p in self.runtime.glob("*.py")}
        self.record = {
            "schema": 2, "contract": "niyah-curator-source-gate-v2",
            "command": [sys.executable, "-m", "pytest", "-q", "-p", "source_gate_inventory",
                        str(self.runtime), "--junitxml", str(self.gate_dir / "pytest.xml"),
                        "--source-gate-inventory", str(self.gate_dir / "test_inventory.json")],
            "exit_code": 0, "collected_count": 7,
            "subtest_counts": {"passed": 0, "failed": 0, "skipped": 0},
            "counts": {"tests": 7, "errors": 0, "failures": 0, "skipped": 0},
            "log_file": str(self.gate_dir / "pytest.log"),
            "source_files": source_files, "source_files_after": dict(source_files),
            "test_inventory": contract.file_identity(self.gate_dir / "test_inventory.json"),
            "junit": contract.file_identity(self.gate_dir / "pytest.xml"),
            "log": contract.file_identity(self.gate_dir / "pytest.log"),
            "created_utc": "2020-01-01T00:00:00+00:00"}
        self.save_gate()

    def save_gate(self):
        fixtures.write_json(self.gate_dir / "receipt.json", self.record)

    def rebind_fixture_outputs(self):
        """Change synthetic bindings only to reach deeper negative contracts."""
        self.record["junit"] = contract.file_identity(self.gate_dir / "pytest.xml")
        self.record["log"] = contract.file_identity(self.gate_dir / "pytest.log")
        self.save_gate()

    def gate(self):
        return contract.source_gate(self.gate_dir / "receipt.json", self.runtime, self.receipt())

    def test_v2_uses_actual_bound_inventory_count(self):
        result = self.gate()
        self.assertEqual(result["tests"], 7)
        self.assertEqual(result["inventory"], self.record["test_inventory"])
        self.assertEqual({Path(row["path"]).name for row in result["sources"]},
                         set(self.record["source_files"]))

    def test_unversioned_arbitrary_count_is_not_legacy_gate(self):
        del self.record["schema"]
        self.save_gate()
        with self.assertRaisesRegex(ValueError, "60-test"):
            self.gate()

    def test_unknown_and_boolean_schema_rejected(self):
        for version in (True, 0, 3, "2"):
            with self.subTest(version=version):
                self.record["schema"] = version
                self.save_gate()
                with self.assertRaisesRegex(ValueError, "Unsupported source gate schema"):
                    self.gate()

    def test_boolean_and_zero_count_rejected(self):
        for count in (True, 0):
            with self.subTest(count=count):
                self.record["collected_count"] = count
                self.save_gate()
                with self.assertRaisesRegex(ValueError, "Invalid integer"):
                    self.gate()

    def test_inventory_duplicate_and_count_disagreement_rejected(self):
        path = self.gate_dir / "test_inventory.json"
        for nodeids in (self.nodeids + self.nodeids[:1], self.nodeids[:-1]):
            with self.subTest(nodeids=nodeids):
                fixtures.write_json(path, {"schema": 1, "collector": "pytest_collection_finish",
                                           "nodeids": nodeids})
                self.record["test_inventory"] = contract.file_identity(path)
                self.save_gate()
                with self.assertRaisesRegex(ValueError, "inventory is empty, duplicated"):
                    self.gate()

    def test_same_count_different_case_rejected(self):
        path = self.gate_dir / "pytest.xml"
        path.write_bytes(path.read_bytes().replace(b"simulated_6", b"simulated_9"))
        self.rebind_fixture_outputs()
        with self.assertRaisesRegex(ValueError, "JUnit inventory differs"):
            self.gate()

    def test_still_passing_junit_changed_after_publication_is_rejected(self):
        path = self.gate_dir / "pytest.xml"
        path.write_bytes(path.read_bytes() + b"\n")
        with self.assertRaisesRegex(ValueError, "JUnit binding differs"):
            self.gate()

    def test_still_passing_log_changed_after_publication_is_rejected(self):
        path = self.gate_dir / "pytest.log"
        path.write_bytes(path.read_bytes().replace(b"0.02s", b"0.03s"))
        with self.assertRaisesRegex(ValueError, "log binding differs"):
            self.gate()

    def test_inventory_hash_binding_is_required(self):
        self.record["test_inventory"]["sha256"] = "0" * 64
        self.save_gate()
        with self.assertRaisesRegex(ValueError, "inventory binding differs"):
            self.gate()

    def test_after_source_manifest_must_match_before(self):
        self.record["source_files_after"]["curate.py"] = "0" * 64
        self.save_gate()
        with self.assertRaisesRegex(ValueError, "Source files changed"):
            self.gate()

    def test_inventory_changed_after_validation_is_rejected(self):
        SourceGateRaceTests.replace_after_validation(
            self, self.gate_dir / "test_inventory.json", b"simulated_6", b"simulated_9")

    def test_successful_subtests_are_separate_from_collected_items(self):
        path = self.gate_dir / "pytest.xml"
        path.write_bytes(path.read_bytes().replace(b'tests="7"', b'tests="11"'))
        (self.gate_dir / "pytest.log").write_text("7 passed, 4 subtests passed in 0.02s\n")
        self.record["counts"]["tests"] = 11
        self.record["subtest_counts"]["passed"] = 4
        self.rebind_fixture_outputs()
        result = self.gate()
        self.assertEqual(result["tests"], 7)
        self.assertEqual(result["subtest_counts"]["passed"], 4)

    def test_subtest_summary_must_match_junit_and_receipt(self):
        (self.gate_dir / "pytest.log").write_text("7 passed, 4 subtests passed in 0.02s\n")
        self.rebind_fixture_outputs()
        with self.assertRaisesRegex(ValueError, "primary/subtest counts differ"):
            self.gate()

    def test_failed_subtests_or_hidden_outcomes_never_pass(self):
        for summary in ("7 passed, 1 subtests failed", "7 passed, 1 skipped",
                        "7 passed, 0 passed", "7 passed, 1 deselected"):
            with self.subTest(summary=summary):
                (self.gate_dir / "pytest.log").write_text(summary + " in 0.02s\n")
                self.rebind_fixture_outputs()
                with self.assertRaises(ValueError):
                    self.gate()
