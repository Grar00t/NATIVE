"""Real evidence-reader checks with synthetic files and a recording controller.

These CPU unit tests do not parse native shard bytes or execute training.
"""
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

import train_curated as production


CURATOR = Path(production.__file__).resolve().parent


def json_write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def mutate_same_size(path):
    before = path.stat()
    raw = path.read_bytes()
    path.write_bytes(bytes([raw[0] ^ 32]) + raw[1:])
    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))


class LaunchBindingTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name).resolve()
        self.old_path = sys.path.copy()
        self.addCleanup(lambda: sys.path.__setitem__(slice(None), self.old_path))
        sys.path.insert(0, str(CURATOR))

    def configured(self):
        variant = "case"
        module_root = self.root / variant / "source"
        module_root.mkdir(parents=True)
        for source in CURATOR.glob("*.py"):
            if not source.name.startswith("test_"):
                shutil.copy2(source, module_root / source.name)
        source = module_root / "train_curated.py"
        spec = importlib.util.spec_from_file_location("launch_binding_" + variant, source)
        training = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(training)
        data = self.root / variant / "data"
        data.mkdir()
        identity = training.identity
        candidates = data / "native_candidates.jsonl"
        candidates.write_text("".join(json.dumps({"case_id": i}) + "\n" for i in range(10)), encoding="utf-8")
        curator = data / "receipt.json"
        json_write(curator, {"exit_code": 0, "fatal_errors": [], "collected_count": 10,
                             "output_counts": {"native_candidates": 10}})
        gate = data / "verification.json"
        json_write(gate, {"schema": 1, "status": "verified", "exit_code": 0,
                          "fixture_records": 0, "collected_count": 10,
                          "curator_receipt": identity(curator),
                          "artifacts": {"native_candidates": {**identity(candidates), "records": 10}}})
        # The fixtures exercise byte identities, never native-format acceptance.
        (data / "TEST_FIXTURE_README.txt").write_text("Synthetic binding tests; no model training.", encoding="utf-8")
        tokenizer = data / "tokenizer.bin"
        tokenizer.write_bytes(b"synthetic tokenizer bytes, not a model")
        outputs, stages = {}, []
        for name, count in (("train", 8), ("validation", 1), ("test", 1)):
            shard = data / (name + ".srd")
            shard.write_bytes(b"synthetic shard bytes, not native records")
            stdout, stderr = data / (name + ".stdout"), data / (name + ".stderr")
            stdout.write_text(f"NIYAH_SHARD=PASS vocab=4000 tokens={count * 13} samples={count}\n"
                              "NIYAH_SHARD_SUPERVISED=PASS delimiters=1\n", encoding="utf-8")
            stderr.write_text("", encoding="utf-8")
            outputs[shard.name] = identity(shard)
            stages.append({"command": ["test-fixture", "shard", "--shard-out", str(shard)],
                           "exit_code": 0, "collected_count": count, "count_kind": "verified_native_output",
                           "log_file": str(stdout), "stderr_file": str(stderr),
                           "stdout_identity": identity(stdout), "stderr_identity": identity(stderr),
                           "metrics": {"vocab": 4000, "tokens": count * 13, "samples": count}})
        report = {"schema": 1, "exit_code": 0, "collected_count": 10,
                  "curation_verification": identity(gate), "curator_receipt": identity(curator),
                  "native_candidates": identity(candidates), "tokenizer_file": identity(tokenizer),
                  "tokenizer_identity": "a" * 64,
                  "inputs": [identity(tokenizer)], "source_files": [identity(source)],
                  "outputs": outputs, "commands": stages,
                  "selection": {"text_truncated": False, "effective_batch": 8,
                                "pool_counts": {"train": 8}, "evaluation_counts": {"validation": 1, "test": 1},
                                "fullpass_updates": 1, "generation_file": None}}
        export = data / "export.json"
        json_write(export, report)
        execution = self.root / variant / "execution"
        execution.mkdir()
        for name in ("controller.py", "monitored_core.py", "monitored_eval.py", "trainer", "validator", "eval",
                     "model.ckpt", "model.cur", "model.ckpt.pending", "model.ckpt.complete"):
            (execution / name).write_text("synthetic execution binding only", encoding="utf-8")
        engine = execution / "engine.py"
        engine.write_text(
            "import json\n"
            "def write_json(path, value, replace=False):\n"
            "    assert replace is False\n"
            "    with path.open('x', encoding='utf-8') as out:\n"
            "        json.dump(value, out)\n", encoding="utf-8")
        base = ["--export-receipt", str(export), "--run-dir", str(self.root / variant / "run")]
        first = base + ["--controller", str(execution / "controller.py"), "--engine-script", str(engine),
                        "--train-binary", str(execution / "trainer"), "--validator-binary", str(execution / "validator"),
                        "--eval-binary", str(execution / "eval"), "--checkpoint-in", str(execution / "model.ckpt"),
                        "--cursor-in", str(execution / "model.cur"), "--backend", "cpu"]
        args = training.parser().parse_args(first)
        calls = []

        def controller(command):
            calls.append(command)
            json_write(args.run_dir / "config.json", {})
            return 0

        return training, args, base, data, calls, controller


    def test_changed_train_after_intent_blocks_controller_and_records_failure(self):
        training, args, _, data, calls, controller = self.configured()
        original = training.publish_intent
        export_before = args.export_receipt.read_bytes()

        def mutate(path, intent):
            original(path, intent)
            mutate_same_size(data / "train.srd")

        with patch.object(training, "publish_intent", mutate), patch.object(training, "invoke_controller", controller):
            with self.assertRaisesRegex(ValueError, "changed"):
                training.launch(args)
        self.assertEqual(calls, [])
        self.assertEqual(args.export_receipt.read_bytes(), export_before)
        receipts = list(args.run_dir.glob("launcher-*/receipt.json"))
        self.assertEqual(len(receipts), 1)
        self.assertEqual(json.loads(receipts[0].read_text())["exit_code"], 1)

    def test_other_bound_artifacts_are_rechecked_without_rebinding(self):
        for name in ("tokenizer.bin", "validation.srd", "test.srd", "train.stdout", "native_candidates.jsonl"):
            with self.subTest(artifact=name):
                training, args, _, data, calls, controller = self.configured()
                original = training.publish_intent

                def mutate(path, intent):
                    original(path, intent)
                    mutate_same_size(data / name)

                with patch.object(training, "publish_intent", mutate), patch.object(training, "invoke_controller", controller):
                    with self.assertRaisesRegex(ValueError, "changed"):
                        training.launch(args)
                self.assertEqual(calls, [])
                shutil.rmtree(self.root / "case")

    def test_receipt_rewritten_to_adopt_changed_shard_still_blocks(self):
        training, args, _, data, calls, controller = self.configured()
        original = training.publish_intent

        def mutate(path, intent):
            original(path, intent)
            mutate_same_size(data / "train.srd")
            report = json.loads(args.export_receipt.read_text())
            report["outputs"]["train.srd"] = training.identity(data / "train.srd")
            json_write(args.export_receipt, report)

        with patch.object(training, "publish_intent", mutate), patch.object(training, "invoke_controller", controller):
            with self.assertRaisesRegex(ValueError, "differs|changed"):
                training.launch(args)
        self.assertEqual(calls, [])

    def test_short_resume_rechecks_after_frozen_intent(self):
        training, args, base, data, calls, controller = self.configured()
        with patch.object(training, "invoke_controller", controller):
            self.assertEqual(training.launch(args), 0)
        saved = (args.run_dir / "curated-launch.json").read_bytes()
        original = training.frozen_intent

        def mutate(*values):
            command = original(*values)
            mutate_same_size(data / "train.srd")
            return command

        with patch.object(training, "frozen_intent", mutate), patch.object(training, "invoke_controller", controller):
            with self.assertRaisesRegex(ValueError, "changed"):
                training.launch(training.parser().parse_args(base))
        self.assertEqual(len(calls), 1)
        self.assertEqual((args.run_dir / "curated-launch.json").read_bytes(), saved)

    def test_healthy_initial_interrupted_and_short_resume_keep_frozen_command(self):
        training, args, base, _, calls, controller = self.configured()
        with patch.object(training, "invoke_controller", side_effect=KeyboardInterrupt()):
            with self.assertRaises(KeyboardInterrupt):
                training.launch(args)
        intent = (args.run_dir / "curated-launch.json").read_bytes()
        self.assertFalse((args.run_dir / "config.json").exists())
        with patch.object(training, "invoke_controller", controller), patch.object(training, "verify_export", wraps=training.verify_export) as verify:
            self.assertEqual(training.launch(training.parser().parse_args(base)), 0)
            self.assertEqual(training.launch(training.parser().parse_args(base)), 0)
            self.assertEqual(verify.call_count, 4)
        self.assertIn("--engine-script", calls[0])
        self.assertEqual(calls[1], [sys.executable, str(self.root / "case" / "execution" / "controller.py"),
                                    "--run-dir", str(args.run_dir)])
        self.assertEqual((args.run_dir / "curated-launch.json").read_bytes(), intent)
        receipts = [json.loads(path.read_text()) for path in args.run_dir.glob("launcher-*/receipt.json")]
        self.assertEqual(sorted(item["exit_code"] for item in receipts), [0, 0, 130])



if __name__ == "__main__":
    unittest.main()
