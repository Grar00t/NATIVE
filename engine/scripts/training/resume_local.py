import hashlib, json, os, pathlib, subprocess, time
from datetime import datetime, timezone

INPUT = pathlib.Path(os.environ["NIYAH_INPUT"])  # dataset dir: tok.bin, train.txt, ...
WORK = pathlib.Path(os.environ["NIYAH_WORK"])  # holds niyah_native_cuda_build/ and receipts
BUILD = WORK / "niyah_native_cuda_build"
OUT = WORK / "niyah_training_receipts"
SEP = "\n<|NIYAH_ASSISTANT_V1|>\n"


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
BATCH = 2
ACCUMULATION = 4
CHUNK_UPDATES = 512

receipt_path = OUT / "training-receipt.json"
STATE = json.loads(receipt_path.read_text(encoding="utf-8"))
TOTAL_UPDATES = STATE["target_updates"]

def now():
    return datetime.now(timezone.utc).isoformat()

def sha(path):
    h = hashlib.sha256()
    with pathlib.Path(path).open("rb") as f:
        for buf in iter(lambda: f.read(1 << 20), b""):
            h.update(buf)
    return h.hexdigest()

def receipt():
    STATE["observed_utc"] = now()
    stage = OUT / "training-receipt.json.tmp"
    stage.write_text(json.dumps(STATE, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    stage.replace(receipt_path)
    print("RECEIPT", STATE["status"], STATE["completed_updates"], "/", TOTAL_UPDATES, flush=True)

def execute(name, args, timeout=7200):
    out = OUT / (name + ".stdout")
    err = OUT / (name + ".stderr")
    for log in (out, err):  # logs of a killed attempt: keep as evidence, never overwrite
        if log.exists():
            log.rename(log.with_name(log.name + ".stale-" + str(int(time.time()))))
    print("START", name, now(), flush=True)
    start = time.monotonic()
    with out.open("xb") as stdout, err.open("xb") as stderr:
        proc = subprocess.run([str(x) for x in args], stdin=subprocess.DEVNULL,
                              stdout=stdout, stderr=stderr, cwd=WORK, timeout=timeout)
    STATE["commands"].append({
        "name": name, "exit_code": proc.returncode,
        "duration_sec": round(time.monotonic() - start, 3),
        "stdout_sha256": sha(out), "stderr_sha256": sha(err),
    })
    content = out.read_text(encoding="utf-8", errors="replace")
    message = err.read_text(encoding="utf-8", errors="replace")[-1100:]
    print("DONE", name, proc.returncode, content[-320:], message[-400:], flush=True)
    if proc.returncode != 0:
        raise RuntimeError(name + " failed: " + message)
    return content

def main():
    cli = BUILD / "niyah"
    trainer = BUILD / "niyah-train"
    shard = OUT / "full-train.srd"
    last = STATE["checkpoints"][-1]
    ckpt, cursor = pathlib.Path(last["checkpoint"]), pathlib.Path(last["cursor"])
    step = STATE["completed_updates"]
    chunk_index = len(STATE["checkpoints"])
    recent = [(ckpt, cursor)]
    STATE["status"] = "CUDA_TRAINING_RESUMED"
    receipt()

    while step < TOTAL_UPDATES:
        n = min(CHUNK_UPDATES, TOTAL_UPDATES - step)
        stage_name = "cuda-stage-" + str(chunk_index).zfill(4)
        next_ckpt = OUT / (stage_name + ".ckpt")
        next_cursor = OUT / (stage_name + ".cur")
        args = [
            trainer, "resume", "--tokenizer", INPUT / "tok.bin",
            "--shard", shard, "--checkpoint-in", ckpt, "--cursor-in", cursor,
            "--checkpoint-out", next_ckpt, "--cursor-out", next_cursor,
            "--updates", str(n), "--batch-size", str(BATCH),
            "--accumulation-steps", str(ACCUMULATION),
            "--backend", "cuda", "--progress-details",
        ]
        clear_stale_stage(next_ckpt)
        if next_cursor.exists() and not pathlib.Path(str(next_ckpt) + ".complete").exists():
            print("CLEAR_STALE", next_cursor, flush=True); next_cursor.unlink()
        report = execute(stage_name, args)
        step += n
        assert "backend=cuda" in report and ("optimizer_step=" + str(step)) in report
        STATE["checkpoints"].append({
            "step": step, "checkpoint": str(next_ckpt), "checkpoint_sha256": sha(next_ckpt),
            "cursor": str(next_cursor), "cursor_sha256": sha(next_cursor),
        })
        STATE["completed_updates"] = step
        STATE["status"] = "CUDA_TRAINING_IN_PROGRESS"
        recent.append((ckpt, cursor))
        ckpt, cursor = next_ckpt, next_cursor
        chunk_index += 1
        receipt()
        if len(recent) > 2:
            old_ckpt, old_cursor = recent.pop(0)
            for old in (old_ckpt, old_cursor):
                unlink_pair(old)

    STATE["status"] = "FULL_EPOCH_TRAINING_COMPLETED"
    val_shard = OUT / "heldout16.srd"
    execute("shard-heldout", [cli, "shard", "--tokenizer", INPUT / "tok.bin",
            "--corpus", INPUT / "conversation-holdout16.txt", "--shard-out", val_shard,
            "--sequence-length", "1024", "--record-mode", "blank-line",
            "--response-delimiter", SEP], 600)
    metrics = execute("eval-heldout16", [cli, "eval", "--tokenizer", INPUT / "tok.bin",
            "--checkpoint", ckpt, "--heldout", val_shard, "--format", "shard"], 2400)
    for line in metrics.splitlines():
        if line.startswith(("objective=", "mean_loss=", "perplexity=", "token_count=")):
            STATE.setdefault("heldout_metrics", {})[line.split("=")[0]] = line.split("=")[1]
    receipt()

if __name__ == "__main__":
    _LOCK = acquire_single_writer(OUT)
    main()
