#!/usr/bin/env python3
"""Independent hashlib oracle and deterministic KSpike packet fixtures.

Only this host test uses Python/ctypes. The verification implementation remains
C11 with caller-owned workspaces. No expected digest is obtained from C.
"""

from __future__ import annotations

import argparse
import ctypes as ct
import hashlib
import json
from pathlib import Path
import struct
import sys

HEIGHTS = 16
MAX_LEAVES = 65535
ZERO = bytes(32)
DROP, PASS = 1, 2
Digest = ct.c_uint8 * 32
DigestArray = Digest * HEIGHTS


class ShaWorkspace(ct.Structure):
    _fields_ = [("state", ct.c_uint32 * 8), ("schedule", ct.c_uint32 * 16),
                ("block", ct.c_uint8 * 64)]


class Workspace(ct.Structure):
    _fields_ = [("sha", ShaWorkspace), ("input", ct.c_uint8 * 65),
                ("current", Digest), ("bag", Digest), ("digest", Digest)]


class State(ct.Structure):
    _fields_ = [("leaf_count", ct.c_uint32), ("peaks", DigestArray)]


class Proof(ct.Structure):
    _fields_ = [("leaf_count", ct.c_uint32), ("leaf_index", ct.c_uint32),
                ("peak_index_in_bag", ct.c_uint32),
                ("sibling_count", ct.c_uint32), ("peak_count", ct.c_uint32),
                ("siblings", DigestArray), ("peaks", DigestArray)]


class Policy(ct.Structure):
    _fields_ = [("enabled", ct.c_uint32), ("leaf_count", ct.c_uint32),
                ("root", Digest)]


class Scratch(ct.Structure):
    _fields_ = [("proof", Proof), ("workspace", Workspace), ("record", Digest)]


def c_bytes(value: bytes):
    return (ct.c_uint8 * len(value)).from_buffer_copy(value)


def sha(value: bytes) -> bytes:
    return hashlib.sha256(value).digest()


def record_at(index: int) -> bytes:
    if index == 0:
        return ZERO
    if index == 1:
        return bytes([255]) * 32
    if index == 2:
        return bytes(range(32))
    return sha(b"NATIVE-MMR-oracle-record" + struct.pack(">I", index))


def root_from_peaks(count: int, peaks: list[bytes]) -> bytes:
    bag = peaks[-1] if peaks else ZERO
    for peak in reversed(peaks[:-1]):
        bag = sha(b"\x02" + peak + bag)
    return sha(b"\x03" + struct.pack(">I", count) + bag)


class Reference:
    """Complete binary levels, independent of the C append/carry algorithm."""

    def __init__(self):
        self.records = [record_at(index) for index in range(MAX_LEAVES)]
        self.levels = [[sha(b"\x00" + value) for value in self.records]]
        while len(self.levels[-1]) > 1:
            previous = self.levels[-1]
            self.levels.append([
                sha(b"\x01" + previous[index] + previous[index + 1])
                for index in range(0, len(previous) - 1, 2)
            ])

    def mountains(self, count: int) -> list[tuple[int, int, bytes]]:
        answer = []
        offset, remaining = 0, count
        while remaining:
            height = remaining.bit_length() - 1
            answer.append((offset, height, self.levels[height][offset >> height]))
            offset += 1 << height
            remaining -= 1 << height
        return answer

    def root(self, count: int) -> bytes:
        return root_from_peaks(count, [peak for _, _, peak in self.mountains(count)])

    def proof(self, count: int, index: int) -> Proof:
        proof = Proof()
        proof.leaf_count, proof.leaf_index = count, index
        mountains = self.mountains(count)
        proof.peak_count = len(mountains)
        for position, (offset, height, peak) in enumerate(mountains):
            proof.peaks[position][:] = peak
            if offset <= index < offset + (1 << height):
                proof.peak_index_in_bag = position
                proof.sibling_count = height
                for level in range(height):
                    proof.siblings[level][:] = self.levels[level][(index >> level) ^ 1]
        return proof


def bind_library(library: Path):
    lib = ct.CDLL(str(library.resolve()))
    byte_ptr = ct.POINTER(ct.c_uint8)
    lib.mmr_init.argtypes, lib.mmr_init.restype = [ct.POINTER(State)], None
    lib.mmr_append.argtypes = [ct.POINTER(State), byte_ptr, ct.POINTER(Workspace)]
    lib.mmr_append.restype = ct.c_int
    lib.mmr_recompute_root.argtypes = [ct.POINTER(State), byte_ptr, ct.POINTER(Workspace)]
    lib.mmr_recompute_root.restype = ct.c_int
    lib.mmr_verify_proof.argtypes = [ct.POINTER(Proof), byte_ptr, byte_ptr,
                                    ct.POINTER(Workspace)]
    lib.mmr_verify_proof.restype = ct.c_int
    lib.mmr_sha256_short.argtypes = [byte_ptr, ct.c_uint32, byte_ptr,
                                    ct.POINTER(ShaWorkspace)]
    lib.mmr_sha256_short.restype = ct.c_int
    if hasattr(lib, "kspike_decide"):
        lib.kspike_decide.argtypes = [byte_ptr, byte_ptr, ct.POINTER(Policy),
                                      ct.POINTER(Scratch)]
        lib.kspike_decide.restype = ct.c_int
    return lib


class Checks:
    def __init__(self):
        self.count = 0

    def require(self, condition: bool, label: str):
        self.count += 1
        if not condition:
            raise RuntimeError(label)


def run_oracle(lib, reference: Reference, checks: Checks) -> dict:
    workspace, state, output, hash_workspace = Workspace(), State(), Digest(), ShaWorkspace()
    accepted, rejected, compared = 0, 0, 0

    def verify(proof: Proof, record: bytes, root: bytes, expected: int, label: str):
        nonlocal accepted, rejected
        result = lib.mmr_verify_proof(ct.byref(proof), c_bytes(record), c_bytes(root),
                                      ct.byref(workspace))
        checks.require(result == expected, label + f": status={result}, expected={expected}")
        if expected == 0:
            accepted += 1
        else:
            rejected += 1

    for length in range(66):
        value = bytes((index * 37 + length) & 255 for index in range(length))
        result = lib.mmr_sha256_short(c_bytes(value), length, output, ct.byref(hash_workspace))
        checks.require(result == 0 and bytes(output) == sha(value), f"SHA-256 length {length}")
    output[:] = bytes([0xA5]) * 32
    before = bytes(output)
    checks.require(lib.mmr_sha256_short(c_bytes(bytes(66)), 66, output,
                                        ct.byref(hash_workspace)) == 1,
                   "SHA-256 rejects length 66")
    checks.require(bytes(output) == before, "invalid SHA-256 length preserves output")
    checks.require(lib.mmr_sha256_short(None, 1, output, ct.byref(hash_workspace)) == 1,
                   "SHA-256 rejects nonempty null input")
    checks.require(bytes(output) == before, "invalid SHA-256 pointer preserves output")
    checks.require(lib.mmr_sha256_short(None, 0, output, ct.byref(hash_workspace)) == 0
                   and bytes(output) == sha(b""), "SHA-256 accepts empty null input")

    checkpoints = set(range(131)) | {
        255, 256, 257, 1023, 1024, 1025, 32767, 32768, 32769, 65535
    }
    lib.mmr_init(ct.byref(state))
    for count in range(MAX_LEAVES + 1):
        if count:
            checks.require(lib.mmr_append(ct.byref(state), c_bytes(reference.records[count - 1]),
                                           ct.byref(workspace)) == 0,
                           f"append count {count}")
        if count not in checkpoints:
            continue
        expected_root = reference.root(count)
        checks.require(lib.mmr_recompute_root(ct.byref(state), output,
                                               ct.byref(workspace)) == 0,
                       f"recompute status count {count}")
        checks.require(bytes(output) == expected_root, f"root mismatch count {count}")
        expected_peaks = {height: peak for _, height, peak in reference.mountains(count)}
        checks.require(state.leaf_count == count and all(
            bytes(state.peaks[height]) == expected_peaks.get(height, ZERO)
            for height in range(HEIGHTS)), f"peak occupancy/cleared carry count {count}")
        compared += 1
        if not count:
            continue
        if count <= 130:
            indices = range(count)
        else:
            indices = {0, 1, count // 2, count - 2, count - 1}
            for offset, height, _ in reference.mountains(count):
                indices.update((offset, offset + (1 << height) - 1))
            indices = sorted(indices)
        for index in indices:
            verify(reference.proof(count, index), reference.records[index], expected_root,
                   0, f"valid proof count={count} index={index}")

    before_state = bytes(state)
    checks.require(lib.mmr_append(ct.byref(state), c_bytes(ZERO), ct.byref(workspace)) == 2,
                   "full accumulator returns MMR_FULL")
    checks.require(bytes(state) == before_state, "full accumulator remains unchanged")

    root, original, record = reference.root(13), reference.proof(13, 0), reference.records[0]
    for field, values in {
        "leaf_count": (0, 14, 65536, 0xFFFFFFFF),
        "leaf_index": (1, 13, 0xFFFFFFFF),
        "peak_index_in_bag": (1, 3, 16, 0xFFFFFFFF),
        "sibling_count": (0, 2, 4, 16, 0xFFFFFFFF),
        "peak_count": (0, 2, 4, 16, 0xFFFFFFFF),
    }.items():
        for value in values:
            proof = Proof.from_buffer_copy(bytes(original))
            setattr(proof, field, value)
            verify(proof, record, root, 1, f"reject {field}={value}")
    for index in range(32):
        changed = bytearray(record)
        changed[index] ^= 1
        verify(original, bytes(changed), root, 1, f"reject changed record byte {index}")
        changed = bytearray(root)
        changed[index] ^= 1
        verify(original, record, bytes(changed), 1, f"reject changed root byte {index}")
    for field in ("siblings", "peaks"):
        for index in range(HEIGHTS):
            proof = Proof.from_buffer_copy(bytes(original))
            getattr(proof, field)[index][0] ^= 1
            verify(proof, record, root, 1, f"reject changed {field}[{index}] or nonzero padding")

    # Occupied zero hashes must be consumed, not interpreted as absent peaks.
    for index in (0, 8, 12):
        for zero_peak in range(3):
            proof = reference.proof(13, index)
            proof.peaks[zero_peak][:] = ZERO
            peaks = [bytes(proof.peaks[i]) for i in range(proof.peak_count)]
            expected = 1 if zero_peak == proof.peak_index_in_bag else 0
            verify(proof, reference.records[index], root_from_peaks(13, peaks), expected,
                   f"occupied zero peak={zero_peak} target={proof.peak_index_in_bag}")
            if expected == 0:
                skipped = [peak for peak in peaks if peak != ZERO]
                verify(proof, reference.records[index], root_from_peaks(13, skipped), 1,
                       f"reject skipped occupied zero peak={zero_peak} target={index}")
    for height in range(HEIGHTS):
        state.peaks[height][:] = ZERO
    state.leaf_count = 13
    for offset, height, peak in reference.mountains(13):
        state.peaks[height][:] = ZERO if offset == 12 else peak
    peaks = [bytes(state.peaks[height]) for _, height, _ in reference.mountains(13)]
    checks.require(lib.mmr_recompute_root(ct.byref(state), output, ct.byref(workspace)) == 0
                   and bytes(output) == root_from_peaks(13, peaks),
                   "state recomputation consumes an occupied zero peak")
    state.peaks[1][0] = 1  # Height 1 is absent at leaf_count 13.
    before_state = bytes(state)
    output[:] = bytes([0xA5]) * 32
    checks.require(lib.mmr_append(ct.byref(state), c_bytes(ZERO), ct.byref(workspace)) == 1,
                   "append rejects nonzero absent peak")
    checks.require(bytes(state) == before_state, "invalid state append preserves state")
    checks.require(lib.mmr_recompute_root(ct.byref(state), output, ct.byref(workspace)) == 1
                   and bytes(output) == bytes([0xA5]) * 32,
                   "invalid state recomputation preserves output")
    return {"sha256_lengths_compared": 66, "append_operations": MAX_LEAVES,
            "root_counts_compared": compared, "valid_proofs_accepted": accepted,
            "invalid_proofs_rejected": rejected,
            "maximum_root_hex": reference.root(MAX_LEAVES).hex()}


def payload(proof: Proof, record: bytes) -> bytes:
    header = b"KSP1" + bytes((1, 0, 0, 0)) + struct.pack(
        ">II4B", proof.leaf_count, proof.leaf_index, proof.peak_index_in_bag,
        proof.sibling_count, proof.peak_count, 0)
    return header + record + b"".join(bytes(proof.siblings[i]) for i in range(proof.sibling_count)) + \
        b"".join(bytes(proof.peaks[i]) for i in range(proof.peak_count))


def frame(body: bytes, vlan_count: int = 0, ether_type: int = 0x88B5) -> bytes:
    ethernet = bytes.fromhex("020000000001020000000002")
    tags = [0x88A8, 0x8100, 0x8100][:vlan_count]
    packet = ethernet + struct.pack(">H", tags[0] if tags else ether_type)
    for index in range(len(tags)):
        following = tags[index + 1] if index + 1 < len(tags) else ether_type
        packet += struct.pack(">HH", index + 1, following)
    return packet + body


def fixture_sets(reference: Reference) -> list[tuple[str, bytes, list[tuple[str, bytes, int]]]]:
    count, root = 13, reference.root(13)
    policy = struct.pack("<II32s", 1, count, root)
    cases = []
    for index in range(count):
        cases.append((f"valid-{index:02d}", frame(payload(reference.proof(count, index),
                                                     reference.records[index])), PASS))
    body = payload(reference.proof(count, 0), reference.records[0])
    baseline = frame(body)
    cases.extend([
        ("valid-one-vlan", frame(body, 1), PASS),
        ("valid-two-vlans", frame(body, 2), PASS),
        ("reject-third-vlan", frame(body, 3), DROP),
        ("unrelated-ethernet", frame(b"", ether_type=0x0800), PASS),
        ("unrelated-vlan", frame(bytes(46), 2, ether_type=0x0806), PASS),
        ("trailing-byte", baseline + b"\x00", DROP),
        ("trailing-digest", baseline + ZERO, DROP),
    ])
    for length in range(len(baseline)):
        cases.append((f"truncate-{length:03d}", baseline[:length], DROP))
    tagged = frame(body, 2)
    for length in range(14, 22):
        cases.append((f"truncate-vlan-{length:02d}", tagged[:length], DROP))
    for offset in list(range(8)) + [16, 17, 18, 19] + list(range(20, 52)):
        changed = bytearray(body)
        changed[offset] ^= 1
        cases.append((f"changed-header-record-{offset:02d}", frame(bytes(changed)), DROP))
    for field_offset, value in [(8, 0), (8, 14), (8, 65536), (8, 0xFFFFFFFF),
                                 (12, 13), (12, 0xFFFFFFFF)]:
        changed = bytearray(body)
        changed[field_offset:field_offset + 4] = struct.pack(">I", value)
        cases.append((f"invalid-u32-{field_offset}-{value}", frame(bytes(changed)), DROP))
    for field_offset, value in [(16, 255), (17, 16), (17, 255), (18, 0), (18, 17), (18, 255)]:
        changed = bytearray(body)
        changed[field_offset] = value
        cases.append((f"invalid-u8-{field_offset}-{value}", frame(bytes(changed)), DROP))
    for offset in range(52, len(body), 32):
        changed = bytearray(body)
        changed[offset] ^= 1
        cases.append((f"changed-proof-digest-{(offset - 52) // 32}", frame(bytes(changed)), DROP))
        changed[offset:offset + 32] = ZERO
        cases.append((f"zero-proof-digest-{(offset - 52) // 32}", frame(bytes(changed)), DROP))
    sets = [(".", policy, cases)]
    for label, policy_value in [
        ("disabled", struct.pack("<II32s", 0, count, root)),
        ("bad-root", struct.pack("<II32s", 1, count, bytes([root[0] ^ 1]) + root[1:])),
        ("invalid-enabled", struct.pack("<II32s", 2, count, root)),
        ("empty-policy", bytes(40)),
    ]:
        sets.append((label, policy_value, [("protocol-rejected", baseline, DROP),
                                           ("unrelated-passes", frame(b"", ether_type=0x0806), PASS)]))
    maximum = []
    for offset, height, _ in reference.mountains(MAX_LEAVES):
        for index in sorted({offset, offset + (1 << height) - 1}):
            maximum.append((f"valid-{index:05d}", frame(payload(reference.proof(MAX_LEAVES, index),
                                                                reference.records[index])), PASS))
    maximum.append(("maximum-trailing-byte", maximum[0][1] + b"\x00", DROP))
    sets.append(("maximum", struct.pack("<II32s", 1, MAX_LEAVES,
                                        reference.root(MAX_LEAVES)), maximum))
    return sets


def emit_fixtures(destination: Path, sets, checks: Checks, lib) -> dict:
    manifest_paths, packets, checked = [], 0, 0
    parser = getattr(lib, "kspike_decide", None)
    scratch = Scratch()
    ct.memset(ct.byref(scratch), 0xA5, ct.sizeof(scratch))
    for folder, policy_bytes, cases in sets:
        directory = destination / folder
        directory.mkdir(parents=True, exist_ok=True)
        checks.require(len(policy_bytes) == 40, f"policy size {folder}")
        (directory / "policy.bin").write_bytes(policy_bytes)
        manifest = {"policy_hex": policy_bytes.hex(), "policy_file": "policy.bin", "cases": []}
        policy = Policy.from_buffer_copy(policy_bytes)
        for name, packet, action in cases:
            filename = name + ".bin"
            (directory / filename).write_bytes(packet)
            manifest["cases"].append({"name": name, "file": filename, "action": action})
            packets += 1
            if parser:
                buffer = c_bytes(packet) if packet else c_bytes(b"\x00")
                end = ct.cast(ct.byref(buffer, len(packet)), ct.POINTER(ct.c_uint8))
                result = parser(buffer, end, ct.byref(policy), ct.byref(scratch))
                checks.require(result == action,
                               f"packet {folder}/{name}: action={result}, expected={action}")
                checked += 1
        (directory / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        manifest_paths.append(str((Path(folder) / "manifest.json")))
    # Reuse scratch after a maximum proof to expose uncleared array slots.
    if parser:
        _, policy_bytes, cases = sets[0]
        policy = Policy.from_buffer_copy(policy_bytes)
        for name, packet, action in cases[:13]:
            buffer = c_bytes(packet)
            end = ct.cast(ct.byref(buffer, len(packet)), ct.POINTER(ct.c_uint8))
            checks.require(parser(buffer, end, ct.byref(policy), ct.byref(scratch)) == action,
                           f"reuse maximum scratch for {name}")
            checked += 1
    return {"manifests": manifest_paths, "packet_fixtures": packets,
            "ctypes_parser_cases_checked": checked,
            "parser_symbol_available": parser is not None}


def main() -> int:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("--library", required=True, type=Path)
    arguments.add_argument("--fixtures", required=True, type=Path)
    args = arguments.parse_args()
    checks = Checks()
    lib, reference = bind_library(args.library), Reference()
    summary = run_oracle(lib, reference, checks)
    summary["fixtures"] = emit_fixtures(args.fixtures, fixture_sets(reference), checks, lib)
    summary["checks_passed"] = checks.count
    summary["ctypes_bytes"] = {"state": ct.sizeof(State), "proof": ct.sizeof(Proof),
                               "workspace": ct.sizeof(Workspace), "policy": ct.sizeof(Policy),
                               "scratch": ct.sizeof(Scratch)}
    print(json.dumps(summary, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, ValueError) as error:
        print(f"oracle: {error}", file=sys.stderr)
        raise SystemExit(1)
