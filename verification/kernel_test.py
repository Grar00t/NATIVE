#!/usr/bin/env python3
"""Load the actual XDP ELF and compare in-kernel results with fixed fixtures.

Uses bpftool and an existing writable bpffs mount; never attaches an interface.
Missing tools, capabilities, verifier rejection and mismatched actions fail.
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--object", type=Path, required=True)
    parser.add_argument("--fixtures", type=Path, required=True)
    parser.add_argument("--log", type=Path, required=True)
    parser.add_argument("--bpffs", type=Path, default=Path("/sys/fs/bpf"))
    args = parser.parse_args()
    receipt = {"status": "failed", "interface_attached": False,
               "commands": [], "cases": [], "host_only_cases": [], "error": None}
    args.log.parent.mkdir(parents=True, exist_ok=True)

    def run(*command, as_json=False):
        start = time.monotonic_ns()
        completed = subprocess.run([str(item) for item in command],
                                   text=True, capture_output=True, check=False)
        receipt["commands"].append({
            "argv": [str(item) for item in command],
            "exit_code": completed.returncode,
            "elapsed_ms": (time.monotonic_ns() - start) // 1_000_000,
            "stdout": completed.stdout, "stderr": completed.stderr})
        if completed.returncode:
            raise RuntimeError(f"command failed ({completed.returncode}): "
                               f"{' '.join(map(str, command))}\n{completed.stderr}")
        return json.loads(completed.stdout) if as_json else completed.stdout

    try:
        bpftool = shutil.which("bpftool")
        if bpftool is None:
            raise RuntimeError("bpftool is required; kernel verification was not run")
        if not args.object.is_file():
            raise RuntimeError(f"missing eBPF object: {args.object}")
        manifests = sorted(args.fixtures.rglob("manifest.json"))
        if not manifests:
            raise RuntimeError("no packet fixture manifests")
        run(bpftool, "version")
        # Fresh maps for each independently frozen policy. No existing pin is
        # overwritten, and only entries created in this temporary dir are removed.
        for manifest_path in manifests:
            manifest = json.loads(manifest_path.read_text())
            executed = 0
            policy = bytes.fromhex(manifest["policy_hex"])
            if len(policy) != 40 or not manifest["cases"]:
                raise RuntimeError(f"invalid policy or empty cases: {manifest_path}")
            with tempfile.TemporaryDirectory(prefix="kspike-test-", dir=args.bpffs) as directory:
                pins = Path(directory)
                maps = pins / "maps"
                maps.mkdir()
                program = pins / "program"
                run(bpftool, "-d", "prog", "load", args.object.resolve(), program,
                    "type", "xdp", "pinmaps", maps)
                policy_map = maps / "kspike_policy"
                run(bpftool, "map", "update", "pinned", policy_map,
                    "key", "hex", "00", "00", "00", "00", "value", "hex",
                    *[f"{byte:02x}" for byte in policy])
                run(bpftool, "map", "freeze", "pinned", policy_map)
                for case in manifest["cases"]:
                    packet = (manifest_path.parent / case["file"]).resolve()
                    if not packet.is_relative_to(args.fixtures.resolve()):
                        raise RuntimeError(f"fixture escapes directory: {packet}")
                    if packet.stat().st_size < 14:
                        receipt["host_only_cases"].append({
                            "name": case["name"], "policy": str(manifest_path),
                            "reason": "shorter than Ethernet header; test-run may reject before XDP"})
                        continue
                    expected = case["action"]
                    if expected not in (1, 2):
                        raise RuntimeError("fixture action must be DROP=1 or PASS=2")
                    result = run(bpftool, "-j", "prog", "run", "pinned", program,
                                 "data_in", packet, "repeat", "1", as_json=True)
                    actual = result["retval"]
                    executed += 1
                    receipt["cases"].append({"name": case["name"],
                                             "policy": str(manifest_path),
                                             "expected": expected, "actual": actual})
                    if actual != expected:
                        raise RuntimeError(f"{case['name']}: expected {expected}, got {actual}")
                if executed == 0:
                    raise RuntimeError(f"no XDP fixture was executed for {manifest_path}")
        receipt["status"] = "passed"
        print(f"kernel XDP: {len(receipt['cases'])} cases passed; no interface attached")
        return 0
    except (OSError, ValueError, KeyError, RuntimeError) as error:
        receipt["error"] = str(error)
        print(str(error), file=sys.stderr)
        return 1
    finally:
        args.log.write_text(json.dumps(receipt, indent=2) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
