"""Run an actual, inventoried curator pytest gate into a fresh directory.

This produces unsigned local execution evidence. Use before starting a new
curation run; never replace a historical gate for an already completed run.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

import array_reader
import evidence_snapshot
import quality
import receipt_contract
import source_gate_inventory
import streams
from evidence_snapshot import Snapshot
from receipt_contract import CODE_FILES, _inventory_v2, _passing_summary_v2, require


def atomic_json(path, value):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                         dir=path.parent, prefix=".gate-", delete=False) as file:
            temporary = Path(file.name)
            json.dump(value, file, ensure_ascii=False, indent=2, allow_nan=False)
            file.write("\n")
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()


def source_snapshots(source):
    names = {p.name for p in source.glob("*.py") if p.is_file()}
    require(CODE_FILES | {"source_gate_inventory.py", "source_gate_v2.py"} <= names,
            "Source directory lacks curator and gate implementations")
    return {name: Snapshot.capture(source / name) for name in sorted(names)}


def require_local_implementations(source):
    """The producer, imported helpers and pytest plugin must be audited here."""
    paths = [Path(__file__)] + [Path(module.__file__) for module in
        (array_reader, evidence_snapshot, quality, receipt_contract, source_gate_inventory, streams)]
    for path in paths:
        actual = path.resolve(strict=True)
        require(actual.parent == source and actual == (source / path.name).resolve(strict=True),
                "Live source gate implementation is outside the audited source directory: " + path.name)


def run_gate(source, output, timeout=1800):
    source, output = Path(source).resolve(strict=True), Path(output).resolve()
    if type(timeout) not in (int, float) or not 0 < timeout <= 86400:
        raise ValueError("Source gate timeout must be in (0, 86400]")
    require_local_implementations(source)
    output.mkdir(parents=True, exist_ok=False)
    before = source_snapshots(source)
    xml_path, log_path = output / "pytest.xml", output / "pytest.log"
    inventory_path = output / "test_inventory.json"
    command = [sys.executable, "-m", "pytest", "-q", "-p", "source_gate_inventory",
               str(source), "--junitxml", str(xml_path), "--source-gate-inventory", str(inventory_path)]
    started, clock = datetime.now(timezone.utc).isoformat(), time.monotonic()
    record = {"schema": 2, "contract": "niyah-curator-source-gate-v2",
              "command": command, "cwd": str(source), "exit_code": 1, "collected_count": 0,
              "log_file": str(log_path), "started_utc": started, "digitally_signed": False,
              "source_files": {name: item.identity["sha256"] for name, item in before.items()}}
    process, failure = None, None
    environment = dict(os.environ, PYTHONPATH=str(source), PYTEST_DISABLE_PLUGIN_AUTOLOAD="1",
                       PYTHONDONTWRITEBYTECODE="1", PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
    environment.pop("PYTEST_ADDOPTS", None)
    try:
        with log_path.open("wb") as log:
            try:
                process = subprocess.Popen(command, cwd=source, env=environment,
                                           stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
                record["exit_code"] = process.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                record["exit_code"] = 124
                raise
            finally:
                if process is not None:
                    if process.poll() is None:
                        process.kill()
                    process.wait()
        require(type(record["exit_code"]) is int and record["exit_code"] == 0,
                "Actual pytest source gate did not pass")
        xml_snapshot = Snapshot.capture(xml_path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
        log_snapshot = Snapshot.capture(log_path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
        inventory_snapshot = Snapshot.capture(inventory_path, max_bytes=32 * 1024 * 1024, keep_bytes=True)
        xml = ET.fromstring(xml_snapshot.data)
        cases, suites = list(xml.iter("testcase")), list(xml.iter("testsuite"))
        counts = {key: sum(int(s.attrib[key]) for s in suites)
                  for key in ("tests", "errors", "failures", "skipped")}
        summary = _passing_summary_v2(log_snapshot.data.decode("utf-8"))
        require(cases and counts == {"tests": len(cases) + summary["subtests passed"], "errors": 0, "failures": 0, "skipped": 0}
                and not any(list(xml.iter(tag)) for tag in ("failure", "error", "skipped")),
                "Actual source gate JUnit is empty, failed, or skipped")
        count = len(cases)
        require(summary["passed"] == count, "Actual source gate log primary count differs")
        record.update(collected_count=count, counts=counts, test_inventory=inventory_snapshot.identity,
                      subtest_counts={"passed": summary["subtests passed"], "failed": 0, "skipped": 0})
        inventory_check = _inventory_v2(record, output / "receipt.json", command, cases, count)
        after = source_snapshots(source)
        record["source_files_after"] = {name: item.identity["sha256"] for name, item in after.items()}
        require(record["source_files"] == record["source_files_after"],
                "Source files changed while tests ran")
        for item in [*before.values(), *after.values(), xml_snapshot, log_snapshot,
                     inventory_snapshot, inventory_check]:
            item.require_unchanged()
        record.update(junit=xml_snapshot.identity, log=log_snapshot.identity, status="passed")
    except BaseException as error:
        failure = error
        if isinstance(error, KeyboardInterrupt):
            record["exit_code"] = 130
        elif isinstance(error, subprocess.TimeoutExpired):
            record["exit_code"] = 124
        elif isinstance(error, OSError):
            record["exit_code"] = 127
        elif type(record.get("exit_code")) is not int or record["exit_code"] == 0:
            record["exit_code"] = 1
        record.update(status="failed", error=type(error).__name__ + ": " + str(error))
    finally:
        record["created_utc"] = datetime.now(timezone.utc).isoformat()
        record["duration_seconds"] = time.monotonic() - clock
    # All child and log handles have closed before success can be published.
    atomic_json(output / "receipt.json", record)
    if isinstance(failure, KeyboardInterrupt):
        raise failure
    if isinstance(failure, SystemExit):
        raise SystemExit(record["exit_code"])
    return record


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=1800)
    args = parser.parse_args(argv)
    result = run_gate(args.source, args.output, args.timeout)
    print(json.dumps({key: result[key] for key in ("status", "exit_code", "collected_count", "log_file")}))
    return result["exit_code"]


if __name__ == "__main__":
    raise SystemExit(main())
