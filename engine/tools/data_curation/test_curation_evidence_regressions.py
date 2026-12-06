"""Synthetic local regressions; no native process, training, or real dataset use."""
import contextlib
import hashlib
import io
import json
import math
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import curate
import quality
from receipt_contract import ArtifactReader, OUTPUTS
import train_curated as training


def binding(path):
    raw = path.read_bytes()
    return {"path": str(path.resolve()), "bytes": len(raw),
            "sha256": hashlib.sha256(raw).hexdigest()}


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def replace_preserving_mtime(path, raw):
    before = path.stat()
    path.write_bytes(raw)
    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))


def replace_after_binding(target, replacement):
    """Exercise the same hash/consume boundary on legacy and snapshot readers."""
    name = "bound_snapshot" if hasattr(training, "bound_snapshot") else "bound_identity"
    original = getattr(training, name)
    swaps = []

    def replace(value, *args, **kwargs):
        captured = original(value, *args, **kwargs)
        if Path(value["path"]).resolve() == target.resolve() and not swaps:
            replace_preserving_mtime(target, replacement)
            swaps.append(True)
        return captured

    return patch.object(training, name, side_effect=replace), swaps


def export_fixture(root):
    """Format-only evidence, not a native shard or an execution attestation."""
    candidates = root / "native_candidates.jsonl"
    candidates.write_text('{"synthetic_format_fixture":true}\n' * 10, encoding="utf-8")
    curator = root / "receipt.json"
    write_json(curator, {"exit_code": 0, "fatal_errors": [], "collected_count": 10,
                        "output_counts": {"native_candidates": 10}})
    gate = root / "verification.json"
    write_json(gate, {"schema": 1, "status": "verified", "exit_code": 0,
                     "fixture_records": 0, "collected_count": 10,
                     "curator_receipt": binding(curator),
                     "artifacts": {"native_candidates": {**binding(candidates), "records": 10}}})
    token = root / "tokenizer.bin"
    token.write_bytes(b"synthetic format fixture; not a tokenizer")
    outputs, commands = {}, []
    for name, count in (("train", 8), ("validation", 1), ("test", 1)):
        shard = root / (name + ".srd")
        shard.write_bytes(b"synthetic format fixture; not a native shard")
        stdout, stderr = root / (name + ".stdout"), root / (name + ".stderr")
        stdout.write_text(f"NIYAH_SHARD=PASS vocab=4000 tokens={count * 13} samples={count}\n"
                          "NIYAH_SHARD_SUPERVISED=PASS delimiters=1\n", encoding="utf-8")
        stderr.write_bytes(b"")
        outputs[shard.name] = binding(shard)
        commands.append({"command": ["test-fixture", "shard", "--shard-out", str(shard)],
                         "exit_code": 0, "collected_count": count,
                         "count_kind": "verified_native_output",
                         "log_file": str(stdout), "stderr_file": str(stderr),
                         "stdout_identity": binding(stdout), "stderr_identity": binding(stderr),
                         "metrics": {"vocab": 4000, "tokens": count * 13, "samples": count}})
    report = {"schema": 1, "exit_code": 0, "collected_count": 10,
              "curation_verification": binding(gate), "curator_receipt": binding(curator),
              "native_candidates": binding(candidates), "tokenizer_file": binding(token),
              "inputs": [binding(token)], "source_files": [binding(Path(training.__file__))],
              "outputs": outputs, "commands": commands,
              "selection": {"text_truncated": False, "effective_batch": 8,
                            "pool_counts": {"train": 8},
                            "evaluation_counts": {"validation": 1, "test": 1},
                            "fullpass_updates": 1, "generation_file": None}}
    path = root / "export.json"
    write_json(path, report)
    return path, report


class EvidenceRegressions(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="niyah-contract-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def artifact_reader(self, manifest=True):
        path = self.root / ("merged.jsonl" if manifest else "audit.log")
        path.write_bytes(b'{"value":1}\n')
        empty = {"bytes": 0, "sha256": hashlib.sha256(b"").hexdigest()}
        values = {name + ".jsonl": dict(empty) for name in OUTPUTS}
        values["merged.jsonl"] = {k: v for k, v in binding(path).items() if k != "path"}
        reader = ArtifactReader(self.root, values)
        self.assertEqual(list(reader.rows("merged" if manifest else "audit.log", manifest)),
                         [{"value": 1}])
        return path, reader

    def test_final_artifact_hash_rejects_same_size_and_restored_mtime(self):
        for manifest in (True, False):
            with self.subTest(manifest=manifest):
                path, reader = self.artifact_reader(manifest)
                replace_preserving_mtime(path, b'{"value":2}\n')
                with self.assertRaisesRegex(ValueError, "changed"):
                    reader.unchanged()

    def test_unchanged_artifact_retains_parsed_identity(self):
        path, reader = self.artifact_reader()
        reader.unchanged()
        self.assertEqual(reader.artifacts["merged"]["sha256"], binding(path)["sha256"])

    def test_unchanged_export_fixture_passes_format_contract(self):
        path, report = export_fixture(self.root)
        self.assertEqual(training.verify_export(path), report)

    def test_failed_stdout_is_rejected_before_any_replacement(self):
        path, report = export_fixture(self.root)
        stdout = Path(report["commands"][0]["log_file"])
        stdout.write_bytes(stdout.read_bytes().replace(b"=PASS", b"=FAIL"))
        report["commands"][0]["stdout_identity"] = binding(stdout)
        write_json(path, report)
        with self.assertRaises(ValueError):
            training.verify_export(path)

    def test_stdout_hash_and_parse_must_use_the_same_read(self):
        path, report = export_fixture(self.root)
        stdout = Path(report["commands"][0]["log_file"])
        good = stdout.read_bytes()
        stdout.write_bytes(good.replace(b"=PASS", b"=FAIL"))
        report["commands"][0]["stdout_identity"] = binding(stdout)
        write_json(path, report)
        boundary, swaps = replace_after_binding(stdout, good)
        with boundary:
            with self.assertRaises(ValueError):
                training.verify_export(path)
        self.assertEqual(swaps, [True])

    def test_stdout_replaced_after_parse_is_rejected_at_final_check(self):
        path, report = export_fixture(self.root)
        stdout = Path(report["commands"][0]["log_file"])
        original = training.shard_counts

        def replace_after_parse(text, samples, tokens):
            result = original(text, samples, tokens)
            if samples == 8:
                replace_preserving_mtime(stdout, stdout.read_bytes().replace(b"=PASS", b"=FAIL"))
            return result

        with patch.object(training, "shard_counts", side_effect=replace_after_parse):
            with self.assertRaisesRegex(ValueError, "changed"):
                training.verify_export(path)

    def test_curation_gate_cannot_be_replaced_between_hash_and_validation(self):
        path, report = export_fixture(self.root)
        gate = Path(report["curation_verification"]["path"])
        good = gate.read_bytes()
        gate.write_bytes(good.replace(b'"verified"', b'"rejected"'))
        report["curation_verification"] = binding(gate)
        write_json(path, report)
        boundary, swaps = replace_after_binding(gate, good)
        with boundary:
            with self.assertRaisesRegex(ValueError, "changed"):
                training.verify_export(path)
        self.assertEqual(swaps, [True])

    def policy(self, settings):
        source = self.root / "source.jsonl"
        write_json(source, {"prompt": "كم واحد؟", "answer": "واحد"})
        config = self.root / "policy.json"
        write_json(config, {"sources": [{"path": str(source), **settings}]})
        return config

    def test_non_boolean_training_permissions_reject_before_output_creation(self):
        for index, permission in enumerate(("false", "true", 0, 1, None, [], {})):
            with self.subTest(permission=permission):
                config = self.policy({"training_allowed": permission})
                out = self.root / ("output-" + str(index))
                with contextlib.redirect_stdout(io.StringIO()):
                    with self.assertRaisesRegex(ValueError, "training_allowed"):
                        curate.audit(config, out)
                self.assertFalse(out.exists())

    def test_metadata_only_policy_cannot_grant_training(self):
        config = self.policy({"training_allowed": True, "scope": "metadata_only"})
        out = self.root / "output"
        with self.assertRaisesRegex(ValueError, "Metadata-only"):
            curate.audit(config, out)
        self.assertFalse(out.exists())

    def test_duplicate_permission_keys_reject_before_output_creation(self):
        config = self.policy({"training_allowed": False})
        config.write_text(config.read_text(encoding="utf-8").replace(
            '"training_allowed": false', '"training_allowed": false, "training_allowed": true'),
            encoding="utf-8")
        out = self.root / "output"
        with self.assertRaisesRegex(ValueError, "duplicate_json_key"):
            curate.audit(config, out)
        self.assertFalse(out.exists())

    def test_boolean_permission_preserves_accept_and_deny(self):
        for permission in (False, True):
            with self.subTest(permission=permission):
                config = self.policy({"training_allowed": permission})
                with contextlib.redirect_stdout(io.StringIO()):
                    result = curate.audit(config, self.root / str(permission))
                self.assertEqual(result["exit_code"], 0)
                self.assertEqual(result["output_counts"].get("merged", 0), int(permission))
                self.assertEqual(len((self.root / str(permission) / "merged.jsonl").read_bytes().splitlines()),
                                 int(permission))

    def test_omitted_permission_keeps_existing_default_denial(self):
        config = self.policy({})
        with contextlib.redirect_stdout(io.StringIO()):
            result = curate.audit(config, self.root / "output")
        self.assertEqual(result["output_counts"].get("merged", 0), 0)
        self.assertEqual((self.root / "output" / "merged.jsonl").read_bytes(), b"")

    def test_numeric_overflow_cannot_enter_strict_json_as_infinity(self):
        for token in ("1e999", "-1e999", "NaN", "Infinity", "-Infinity"):
            with self.subTest(token=token):
                with self.assertRaisesRegex(ValueError, "nonfinite_json_number"):
                    quality.strict_json('{"value":' + token + '}')

    def test_finite_float_values_keep_existing_representation(self):
        for token in ("1e308", "-1e308", "1.25", "1e-300"):
            with self.subTest(token=token):
                result = quality.strict_json('{"value":' + token + '}')
                self.assertTrue(math.isfinite(result["value"]))
                self.assertEqual(result, json.loads('{"value":' + token + '}'))


if __name__ == "__main__":
    unittest.main()
