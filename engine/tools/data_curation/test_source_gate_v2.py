"""Producer/plugin unit tests; mocked child outcomes are never training evidence."""
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

import source_gate_inventory as inventory
import source_gate_v2 as producer


class InventoryPluginTests(unittest.TestCase):
    def test_collected_ids_are_sorted_and_attached_to_junit_properties(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "inventory.json"
            items = [SimpleNamespace(nodeid=value, user_properties=[]) for value in ("b", "a")]
            session = SimpleNamespace(items=items, config=SimpleNamespace(getoption=lambda name: str(path)))
            inventory.pytest_collection_finish(session)
            self.assertEqual(json.loads(path.read_text())["nodeids"], ["a", "b"])
            self.assertEqual(items[0].user_properties, [("niyah_nodeid", "b")])
            self.assertEqual(list(Path(temp).iterdir()), [path])

    def test_empty_and_duplicate_collections_do_not_publish(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "inventory.json"
            for ids in ([], ["same", "same"]):
                with self.subTest(ids=ids):
                    session = SimpleNamespace(
                        items=[SimpleNamespace(nodeid=value, user_properties=[]) for value in ids],
                        config=SimpleNamespace(getoption=lambda name: str(path)))
                    with self.assertRaises(ValueError):
                        inventory.pytest_collection_finish(session)
                    self.assertFalse(path.exists())

    def test_plugin_registers_explicit_inventory_option(self):
        parser = mock.Mock()
        inventory.pytest_addoption(parser)
        parser.addoption.assert_called_once_with("--source-gate-inventory", action="store", default=None)

    def test_reserved_property_cannot_be_preseeded(self):
        item = SimpleNamespace(nodeid="one", user_properties=[("niyah_nodeid", "different")])
        session = SimpleNamespace(items=[item], config=SimpleNamespace(getoption=lambda name: "unused"))
        with self.assertRaisesRegex(ValueError, "already exists"):
            inventory.pytest_collection_finish(session)


class SourceGateProducerTests(unittest.TestCase):
    def test_another_checkout_is_rejected_before_any_child_or_output(self):
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "identical-copy"
            source.mkdir()
            shutil.copyfile(producer.__file__, source / "source_gate_v2.py")
            output = Path(temp) / "gate"
            with mock.patch.object(producer.subprocess, "Popen") as spawn:
                with self.assertRaisesRegex(ValueError, "outside the audited source directory"):
                    producer.run_gate(source, output)
            spawn.assert_not_called()
            self.assertFalse(output.exists())

    def test_imported_helpers_and_plugin_cannot_come_from_another_checkout(self):
        with tempfile.TemporaryDirectory() as temp:
            source = Path(producer.__file__).resolve().parent
            for module in (producer.evidence_snapshot, producer.receipt_contract,
                           producer.source_gate_inventory):
                with self.subTest(module=module.__name__):
                    other = Path(temp) / Path(module.__file__).name
                    shutil.copyfile(module.__file__, other)
                    output = Path(temp) / ("gate-" + module.__name__)
                    with mock.patch.object(module, "__file__", str(other)), \
                            mock.patch.object(producer.subprocess, "Popen") as spawn:
                        with self.assertRaisesRegex(ValueError, "outside the audited source directory"):
                            producer.run_gate(source, output)
                    spawn.assert_not_called()
                    self.assertFalse(output.exists())

    def test_atomic_json_failure_does_not_replace_existing_receipt(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "receipt.json"
            path.write_text("original", encoding="utf-8")
            with mock.patch.object(producer.os, "replace", side_effect=OSError("publication failure")):
                with self.assertRaises(OSError):
                    producer.atomic_json(path, {"status": "passed"})
            self.assertEqual(path.read_text(), "original")
            self.assertEqual(list(Path(temp).iterdir()), [path])

    def test_interrupt_records_integer_exit_and_closes_owned_child(self):
        self.exercise_failure(KeyboardInterrupt(), 130, raised=KeyboardInterrupt)

    def test_timeout_records_integer_exit_and_closes_owned_child(self):
        self.exercise_failure(subprocess.TimeoutExpired(["pytest"], 1), 124)

    def test_pytest_no_tests_exit_five_never_passes(self):
        with tempfile.TemporaryDirectory() as temp:
            child = mock.Mock()
            child.wait.return_value = 5
            child.poll.return_value = 5
            with mock.patch.object(producer, "source_snapshots", return_value={}), \
                    mock.patch.object(producer.subprocess, "Popen", return_value=child):
                result = producer.run_gate(Path(producer.__file__).parent, Path(temp) / "gate", timeout=1)
            self.assertEqual(result["exit_code"], 5)
            self.assertEqual(result["collected_count"], 0)
            self.assertEqual(result["status"], "failed")

    def test_system_exit_zero_during_gate_cannot_report_success(self):
        with tempfile.TemporaryDirectory() as temp:
            child = mock.Mock()
            child.wait.side_effect = [SystemExit(0), 0]
            child.poll.return_value = None
            output = Path(temp) / "gate"
            with mock.patch.object(producer, "source_snapshots", return_value={}), \
                    mock.patch.object(producer.subprocess, "Popen", return_value=child):
                with self.assertRaises(SystemExit) as raised:
                    producer.run_gate(Path(producer.__file__).parent, output, timeout=1)
            self.assertEqual(raised.exception.code, 1)
            self.assertEqual(json.loads((output / "receipt.json").read_text())["exit_code"], 1)

    def exercise_failure(self, failure, expected, raised=None):
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / "gate"
            child = mock.Mock()
            child.wait.side_effect = [failure, 0]
            child.poll.return_value = None
            with mock.patch.object(producer, "source_snapshots", return_value={}), \
                    mock.patch.object(producer.subprocess, "Popen", return_value=child):
                if raised:
                    with self.assertRaises(raised):
                        producer.run_gate(Path(producer.__file__).parent, output, timeout=1)
                else:
                    result = producer.run_gate(Path(producer.__file__).parent, output, timeout=1)
                    self.assertEqual(result["exit_code"], expected)
            receipt = json.loads((output / "receipt.json").read_text())
            self.assertIs(type(receipt["exit_code"]), int)
            self.assertEqual(receipt["exit_code"], expected)
            self.assertEqual(receipt["status"], "failed")
            child.kill.assert_called_once()
            self.assertEqual(child.wait.call_count, 2)

    def test_cli_requires_source_and_output(self):
        with redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as raised:
            producer.main(["--help"])
        self.assertEqual(raised.exception.code, 0)


if __name__ == "__main__":
    unittest.main()
