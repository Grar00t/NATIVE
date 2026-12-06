"""Launch or resume native training only from a verified, hash-bound data export."""
import argparse
import contextlib
import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import uuid

from evidence_snapshot import Snapshot
from native_gate import bound_identity, bound_snapshot, require_verified_curation
from native_export import identity, json_file, shard_counts
from quality import strict_json

SOURCE_NAMES = ("train_curated.py", "native_gate.py", "native_export.py", "quality.py",
                "streams.py", "array_reader.py", "native_selection.py", "evidence_snapshot.py",
                "receipt_contract.py")
INITIAL_FLAGS = ("--engine-script", "--train-binary", "--validator-binary", "--eval-binary",
                 "--checkpoint-in", "--cursor-in")


def argument(command, name):
    if command.count(name) != 1 or command.index(name) + 1 >= len(command):
        raise ValueError("Invalid frozen command argument: " + name)
    return command[command.index(name) + 1]


def command_hash(command):
    return hashlib.sha256(json.dumps(command, ensure_ascii=True, separators=(",", ":")).encode()).hexdigest()


def execution_paths(command):
    controller = Path(command[1]).resolve(strict=True)
    checkpoint = argument(command, "--checkpoint-in")
    paths = [controller, controller.with_name("monitored_core.py"), controller.with_name("monitored_eval.py")]
    paths += [Path(argument(command, flag)).resolve(strict=True) for flag in INITIAL_FLAGS]
    paths += [Path(checkpoint + suffix).resolve(strict=True) for suffix in (".pending", ".complete")]
    return sorted(set(paths), key=str)


def frozen_intent(intent, root, report):
    controller = bound_identity(intent["controller_identity"], intent["controller"])
    command = intent["command"]
    if (not isinstance(command, list) or not all(isinstance(v, str) for v in command)
            or command[:2] != [sys.executable, str(controller)]
            or intent.get("command_sha256") != command_hash(command)
            or Path(argument(command, "--run-dir")).resolve() != root):
        raise ValueError("Frozen controller command binding differs")
    expected_sources = {str(Path(__file__).with_name(name).resolve()) for name in SOURCE_NAMES}
    sources = intent["launcher_sources"]
    if len(sources) != len(expected_sources) or {s["path"] for s in sources} != expected_sources:
        raise ValueError("Frozen launcher source inventory differs")
    expected = {str(p) for p in execution_paths(command)}
    saved = intent["execution_inputs"]
    if len(saved) != len(expected) or {v["path"] for v in saved} != expected:
        raise ValueError("Frozen native input inventory differs")
    for bound in sources + saved:
        bound_identity(bound)
    expected_data = {"--tokenizer": report["tokenizer_file"]["path"]}
    expected_data.update({"--" + flag: report["outputs"][name + ".srd"]["path"]
                          for flag, name in (("shard", "train"), ("validation-shard", "validation"), ("test-shard", "test"))})
    if any(Path(argument(command, flag)).resolve() != Path(path).resolve() for flag, path in expected_data.items()):
        raise ValueError("Frozen command references different data")
    return command


def require_no_export_failure(path):
    marker = Path(path).parent / "failure.json"
    try:
        marker.lstat()  # Even a broken link or empty marker blocks acceptance.
    except FileNotFoundError:
        return
    raise ValueError("Native export has a failure marker: " + str(marker))


def verify_export(path):
    snapshot = Snapshot.capture(path, keep_bytes=True)
    snapshots = [snapshot]

    def pin(binding, expected_path=None, *, keep_bytes=False):
        captured = bound_snapshot(binding, expected_path, keep_bytes=keep_bytes)
        snapshots.append(captured)
        return captured

    path = snapshot.path
    require_no_export_failure(path)
    report = strict_json(snapshot.data.decode("utf-8-sig"))
    if (not isinstance(report, dict)
            or type(report.get("schema")) is not int or report["schema"] != 1
            or type(report.get("exit_code")) is not int or report["exit_code"] != 0
            or type(report.get("collected_count")) is not int or report["collected_count"] <= 0):
        raise ValueError("Missing or unsuccessful native data export")
    gate = report.get("curation_verification")
    gate_snapshot = pin(gate)
    pin(report["curator_receipt"])
    pin(report["native_candidates"])
    verified_gate = require_verified_curation(gate["path"], report["curator_receipt"]["path"],
                                               report["native_candidates"]["path"])
    if verified_gate != gate_snapshot.identity:
        raise ValueError("Curation verification changed between evidence checks")
    if not report.get("inputs") or not report.get("source_files") or not report.get("outputs"):
        raise ValueError("Export lacks pinned input/source/output inventories")
    for binding in report["inputs"] + report["source_files"] + list(report["outputs"].values()):
        pin(binding)
    pin(report["tokenizer_file"])
    selection = report["selection"]
    if selection.get("text_truncated") is not False or selection.get("effective_batch") != 8:
        raise ValueError("Export must contain complete records for batch4 x accumulation2")
    counts = {"train": selection["pool_counts"]["train"], **selection["evaluation_counts"]}
    for name in ("train", "validation", "test"):
        if type(counts[name]) is not int or counts[name] <= 0:
            raise ValueError("Empty or invalid native split: " + name)
        binding = report["outputs"].get(name + ".srd")
        shard = pin(binding, path.parent / (name + ".srd")).path
        stages = [stage for stage in report["commands"] if "--shard-out" in stage["command"]
                  and Path(stage["command"][stage["command"].index("--shard-out") + 1]).resolve() == shard]
        if (len(stages) != 1 or type(stages[0].get("exit_code")) is not int or stages[0]["exit_code"] != 0
                or type(stages[0].get("collected_count")) is not int or stages[0]["collected_count"] != counts[name]
                or any(type(stages[0].get("metrics", {}).get(key)) is not int for key in ("vocab", "tokens", "samples"))
                or stages[0].get("metrics", {}).get("samples") != counts[name]):
            raise ValueError("Native shard lacks reconciled successful command evidence: " + name)
        stdout = pin(stages[0]["stdout_identity"], stages[0]["log_file"], keep_bytes=True)
        pin(stages[0]["stderr_identity"], stages[0]["stderr_file"])
        measured = shard_counts(stdout.data.decode("utf-8"), counts[name], stages[0]["metrics"]["tokens"])
        if measured != stages[0]["metrics"] or stages[0].get("count_kind") != "verified_native_output":
            raise ValueError("Shard metrics differ from bound native stdout")
    if counts["train"] % 8 or selection.get("fullpass_updates") != counts["train"] // 8:
        raise ValueError("Incomplete final training batch")
    generation = selection.get("generation_file")
    if generation is not None:
        pin(report["outputs"]["generation-cases.jsonl"], generation)
    for captured in snapshots:
        captured.require_unchanged()
    require_no_export_failure(path)
    return report


def new_command(args, report):
    required = ("controller", "engine_script", "train_binary", "validator_binary", "eval_binary",
                "checkpoint_in", "cursor_in")
    for name in required:
        value = getattr(args, name)
        if value is None:
            raise ValueError("New training needs --" + name.replace("_", "-"))
        value.resolve(strict=True)
    command = [sys.executable, str(args.controller.resolve()), "--run-dir", str(args.run_dir.resolve())]
    for name in required[1:]:
        command += ["--" + name.replace("_", "-"), str(getattr(args, name).resolve())]
    out = args.export_receipt.resolve().parent
    selection = report["selection"]
    options = {"tokenizer": report["tokenizer_file"]["path"],
               "tokenizer-identity": report["tokenizer_identity"],
               "shard": out / "train.srd", "validation-shard": out / "validation.srd",
               "test-shard": out / "test.srd", "sample-count": selection["pool_counts"]["train"],
               "validation-samples": selection["evaluation_counts"]["validation"],
               "test-samples": selection["evaluation_counts"]["test"],
               "backend": args.backend or "cuda", "chunk-updates": args.chunk_updates if args.chunk_updates is not None else 250,
               "batch-size": 4, "accumulation-steps": 2, "learning-rate": args.learning_rate if args.learning_rate is not None else 3e-5,
               "warmup-steps": 50, "train-timeout-seconds": args.train_timeout if args.train_timeout is not None else 3600}
    if args.max_updates is not None:
        options["max-updates"] = args.max_updates
    if selection.get("generation_file"):
        options["generation-cases"] = selection["generation_file"]
    for key, value in options.items():
        command += ["--" + key, str(value)]
    command += ["--baseline-test"]
    return command


def invoke_controller(command):
    """Same-process delegation preserves the controller's native-child cleanup."""
    controller = Path(command[1])
    sys.path.insert(0, str(controller.parent))
    try:
        spec = importlib.util.spec_from_file_location("niyah_curated_training_entry", controller)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        code = module.main(command[2:])
        if type(code) is not int:
            raise ValueError("Controller did not return an integer exit code")
        return code
    finally:
        sys.path.pop(0)


def publish_intent(path, intent):
    """Reuse the existing engine's atomic, exclusive JSON publication contract."""
    engine_path = Path(argument(intent["command"], "--engine-script")).resolve(strict=True)
    bindings = [b for b in intent["execution_inputs"] if Path(b["path"]).resolve() == engine_path]
    if len(bindings) != 1:
        raise ValueError("Intent lacks the pinned publication helper")
    bound_identity(bindings[0], engine_path)
    spec = importlib.util.spec_from_file_location("niyah_curated_publication", engine_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module.write_json(path, intent)  # replace=False: flushed temporary + exclusive link.


def launch(args):
    export_snapshot = Snapshot.capture(args.export_receipt, max_bytes=32 * 1024 * 1024)
    require_no_export_failure(export_snapshot.path)
    report = verify_export(args.export_receipt)  # Gate before any process or run creation.
    export_snapshot.require_unchanged()
    require_no_export_failure(export_snapshot.path)
    root = args.run_dir.resolve()
    intent_path = root / "curated-launch.json"
    bindings = [export_snapshot.identity, report["curation_verification"]]
    if intent_path.exists():
        if any(getattr(args, name) is not None for name in (
                "controller", "engine_script", "train_binary", "validator_binary", "eval_binary",
                "checkpoint_in", "cursor_in", "backend", "max_updates", "chunk_updates", "learning_rate", "train_timeout")):
            raise ValueError("Resume accepts only --export-receipt and --run-dir; options are frozen")
        intent = strict_json(intent_path.read_text(encoding="utf-8"))
        if intent.get("data_bindings") != bindings:
            raise ValueError("Resume data differs from the frozen launch")
        original = frozen_intent(intent, root, report)
        command = ([sys.executable, intent["controller"], "--run-dir", str(root)]
                   if (root / "config.json").exists() else original)
    else:
        if root.exists() and any(root.iterdir()):
            raise ValueError("New curated run directory must be empty")
        command = new_command(args, report)
        root.mkdir(parents=True, exist_ok=True)
        sources = [identity(Path(__file__).with_name(name)) for name in SOURCE_NAMES]
        intent = {"schema": 1, "data_bindings": bindings, "command": command,
                  "controller": str(args.controller.resolve()), "launcher_sources": sources,
                  "controller_identity": identity(args.controller),
                  "command_sha256": command_hash(command),
                  "execution_inputs": [identity(path) for path in execution_paths(command)],
                  "scope": "Actual native subprocesses; no simulated engine fallback"}
        publish_intent(intent_path, intent)
    invocation = root / ("launcher-" + uuid.uuid4().hex)
    invocation.mkdir()
    code = None
    error_type = None
    try:
        with (invocation / "stdout.log").open("w", encoding="utf-8") as out, (invocation / "stderr.log").open("w", encoding="utf-8") as err:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                # Recheck the recorded identities after intent creation or resume checks.
                # The original export snapshot prevents adopting a rewritten receipt.
                if verify_export(export_snapshot.path) != report:
                    raise ValueError("Export evidence differs at controller launch")
                export_snapshot.require_unchanged()
                require_no_export_failure(export_snapshot.path)
                code = invoke_controller(command)
    except KeyboardInterrupt:
        code, error_type = 130, "KeyboardInterrupt"
        raise
    except SystemExit as exc:
        code = 0 if exc.code is None else int(exc.code) if isinstance(exc.code, int) else 1
        error_type = "SystemExit"
        raise
    except Exception as exc:
        code, error_type = 1, type(exc).__name__
        raise
    finally:
        json_file(invocation / "receipt.json", {"command": [sys.executable, *sys.argv],
                  "delegated_controller_argv": command[1:], "delegation": "same_process_main_call",
                  "exit_code": code,
                  **({"error_type": error_type} if error_type is not None else {}),
                  "collected_count": None, "count_kind": "see_native_controller_state_and_chunk_receipts",
                  "log_file": str(invocation / "stdout.log"), "stderr_file": str(invocation / "stderr.log"),
                  "data_bindings": bindings})
    return code


def parser():
    p = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    p.add_argument("--export-receipt", type=Path, required=True)
    p.add_argument("--run-dir", type=Path, required=True)
    for name in ("controller", "engine-script", "train-binary", "validator-binary", "eval-binary",
                 "checkpoint-in", "cursor-in"):
        p.add_argument("--" + name, type=Path)
    p.add_argument("--backend", choices=("cuda", "cpu"))
    p.add_argument("--max-updates", type=int)
    p.add_argument("--chunk-updates", type=int)
    p.add_argument("--learning-rate", type=float)
    p.add_argument("--train-timeout", type=int)
    return p


def main():
    try:
        return launch(parser().parse_args())
    except KeyboardInterrupt:
        return 130
    except Exception as exc:
        print("CURATED_TRAINING_BLOCKED: " + str(exc), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
