"""Synthetic file-race regressions, never training or model-quality evidence."""
import hashlib
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import evidence_snapshot
from evidence_snapshot import Snapshot


class SnapshotTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "evidence.json"
        self.path.write_bytes(b'{"status":"verified"}')

    def test_buffered_bytes_and_identity_describe_the_same_read(self):
        snapshot = Snapshot.capture(self.path, keep_bytes=True)
        self.assertEqual(snapshot.data, self.path.read_bytes())
        self.assertEqual(snapshot.identity, {
            "path": str(self.path.resolve()), "bytes": len(snapshot.data),
            "sha256": hashlib.sha256(snapshot.data).hexdigest()})
        self.assertIsNone(snapshot.require_unchanged())

    def test_streamed_snapshot_does_not_retain_payload(self):
        self.path.write_bytes(b"payload" * (1024 * 1024))
        snapshot = Snapshot.capture(self.path)
        self.assertIsNone(snapshot.data)
        self.assertEqual(snapshot.identity["bytes"], 7 * 1024 * 1024)
        self.assertEqual(snapshot.identity["sha256"], hashlib.sha256(self.path.read_bytes()).hexdigest())

    def test_size_limit_rejects_oversized_metadata(self):
        with self.assertRaisesRegex(ValueError, "Oversized"):
            Snapshot.capture(self.path, keep_bytes=True, max_bytes=3)

    def test_invalid_size_limits_fail(self):
        for limit in (-1, False, 1.5, "4"):
            with self.subTest(limit=limit), self.assertRaises(ValueError):
                Snapshot.capture(self.path, max_bytes=limit)

    def test_same_size_mutation_with_restored_timestamp_is_rejected(self):
        snapshot = Snapshot.capture(self.path)
        before = self.path.stat()
        self.path.write_bytes(b'{"status":"rejected"}')
        os.utime(self.path, ns=(before.st_atime_ns, before.st_mtime_ns))
        with self.assertRaisesRegex(ValueError, "changed"):
            snapshot.require_unchanged()

    def test_content_is_rehashed_even_if_stat_identity_is_unchanged(self):
        # Conceal every stat field to isolate content checking from metadata.
        with patch.object(evidence_snapshot, "_fingerprint", return_value=("fixed",)):
            snapshot = Snapshot.capture(self.path)
            self.path.write_bytes(b'{"status":"rejected"}')
            with self.assertRaisesRegex(ValueError, "changed"):
                snapshot.require_unchanged()

    def test_file_replacement_with_identical_content_is_detected(self):
        snapshot = Snapshot.capture(self.path)
        before = self.path.stat()
        replacement = self.path.with_suffix(".new")
        replacement.write_bytes(self.path.read_bytes())
        os.utime(replacement, ns=(before.st_atime_ns, before.st_mtime_ns))
        os.replace(replacement, self.path)
        with self.assertRaisesRegex(ValueError, "changed"):
            snapshot.require_unchanged()

    def test_removal_during_validation_is_rejected(self):
        snapshot = Snapshot.capture(self.path)
        self.path.unlink()
        with self.assertRaisesRegex(ValueError, "changed"):
            snapshot.require_unchanged()

    def test_mutation_during_read_is_rejected(self):
        original_fstat = os.fstat
        calls = 0

        def mutate_after_read(descriptor):
            nonlocal calls
            calls += 1
            if calls == 2:
                self.path.write_bytes(b'{"status":"rejected"}')
            return original_fstat(descriptor)

        with patch.object(evidence_snapshot.os, "fstat", side_effect=mutate_after_read):
            with self.assertRaisesRegex(ValueError, "changed"):
                # The original bytes have already been read at this point.
                # Windows may expose unchanged timestamps for this equal-size
                # write; consumers must perform the final content recheck.
                Snapshot.capture(self.path, keep_bytes=True).require_unchanged()

    def test_size_change_during_read_is_rejected_by_capture(self):
        original_fstat = os.fstat
        calls = 0

        def grow_after_read(descriptor):
            nonlocal calls
            calls += 1
            if calls == 2:
                self.path.write_bytes(b'{"status":"rejected"} ')
            return original_fstat(descriptor)

        with patch.object(evidence_snapshot.os, "fstat", side_effect=grow_after_read):
            with self.assertRaisesRegex(ValueError, "changed"):
                Snapshot.capture(self.path, keep_bytes=True)

    def test_identity_cannot_be_rebound_by_mutating_returned_dictionary(self):
        snapshot = Snapshot.capture(self.path)
        identity = snapshot.identity
        identity["sha256"] = "0" * 64
        self.assertNotEqual(snapshot.identity, identity)

    def test_directory_is_not_file_evidence(self):
        with self.assertRaisesRegex(ValueError, "regular file"):
            Snapshot.capture(self.path.parent)

    def test_fd_and_path_ctime_can_differ_when_each_is_stable(self):
        # Windows Python 3.12 may report different ctime values through these
        # APIs for an unchanged copied file. Compare each API with itself.
        original_fstat = os.fstat

        def different_stable_ctime(descriptor):
            actual = original_fstat(descriptor)
            values = {name: getattr(actual, name) for name in (
                "st_dev", "st_ino", "st_mode", "st_size", "st_mtime_ns", "st_ctime_ns")}
            values["st_ctime_ns"] -= 1000000000
            return SimpleNamespace(**values)

        with patch.object(evidence_snapshot.os, "fstat", side_effect=different_stable_ctime):
            snapshot = Snapshot.capture(self.path, keep_bytes=True)
            self.assertEqual(snapshot.data, self.path.read_bytes())
            self.assertIsNone(snapshot.require_unchanged())

    def test_fd_ctime_change_is_still_rejected(self):
        original_fstat = os.fstat
        calls = 0

        def changing_fd_ctime(descriptor):
            nonlocal calls
            actual = original_fstat(descriptor)
            calls += 1
            values = {name: getattr(actual, name) for name in (
                "st_dev", "st_ino", "st_mode", "st_size", "st_mtime_ns", "st_ctime_ns")}
            values["st_ctime_ns"] -= calls * 1000000000
            return SimpleNamespace(**values)

        with patch.object(evidence_snapshot.os, "fstat", side_effect=changing_fd_ctime):
            with self.assertRaisesRegex(ValueError, "changed"):
                Snapshot.capture(self.path, keep_bytes=True)


if __name__ == "__main__":
    unittest.main()
