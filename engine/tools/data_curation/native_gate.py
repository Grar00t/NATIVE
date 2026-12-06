"""Require an actual, hash-bound curation verification before downstream export."""
from pathlib import Path
import re

from evidence_snapshot import Snapshot
from quality import strict_json
from receipt_contract import FixtureGuard


def _bound_snapshot(value, expected_path=None, *, keep_bytes=False):
    if (not isinstance(value, dict) or not isinstance(value.get("path"), str)
            or type(value.get("bytes")) is not int or value["bytes"] < 0
            or not isinstance(value.get("sha256"), str)
            or not re.fullmatch(r"[0-9a-f]{64}", value["sha256"])):
        raise ValueError("Missing or invalid file identity in verification report")
    path = Path(value["path"]).resolve(strict=True)
    if expected_path is not None and path != Path(expected_path).resolve(strict=True):
        raise ValueError("Verification report names a different artifact")
    snapshot = Snapshot.capture(path, keep_bytes=keep_bytes)
    if (snapshot.identity["bytes"] != value["bytes"]
            or snapshot.identity["sha256"] != value["sha256"]):
        raise ValueError("Verified artifact changed")
    return snapshot


def bound_identity(value, expected_path=None):
    """Preserve the existing Path-returning API for downstream consumers."""
    return _bound_snapshot(value, expected_path).path


def bound_snapshot(value, expected_path=None, *, keep_bytes=False):
    """Return the verified read so consumers parse those exact bytes."""
    return _bound_snapshot(value, expected_path, keep_bytes=keep_bytes)


def _object(snapshot):
    value = strict_json(snapshot.data.decode("utf-8-sig"))
    if not isinstance(value, dict):
        raise ValueError("Expected JSON evidence object: " + str(snapshot.path))
    return value


def require_verified_curation(report_path, receipt_path, candidates_path):
    report_snapshot = Snapshot.capture(report_path, keep_bytes=True)
    report = _object(report_snapshot)
    guard = FixtureGuard()
    guard.inspect(report, "curation verification report")
    guard.evidence(report, "curation verification report")
    if (type(report.get("schema")) is not int or report["schema"] != 1
            or report.get("status") != "verified" or type(report.get("exit_code")) is not int
            or report["exit_code"] != 0
            or type(report.get("fixture_records")) is not int or report["fixture_records"] != 0
            or type(report.get("collected_count")) is not int or report["collected_count"] <= 0):
        raise ValueError("Curation verification is missing, rejected, incomplete, or fixture-contaminated")
    receipt_snapshot = _bound_snapshot(report.get("curator_receipt"), receipt_path, keep_bytes=True)
    artifacts = report.get("artifacts")
    if not isinstance(artifacts, dict):
        raise ValueError("Missing verification artifact object")
    artifact = artifacts.get("native_candidates")
    candidates_snapshot = _bound_snapshot(artifact, candidates_path)
    receipt = _object(receipt_snapshot)
    guard.inspect(receipt, "curator receipt")
    guard.evidence(receipt, "curator receipt")
    output_counts = receipt.get("output_counts")
    if (type(receipt.get("exit_code")) is not int or receipt["exit_code"] != 0
            or receipt.get("fatal_errors") != []
            or type(receipt.get("collected_count")) is not int
            or receipt["collected_count"] != report["collected_count"]
            or type(artifact.get("records")) is not int or artifact["records"] <= 0
            or not isinstance(output_counts, dict)
            or type(output_counts.get("native_candidates")) is not int
            or output_counts.get("native_candidates") != artifact["records"]):
        raise ValueError("Verified curation record counts do not agree")
    for snapshot in (candidates_snapshot, receipt_snapshot, report_snapshot):
        snapshot.require_unchanged()
    return report_snapshot.identity
