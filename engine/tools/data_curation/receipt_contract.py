"""Strict contracts for unsigned local curation evidence; no corpus execution."""
from datetime import datetime, timedelta
import hashlib
import json
import math
import ntpath
from pathlib import Path
import re
import xml.etree.ElementTree as ET

from evidence_snapshot import Snapshot
from quality import strict_json
from streams import sha256_file


OUTPUTS = {"merged", "train", "validation", "test", "reference_index",
           "native_candidates", "source_index", "quarantine_index", "near_duplicates"}
CODE_FILES = {"curate.py", "quality.py", "streams.py", "array_reader.py", "near.py",
              "test_curate.py", "test_quality.py", "test_array_reader.py",
              "test_streams_near.py"}
QUALITY_FLAGS = {"non_string_content", "empty_content", "invalid_unicode_scalar",
                 "replacement_character", "control_character", "repeated_character_run",
                 "dominant_repeated_token", "repeated_token_sequence", "possible_mojibake",
                 "row_license_requires_review", "row_license_conflicts_with_source_policy"}
BASE_COUNTS = {"records", "invalid_records", "unsupported_or_invalid", "schema_valid",
               "unique_records", "exact_duplicate_records", "quality_review",
               "protected_prompts_indexed", "protected_prompt_unavailable"}
NEAR_COUNTS = {"near_pairs", "near_prompt_pairs"}
ALLOWED_LICENSES = {"apache-2.0", "cc-by-4.0", "cc0-1.0"}


class InvalidReceipt(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise InvalidReceipt(message)


def integer(value, label, minimum=0):
    require(type(value) is int and value >= minimum, "Invalid integer: " + label)
    return value


def sha_value(value, label):
    require(isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value),
            "Invalid SHA-256 value: " + label)
    return value


def path_key(value):
    require(isinstance(value, (str, Path)), "Expected a path")
    value = str(value)
    if ntpath.isabs(value) and (":" in value or "\\" in value):
        return ntpath.normcase(ntpath.normpath(value))
    return str(Path(value).resolve())


def json_object(path):
    path = Path(path)
    require(path.stat().st_size <= 32 * 1024 * 1024, "Oversized JSON evidence: " + str(path))
    value = strict_json(path.read_text(encoding="utf-8-sig"))
    require(isinstance(value, dict), "Expected JSON object: " + str(path))
    return value


def file_identity(path):
    path = Path(path).resolve(strict=True)
    return {"path": str(path), "bytes": path.stat().st_size, "sha256": sha256_file(path)}


def stable_id(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, ensure_ascii=False,
                                    separators=(",", ":"), allow_nan=False).encode("utf-8")).hexdigest()


def counter_map(value, allowed, label):
    require(isinstance(value, dict), "Missing counter object: " + label)
    require(not set(value) - allowed, "Unknown counters: " + label)
    for key, count in value.items():
        integer(count, label + "." + key)
    # The actual curator serializes Counter sparsely. An absent zero is allowed
    # only when the independent ledger reconciliation also measures zero.
    return {key: count for key, count in value.items() if count != 0}


def normalized_license(value):
    require(isinstance(value, str), "License must be a string")
    return value.strip().lower().replace("_", "-")


class FixtureGuard:
    """Reject declared fixture provenance, never words in user-facing content."""
    markers = {"test_only", "test-only", "test-fixture", "test_fixture",
               "synthetic-test-fixture", "synthetic_test_fixture",
               "fake_native", "fake_native.py", "fake_native.jsonl"}

    def __init__(self):
        self.checked_records = 0
        self.fixture_records = 0

    def inspect(self, value, label):
        self.checked_records += 1
        found = False
        if isinstance(value, dict):
            found = any(value.get(key) is True for key in
                        ("test_only", "is_fixture", "test_fixture", "fixture"))
            for key in ("synthetic", "dataset", "source", "source_record_id", "generator",
                        "origin", "provenance"):
                item = value.get(key)
                if isinstance(item, dict):
                    self.inspect(item, label + "." + key)
                elif isinstance(item, str):
                    parts = re.split(r"[\\/]", item.lower())
                    found |= item.strip().lower() in self.markers
                    found |= any(part in self.markers or
                                 re.fullmatch(r"pytest-(?:of-.+|\d+)", part) for part in parts)
        if found:
            self.fixture_records += 1
            raise InvalidReceipt("Structured test-fixture provenance: " + label)

    def evidence(self, value, label):
        """Only explicit evidence declarations; never scan ordinary corpus text."""
        self.checked_records += 1
        text = value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)
        declared = re.search(r"\b(?:SIMULATED TEST CONTRACT|NOT A REAL GATE|"
                             r"SYNTHETIC TEST FIXTURES ONLY|SIMULATED SOURCE GATE|"
                             r"TEST[-_ ]ONLY EVIDENCE)\b", text, flags=re.IGNORECASE)
        if declared:
            self.fixture_records += 1
            raise InvalidReceipt("Declared simulated or test-only evidence: " + label)


class ArtifactReader:
    """Hash the parsed rows, then recheck their bytes before accepting evidence."""
    def __init__(self, root, manifest):
        require(isinstance(manifest, dict), "Missing output manifest")
        require(set(manifest) == {name + ".jsonl" for name in OUTPUTS},
                "Output manifest differs from the actual curator schema")
        self.root = Path(root).resolve()
        self.manifest, self.artifacts, self.stats = manifest, {}, {}

    def rows(self, name, manifest=True):
        path = self.root / (name + ".jsonl" if manifest else name)
        require(path.resolve().parent == self.root, "Artifact escapes run directory")
        before = path.stat()
        binding = self.manifest[path.name] if manifest else None
        if binding is not None:
            require(isinstance(binding, dict) and set(binding) == {"bytes", "sha256"},
                    "Invalid output binding: " + path.name)
            integer(binding["bytes"], path.name + ".bytes")
            sha_value(binding["sha256"], path.name)
            require(binding["bytes"] == before.st_size, "Artifact byte-size mismatch: " + path.name)
        count, size, digest = 0, 0, hashlib.sha256()
        with path.open("rb") as stream:
            while True:
                raw = stream.readline(256 * 1024 * 1024 + 1)
                if not raw:
                    break
                require(len(raw) <= 256 * 1024 * 1024, "Artifact row exceeds bounded reader")
                digest.update(raw); size += len(raw)
                require(raw.strip(), "Blank artifact record: " + path.name)
                row = strict_json(raw.decode("utf-8-sig" if count == 0 else "utf-8"))
                require(isinstance(row, dict), "Artifact record is not an object: " + path.name)
                count += 1
                yield row
        after = path.stat()
        require((before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns),
                "Artifact changed while being verified: " + path.name)
        measured = {"path": str(path), "bytes": size, "sha256": digest.hexdigest(), "records": count}
        if binding is not None:
            require(measured["sha256"] == binding["sha256"], "Artifact hash mismatch: " + path.name)
        self.artifacts[name] = measured
        self.stats[path] = (after.st_size, after.st_mtime_ns)

    def unchanged(self):
        for path, before in self.stats.items():
            now = path.stat()
            require(before == (now.st_size, now.st_mtime_ns), "Artifact changed during verification")
        for measured in self.artifacts.values():
            current = Snapshot.capture(measured["path"])
            expected = {key: measured[key] for key in ("path", "bytes", "sha256")}
            require(current.identity == expected, "Artifact changed during verification")


def parse_utc(value, label):
    require(isinstance(value, str), "Missing timestamp: " + label)
    result = datetime.fromisoformat(value.replace("Z", "+00:00"))
    require(result.tzinfo is not None, "Timestamp lacks timezone: " + label)
    return result


def _snapshot_json(path):
    snapshot = Snapshot.capture(path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
    value = strict_json(snapshot.data.decode("utf-8-sig"))
    require(isinstance(value, dict), "Expected JSON object: " + str(path))
    return snapshot, value


def _passing_summary_v2(text):
    """Reconcile a complete pytest summary; subtests never inflate collection."""
    text = re.sub(r"\x1b\[[0-?]*[ -/]*[@-~]", "", text)
    summaries = []
    for line in text.splitlines():
        match = re.fullmatch(r"(.+) in \d+(?:\.\d+)?s(?: \([^\r\n]*\))?",
                             line.strip().strip("=").strip())
        if match:
            summaries.append(match[1])
    require(summaries, "Source gate log lacks a complete pytest summary")
    result = {"passed": 0, "subtests passed": 0, "warnings": 0}
    seen = set()
    for part in summaries[-1].split(", "):
        match = re.fullmatch(r"(\d+) (passed|subtests? passed|warnings?)", part)
        require(match is not None, "Source gate log contains non-passing or unsupported outcomes")
        value, key = int(match[1]), match[2]
        key = {"subtest passed": "subtests passed", "warning": "warnings"}.get(key, key)
        require(key not in seen, "Source gate log repeats an outcome counter")
        seen.add(key)
        result[key] = value
    require("passed" in seen and result["passed"] > 0, "Source gate has no passing primary items")
    return result


def _inventory_v2(gate, gate_path, command, cases, count):
    """Bind the actually collected pytest items to the actually reported cases."""
    inventory_path = gate_path.parent / "test_inventory.json"
    require(command.count("--source-gate-inventory") == 1,
            "Version 2 source gate lacks its inventory command")
    index = command.index("--source-gate-inventory")
    require(index + 1 < len(command) and path_key(command[index + 1]) == path_key(inventory_path),
            "Source gate inventory command path differs")
    require(command.count("-p") == 1 and command.index("-p") + 1 < len(command)
            and command[command.index("-p") + 1] == "source_gate_inventory",
            "Version 2 source gate requires its pytest inventory plugin")
    snapshot, inventory = _snapshot_json(inventory_path)
    require(gate.get("test_inventory") == snapshot.identity, "Source gate inventory binding differs")
    require(type(inventory.get("schema")) is int and inventory["schema"] == 1
            and inventory.get("collector") == "pytest_collection_finish",
            "Unsupported source gate inventory schema")
    nodeids = inventory.get("nodeids")
    require(isinstance(nodeids, list) and all(isinstance(x, str) and x for x in nodeids)
            and nodeids == sorted(set(nodeids)) and len(nodeids) == count,
            "Source gate inventory is empty, duplicated, unsorted, or has a different count")
    actual = []
    for case in cases:
        properties = [p.get("value") for p in case.findall("./properties/property")
                      if p.get("name") == "niyah_nodeid"]
        require(len(properties) == 1 and isinstance(properties[0], str),
                "Source gate testcase lacks its unique node id")
        actual.append(properties[0])
    require(len(actual) == len(set(actual)) and sorted(actual) == nodeids,
            "Source gate JUnit inventory differs from collected tests")
    return snapshot


def source_gate(gate_path, source_dir, curator, guard=None):
    gate_path, source_dir = Path(gate_path).resolve(), Path(source_dir).resolve()
    gate_snapshot, gate = _snapshot_json(gate_path)
    snapshots = [gate_snapshot]
    guard = guard if guard is not None else FixtureGuard()
    guard.inspect(gate, "source gate receipt")
    guard.evidence(gate, "source gate receipt")
    version = gate.get("schema", 1)
    require(type(version) is int and version in (1, 2), "Unsupported source gate schema")
    require(type(gate.get("exit_code")) is int and gate["exit_code"] == 0,
            "Source gate did not pass")
    count = integer(gate.get("collected_count"), "source-gate count", 1)
    subtests = {"passed": 0, "failed": 0, "skipped": 0}
    if version == 1:
        require(count == 60, "Expected the pre-run 60-test source gate")
    else:
        require(gate.get("contract") == "niyah-curator-source-gate-v2",
                "Unsupported version 2 source gate contract")
        subtests = gate.get("subtest_counts")
        require(isinstance(subtests, dict) and set(subtests) == {"passed", "failed", "skipped"},
                "Version 2 source gate lacks explicit subtest counters")
        for key, value in subtests.items():
            integer(value, "source-gate.subtests." + key)
        require(not subtests["failed"] and not subtests["skipped"], "Source gate subtests did not all pass")
    require(gate.get("counts") == {"tests": count + subtests["passed"], "errors": 0, "failures": 0, "skipped": 0},
            "Source gate test totals differ")
    for key, value in gate["counts"].items():
        integer(value, "source-gate." + key)
    command = gate.get("command")
    require(isinstance(command, list) and all(isinstance(x, str) for x in command)
            and command[1:3] == ["-m", "pytest"] and command.count("--junitxml") == 1,
            "Source gate command is not the recorded pytest gate")
    require(any(path_key(x) == path_key(source_dir) for x in command[3:] if not x.startswith("-")),
            "Source gate targets a different curator directory")
    index = command.index("--junitxml")
    require(index + 1 < len(command), "Source gate lacks JUnit path")
    xml_path, log_path = gate_path.parent / "pytest.xml", gate_path.parent / "pytest.log"
    require(path_key(command[index + 1]) == path_key(xml_path)
            and path_key(gate.get("log_file")) == path_key(log_path), "Source gate evidence path differs")
    xml_snapshot = Snapshot.capture(xml_path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
    log_snapshot = Snapshot.capture(log_path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
    snapshots.extend((xml_snapshot, log_snapshot))
    if version == 2:
        require(gate.get("junit") == xml_snapshot.identity, "Source gate JUnit binding differs")
        require(gate.get("log") == log_snapshot.identity, "Source gate log binding differs")
    xml = ET.fromstring(xml_snapshot.data)
    suites = list(xml.iter("testsuite"))
    require(suites, "Source gate XML has no test suite")
    for suite in suites:
        for key in ("tests", "errors", "failures", "skipped"):
            integer(int(suite.attrib[key]), "JUnit." + key)
    totals = {key: sum(int(s.attrib[key]) for s in suites)
              for key in ("tests", "errors", "failures", "skipped")}
    require(totals == gate["counts"], "Source gate XML totals differ")
    cases = list(xml.iter("testcase"))
    require(len(cases) == count and not any(
        list(xml.iter(tag)) for tag in ("failure", "error", "skipped")),
        "Source gate JUnit cases do not support " + str(count) + " passing tests")
    log_text = log_snapshot.data.decode("utf-8", errors="strict")
    guard.evidence(log_text, "source gate log")
    if version == 1:
        require(re.search(r"\b" + str(count) + r" passed\b", log_text),
                "Source gate log lacks the observed " + str(count) + "-pass result")
    else:
        summary = _passing_summary_v2(log_text)
        require(summary["passed"] == count and summary["subtests passed"] == subtests["passed"],
                "Source gate log primary/subtest counts differ from the receipt and JUnit")
    inventory = None
    names = CODE_FILES
    if version == 2:
        inventory = _inventory_v2(gate, gate_path, command, cases, count)
        snapshots.append(inventory)
        names = {p.name for p in source_dir.glob("*.py") if p.is_file()}
        require(CODE_FILES | {"source_gate_inventory.py", "source_gate_v2.py"} <= names,
                "Version 2 source inventory lacks curator or gate implementations")
        require(gate.get("source_files_after") == gate.get("source_files"),
                "Source files changed while the source gate ran")
    expected = gate.get("source_files")
    require(isinstance(expected, dict) and set(expected) == names,
            "Source gate file inventory differs")
    bindings = []
    for name in sorted(names):
        sha_value(expected[name], "source-gate." + name)
        snapshot = Snapshot.capture(source_dir / name)
        require(snapshot.identity["sha256"] == expected[name],
                "Curator source differs from tested snapshot: " + name)
        snapshots.append(snapshot)
        bindings.append(snapshot.identity)
    # Verifier helpers must match those tested alongside the actual curator.
    for name in ("quality.py", "streams.py", "array_reader.py", "near.py"):
        snapshot = Snapshot.capture(Path(__file__).with_name(name))
        require(snapshot.identity["sha256"] == expected[name],
                "Verifier helper differs from tested curator: " + name)
        snapshots.append(snapshot)
    duration = curator.get("duration_seconds")
    require(type(duration) in (int, float) and math.isfinite(duration) and duration >= 0,
            "Invalid curator duration")
    start = parse_utc(curator.get("created_utc"), "curator") - timedelta(seconds=duration)
    require(parse_utc(gate.get("created_utc"), "source gate") <= start,
            "Source gate is not earlier than the reported curation run")
    for snapshot in snapshots:
        snapshot.require_unchanged()
    if version == 2:
        require(names == {p.name for p in source_dir.glob("*.py") if p.is_file()},
                "Source gate file inventory changed during verification")
    result = {"receipt": gate_snapshot.identity, "junit": xml_snapshot.identity,
              "log": log_snapshot.identity, "tests": count, "sources": bindings}
    if inventory is not None:
        result["inventory"] = inventory.identity
        result["subtest_counts"] = subtests
    return result
