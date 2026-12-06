"""Metadata-race integration tests use disposable declared curation fixtures."""
import os
from unittest import mock

import validate_receipt as verifier
from test_validate_receipt import ReceiptFixture


class MetadataSnapshotTests(ReceiptFixture):
    def reject_metadata_change(self, index, path, old, new):
        original_bytes = path.read_bytes()
        changed = original_bytes.replace(old, new, 1)
        self.assertNotEqual(changed, original_bytes)
        self.assertEqual(len(changed), len(original_bytes))
        before = path.stat()
        original_parser = verifier.strict_json
        parsed_count = 0

        def replace_after_parse(raw):
            nonlocal parsed_count
            result = original_parser(raw)
            if parsed_count == index:
                path.write_bytes(changed)
                os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
            parsed_count += 1
            return result

        try:
            with mock.patch.object(verifier, "strict_json", side_effect=replace_after_parse):
                result = self.check(expected=1, contains="changed")
            self.assertEqual(parsed_count, 4)
            self.assertFalse(result["status"] == "verified")
        finally:
            path.write_bytes(original_bytes)

    def test_curator_receipt_change_after_parse_rejects(self):
        self.reject_metadata_change(0, self.run / "receipt.json", b'"exit_code": 0', b'"exit_code": 1')

    def test_pinned_policy_change_after_parse_rejects(self):
        self.reject_metadata_change(1, self.policy_path, b'"version": 1', b'"version": 2')

    def test_run_policy_change_after_parse_rejects(self):
        self.reject_metadata_change(2, self.run / "policy.json", b'"version": 1', b'"version": 2')

    def test_progress_change_after_parse_rejects(self):
        self.reject_metadata_change(3, self.run / "progress.json", b'"files_total": 3', b'"files_total": 4')

    def test_report_binds_actual_shared_snapshot_implementation(self):
        result = self.check()
        names = {os.path.basename(item["path"]) for item in result["verifier_sources"]}
        self.assertIn("evidence_snapshot.py", names)


if __name__ == "__main__":
    import unittest
    unittest.main()
