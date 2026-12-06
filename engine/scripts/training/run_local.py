"""NIYAH native C11/CUDA full-epoch, Kaggle GPU, evidence-first.
The first run initializes NIYAH model weights; later chunks resume optimizer
and dataset cursor. The validation/test splits are NEVER used for training.
No Qwen, Gemma, external checkpoints or hard-coded inference responses.
"""
import hashlib, json, os, pathlib, shutil, subprocess, sys, time, zipfile
from datetime import datetime, timezone

INPUT = pathlib.Path(os.environ["NIYAH_INPUT"])  # dataset dir: tok.bin, train.txt, ...
WORK = pathlib.Path(os.environ["NIYAH_WORK"])  # holds niyah_native_cuda_build/ and receipts
SOURCE = WORK / "niyah_native_sources"
BUILD = WORK / "niyah_native_cuda_build"
OUT = WORK / "niyah_training_receipts"
OUT.mkdir(exist_ok=True)


# --- single-writer guard ----------------------------------------------------
# niyah-train publishes each stage as an atomic {ckpt, cur, .pending, .complete}
# set. A second orchestrator on the same OUT directory races for the same stage
# names; the loser fails with error_stage=pair_publication
# status=NIYAH_ERR_INVALID_ARGUMENT. Hold an exclusive lock for the whole run
# and refuse to start while any trainer is already writing into OUT.
import fcntl, os

def _live_trainers(out_dir):
    me, hits = os.getpid(), []
    for pid in os.listdir("/proc"):
        if not pid.isdigit() or int(pid) == me:
            continue
        try:
            argv = pathlib.Path("/proc", pid, "cmdline").read_bytes().split(b"\0")
        except OSError:
            continue
        if argv and argv[0].endswith(b"niyah-train") and any(str(out_dir).encode() in a for a in argv):
            hits.append(int(pid))
    return hits

def acquire_single_writer(out_dir):
    lock = open(pathlib.Path(out_dir) / ".orchestrator.lock", "a+")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        raise SystemExit("REFUSED: another orchestrator holds " + str(out_dir) + "/.orchestrator.lock")
    busy = _live_trainers(out_dir)
    if busy:
        raise SystemExit("REFUSED: niyah-train already writing to " + str(out_dir) + " pids=" + str(busy))
    lock.seek(0); lock.truncate(); lock.write(str(os.getpid()) + "\n"); lock.flush()
    return lock  # keep referenced for process lifetime

def clear_stale_stage(ckpt):
    """Remove sidecars of a stage that never completed (killed run). Only safe
    under the single-writer lock with no live trainer, which the caller holds."""
    ckpt = pathlib.Path(ckpt)
    pending, complete = pathlib.Path(str(ckpt) + ".pending"), pathlib.Path(str(ckpt) + ".complete")
    if pending.exists() and not complete.exists():
        for item in (pending, ckpt):
            if item.exists():
                print("CLEAR_STALE", item, flush=True)
                item.unlink()

def unlink_pair(path):
    if path is None:
        return
    base = pathlib.Path(path)
    for item in (base, pathlib.Path(str(base) + ".pending"), pathlib.Path(str(base) + ".complete")):
        if item.exists():
            item.unlink()
# ---------------------------------------------------------------------------
SEP = "\n<|NIYAH_ASSISTANT_V1|>\n"
AUGMENT_REPEATS = 8
BATCH = 2
ACCUMULATION = 4
EFFECTIVE_BATCH = BATCH * ACCUMULATION
ORIGINAL_SAMPLES = 180000
AUGMENT_SAMPLES = 1280 * AUGMENT_REPEATS
TOTAL_SAMPLES = ORIGINAL_SAMPLES + AUGMENT_SAMPLES
TOTAL_UPDATES = TOTAL_SAMPLES // EFFECTIVE_BATCH
CHUNK_UPDATES = 512
WORK_LIMIT_SECONDS = 365 * 24 * 3600
STATE = {
    "schema": "niyah-native-cuda-full-epoch-v1",
    "status": "INITIALIZING",
    "started_utc": datetime.now(timezone.utc).isoformat(),
    "backend": "CUDA",
    "input_id": "casper403/niyah-native-200k-private-20261121",
    "training_records_original": ORIGINAL_SAMPLES,
    "training_records_dialogue_replay": AUGMENT_SAMPLES,
    "heldout_validation_records": 10000,
    "heldout_test_records": 10000,
    "effective_batch": EFFECTIVE_BATCH,
    "target_updates": TOTAL_UPDATES,
    "completed_updates": 0,
    "model": {"vocab": 4000, "embedding": 512, "layers": 6,
              "heads": 8, "kv_heads": 4, "ffn": 1536, "context": 1024},
    "checkpoints": [],
    "commands": [],
    "cloud_runtime_verified": False,
}
EXPECTED_HASHES = {
    "train.txt": "d2a919a2b3fe527a545c89830d932a79d3482619f20b39d5b7465d3ae1d64333",
    "validation.txt": "f358301ef02e448faad12c1933dc2474d81e8f996942474327153ba0b12056a8",
    "test.txt": "8218c91d2ec10d8c6a6b27e9de59193d61a26db8473151dd1651619fd69ec70c",
    "tok.bin": "b21c9264d80ae2b2f941a28a3f9f3d039631f5fadc29803e44d20a58c31e530e",
    "conversation-replay1280.txt": "321cefaf7f8e4712933bf82ef71cd6d8d03b833488781042f4c9bc4c1d19cf5e",
    "conversation-holdout16.txt": "548ded5371f55aa0f23ab4d3d87186288a5eaeb0b3867bdd166a5b37c80e27ce",
}

def now():
    return datetime.now(timezone.utc).isoformat()

def sha(path):
    h = hashlib.sha256()
    with pathlib.Path(path).open("rb") as f:
        for buf in iter(lambda: f.read(1 << 20), b""):
            h.update(buf)
    return h.hexdigest()

def check(condition, message):
    if not condition:
        raise RuntimeError(message)

def receipt():
    STATE["observed_utc"] = now()
    path = OUT / "training-receipt.json"
    stage = OUT / "training-receipt.json.tmp"
    stage.write_text(json.dumps(STATE, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    stage.replace(path)
    print("RECEIPT", STATE["status"], STATE["completed_updates"],
          "/", STATE["target_updates"], flush=True)

def execute(name, args, timeout=3600):
    out = OUT / (name + ".stdout")
    err = OUT / (name + ".stderr")
    check(not out.exists() and not err.exists(), "refuse overwrite job logs " + name)
    print("START", name, now(), flush=True)
    start = time.monotonic()
    with out.open("xb") as stdout, err.open("xb") as stderr:
        try:
            proc = subprocess.run(
                [str(x) for x in args], stdin=subprocess.DEVNULL,
                stdout=stdout, stderr=stderr, cwd=WORK, timeout=timeout)
            result = proc.returncode
        except subprocess.TimeoutExpired:
            raise RuntimeError(name + " TIMEOUT; inspect last saved checkpoint")
    entry = {"name": name, "exit_code": result,
             "duration_sec": round(time.monotonic() - start, 3),
             "stdout_sha256": sha(out), "stderr_sha256": sha(err)}
    STATE["commands"].append(entry)
    message = err.read_text(encoding="utf-8", errors="replace")[-1100:]
    content = out.read_text(encoding="utf-8", errors="replace")
    print("DONE", name, result, content[-320:], message[-400:], flush=True)
    check(result == 0, name + " failed; " + message)
    return content

def get_compute_arch():
    output = execute(
        "nvidia-smi", ["nvidia-smi", "--query-gpu=name,compute_cap",
                       "--format=csv,noheader"], timeout=90)
    line = output.strip().splitlines()[0]
    name, capability = [x.strip() for x in line.split(",")[:2]]
    major_minor = capability.split(".")
    check(len(major_minor) == 2 and all(x.isdigit() for x in major_minor),
          "GPU compute capability cannot be read")
    sm = "".join(major_minor)
    check(sm in ("60", "70", "75", "80", "86", "89", "90", "100", "120"), "unsupported GPU: " + sm)
    STATE["gpu_name"] = name
    STATE["compute_capability"] = capability
    return sm

def prepare_corpus():
    train = INPUT / "train.txt"
    augment = INPUT / "conversation-replay1280.txt"
    merged = OUT / "train-190240.txt"
    with merged.open("xb") as dest:
        original_bytes = train.read_bytes()
        aug_bytes = augment.read_bytes()
        check(original_bytes.endswith(b"\n\n"), "unexpected train record format")
        check(aug_bytes.endswith(b"\n\n"), "unexpected augmented record format")
        check(original_bytes.count(SEP.encode()) == ORIGINAL_SAMPLES,
              "original SFT record count mismatch")
        check(aug_bytes.count(SEP.encode()) == 1280, "augmented SFT record count mismatch")
        dest.write(original_bytes)
        for _ in range(AUGMENT_REPEATS):
            dest.write(aug_bytes)
    check(TOTAL_SAMPLES % EFFECTIVE_BATCH == 0, "effective batch not full epoch")
    STATE["merged_training_records"] = TOTAL_SAMPLES
    STATE["merged_train_sha256"] = sha(merged)
    receipt()
    return merged

def eval_end(cli, ckpt):
    validation = INPUT / "conversation-holdout16.txt"
    shard = OUT / "heldout16.srd"
    execute("shard-heldout", [cli, "shard", "--tokenizer", INPUT / "tok.bin",
            "--corpus", validation, "--shard-out", shard,
            "--sequence-length", "1024", "--record-mode", "blank-line",
            "--response-delimiter", SEP], 600)
    metrics = execute("eval-heldout16", [cli, "eval", "--tokenizer", INPUT / "tok.bin",
            "--checkpoint", ckpt, "--heldout", shard, "--format", "shard"], 2400)
    for line in metrics.splitlines():
        if line.startswith(("objective=", "mean_loss=", "perplexity=", "token_count=")):
            STATE.setdefault("heldout_metrics", {})[line.split("=")[0]] = line.split("=")[1]
    # Greedy real generation, without a lookup table or substituted model.
    for key, question in enumerate(("مرحبا", "ما حاصل 2+2؟", "hello", "你好")):
        args = [cli, "run", "--tokenizer", INPUT / "tok.bin",
                "--checkpoint", ckpt, "--prompt", question,
                "--prompt-prefix", "س: ", "--prompt-suffix", SEP,
                "--max-new-tokens", "48", "--temperature", "0",
                "--seed", "1", "--backend", "cpu", "--utf8-output", "strict"]
        try:
            output = execute("inference-" + str(key), args, 300)
            STATE.setdefault("generated", []).append(
                {"prompt": question, "output": output, "exit": 0})
        except RuntimeError as exc:
            STATE.setdefault("generated", []).append(
                {"prompt": question, "exit": 1, "error": str(exc)})
    receipt()

def main():
    global INPUT
    # Do not assume a private dataset is mounted immediately or at one layout.
    for attempt in range(10):
        if INPUT.is_dir():
            break
        time.sleep(2)
    if not INPUT.is_dir():
        base = pathlib.Path("/kaggle/input")
        STATE["input_root_present"] = base.is_dir()
        if base.is_dir():
            STATE["input_root_directories"] = sorted(
                p.name for p in base.iterdir() if p.is_dir())[:40]
            for candidate in base.glob("**/tok.bin"):
                root = candidate.parent
                if all((root / name).is_file() for name in
                       ("train.txt", "validation.txt", "test.txt",
                        "conversation-replay1280.txt")):
                    INPUT = root
                    break
    STATE["resolved_input_path"] = str(INPUT)
    check(INPUT.is_dir(), "PRIVATE_DATASET_MISSING; inspect input_root_directories in receipt")
    for name, expected in EXPECTED_HASHES.items():
        path = INPUT / name
        check(path.is_file(), "MISSING_INPUT " + name)
        check(sha(path) == expected, "HASH_MISMATCH " + name)
    check(shutil.which("cmake") is not None, "CMAKE_NOT_INSTALLED")
    check(shutil.which("nvcc") is not None or
          pathlib.Path("/usr/local/cuda/bin/nvcc").is_file(),
          "CUDA_COMPILER_NOT_AVAILABLE_NO_CPU_FALLBACK")
    STATE["status"] = "INPUTS_VERIFIED"
    receipt()
    sm = get_compute_arch()
    # Kaggle automatically expands uploaded ZIP files into input subdirectories.
    source_dir = INPUT / "niyah-c11-cuda-source"
    source_zip = INPUT / "niyah-c11-cuda-source.zip"
    if source_dir.is_dir():
        shutil.copytree(source_dir, SOURCE)
        STATE["source_layout"] = "kaggle_extracted_directory"
    elif source_zip.is_file():
        with zipfile.ZipFile(source_zip) as z:
            check(z.testzip() is None, "SOURCE_ZIP_CORRUPTED")
            z.extractall(SOURCE)
        STATE["source_layout"] = "original_zip"
    else:
        raise RuntimeError("NATIVE_SOURCE_MISSING_IN_KAGGLE_INPUT")
    for required in ("CMakeLists.txt", "LICENSE", "README.md", "phalanx_gate.cu"):
        check((SOURCE / required).is_file(), "NATIVE_SOURCE_INCOMPLETE: " + required)
    execute("cmake-configure", ["cmake", "-S", SOURCE, "-B", BUILD,
            "-DNIYAH_BUILD_TESTS=OFF", "-DNIYAH_ENABLE_CUDA=ON",
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CUDA_ARCHITECTURES=" + sm], 900)
    execute("cmake-build", ["cmake", "--build", BUILD, "--target", "niyah_cli",
            "niyah_train", "-j", "2"], 1800)
    cli, trainer = BUILD / "niyah", BUILD / "niyah-train"
    check(cli.is_file() and trainer.is_file(), "NATIVE_CUDA_BUILD_OUTPUT_MISSING")
    STATE["status"] = "CUDA_BINARY_BUILT"
    receipt()
    corpus = prepare_corpus()
    shard = OUT / "full-train.srd"
    output = execute("native-shard-190240", [cli, "shard",
            "--tokenizer", INPUT / "tok.bin", "--corpus", corpus,
            "--shard-out", shard, "--sequence-length", "1024",
            "--record-mode", "blank-line", "--response-delimiter", SEP], 3600)
    check(shard.is_file(), "TRAINING_SHARD_NOT_PUBLISHED")
    check("samples=190240" in output, "SHARD_COUNT_NOT_190240")
    STATE["status"] = "CUDA_TRAINING_STARTING"
    receipt()

    begin_training = time.monotonic()
    ckpt, cursor = None, None
    step = 0
    chunk_index = 0
    recent = []
    while step < TOTAL_UPDATES:
        if step != 0 and time.monotonic() - begin_training > WORK_LIMIT_SECONDS:
            STATE["status"] = "PARTIAL_TIME_BUDGET_CHECKPOINT_SAVED"
            break
        n = min(64 if step == 0 else CHUNK_UPDATES, TOTAL_UPDATES - step)
        stage_name = "cuda-stage-" + str(chunk_index).zfill(4)
        next_ckpt = OUT / (stage_name + ".ckpt")
        next_cursor = OUT / (stage_name + ".cur")
        if step == 0:
            args = [trainer, "new", "--tokenizer", INPUT / "tok.bin",
                "--shard", shard, "--checkpoint-out", next_ckpt,
                "--cursor-out", next_cursor, "--updates", str(n),
                "--batch-size", str(BATCH), "--accumulation-steps", str(ACCUMULATION),
                "--model-seed", "42", "--data-seed", "20261121",
                "--context-length", "1024", "--embedding-dim", "512",
                "--layers", "6", "--heads", "8", "--kv-heads", "4",
                "--ffn-hidden-dim", "1536", "--rms-norm-eps", "0.00001",
                "--tie-word-embeddings", "1",
                "--learning-rate", "0.0001", "--beta1", "0.9", "--beta2", "0.999",
                "--epsilon", "0.00000001", "--weight-decay", "0.01",
                "--max-grad-norm", "1", "--warmup-steps", "64",
                "--backend", "cuda", "--progress-details"]
        else:
            args = [trainer, "resume", "--tokenizer", INPUT / "tok.bin",
                "--shard", shard, "--checkpoint-in", ckpt, "--cursor-in", cursor,
                "--checkpoint-out", next_ckpt, "--cursor-out", next_cursor,
                "--updates", str(n), "--batch-size", str(BATCH),
                "--accumulation-steps", str(ACCUMULATION),
                "--backend", "cuda", "--progress-details"]
        report = execute(stage_name, args, timeout=7200)
        step += n
        check("backend=cuda" in report and
              ("optimizer_step=" + str(step)) in report,
              "TRAINING_STEP_MISMATCH " + stage_name)
        check(next_ckpt.is_file() and next_cursor.is_file(),
              "MISSING_CHECKPOINT_PAIR " + stage_name)
        pair = {
            "step": step, "checkpoint": str(next_ckpt),
            "checkpoint_sha256": sha(next_ckpt),
            "cursor": str(next_cursor),
            "cursor_sha256": sha(next_cursor),
        }
        STATE["checkpoints"].append(pair)
        STATE["completed_updates"] = step
        STATE["cloud_runtime_verified"] = True
        STATE["status"] = "CUDA_TRAINING_IN_PROGRESS"
        recent.append((ckpt, cursor))
        ckpt, cursor = next_ckpt, next_cursor
        chunk_index += 1
        receipt()
        # Keep the most recent resume pair. Delete only temporary Kaggle
        # intermediate snapshots, never any local Niyah.Engine source/weights.
        if len(recent) > 2:
            old_ckpt, old_cursor = recent.pop(0)
            for old in (old_ckpt, old_cursor):
                if old is not None:
                    candidate = pathlib.Path(old)
                    for item in [candidate, pathlib.Path(str(candidate) + ".complete"),
                                 pathlib.Path(str(candidate) + ".pending")]:
                        if item.exists():
                            item.unlink()
    check(ckpt is not None, "NO_NATIVE_CHECKPOINT_GENERATED")
    STATE["latest_pair"] = {
        "checkpoint": str(ckpt), "checkpoint_sha256": sha(ckpt),
        "cursor": str(cursor), "cursor_sha256": sha(cursor),
        "completed_updates": step,
    }
    if step == TOTAL_UPDATES:
        STATE["status"] = "FULL_EPOCH_TRAINING_COMPLETED"
        eval_end(cli, ckpt)
    receipt()

_LOCK = acquire_single_writer(OUT)
try:
    main()
except Exception as exc:
    STATE["status"] = "FAILED"
    STATE["error"] = str(exc)
    receipt()
    print("NIYAH_KAGGLE_ERROR", str(exc), flush=True)
    raise
