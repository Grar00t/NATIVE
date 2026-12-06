"""Select complete native SFT records without changing their text or split groups."""
from collections import Counter
import json
from pathlib import Path
import re
import struct

from quality import content_issues, native_pair, strict_json
from streams import sha256_file


def load_candidates(path, curator_receipt):
    path, receipt_path = Path(path), Path(curator_receipt)
    receipt = strict_json(receipt_path.read_text(encoding="utf-8-sig"))
    binding = receipt.get("outputs", {}).get(path.name, {})
    if (receipt.get("exit_code") != 0 or receipt.get("fatal_errors")
            or binding.get("sha256") != sha256_file(path)
            or binding.get("bytes") != path.stat().st_size):
        raise ValueError("Candidate file lacks a successful, matching curator receipt")
    rows, seen, groups = [], set(), {}
    with path.open(encoding="utf-8-sig", newline="") as source:
        for line in source:
            row = strict_json(line)
            meta = row.get("_meta", {})
            for key in ("id", "group"):
                if not re.fullmatch("[0-9a-f]{64}", meta.get(key, "")):
                    raise ValueError("Missing candidate identity or group")
            if meta["id"] in seen:
                raise ValueError("Duplicate candidate identity")
            seen.add(meta["id"])
            split = meta.get("partition")
            if split not in {"train", "validation", "test"}:
                raise ValueError("Invalid candidate partition")
            if groups.setdefault(meta["group"], split) != split:
                raise ValueError("A duplicate/source group crosses partitions")
            if meta.get("language") != "ar" or meta.get("conflicting_prompt"):
                raise ValueError("Candidate is outside the reviewed Arabic scope")
            for key in ("prompt", "answer"):
                if content_issues(row.get(key)):
                    raise ValueError("Candidate content failed quality checks")
            body = {"messages": [{"role": "user", "content": row["prompt"]},
                                 {"role": "assistant", "content": row["answer"]}]}
            pair, issue = native_pair(body)
            if issue or pair is None:
                raise ValueError("Candidate cannot be represented without text changes")
            rows.append(row)
    if not rows or len(rows) != receipt.get("output_counts", {}).get("native_candidates"):
        raise ValueError("Candidate count differs from the curator receipt")
    return rows


def framed_bytes(row):
    prompt = ("س: " + row["prompt"] + "\nج: ").encode("utf-8", errors="strict")
    answer = row["answer"].encode("utf-8", errors="strict")
    if not prompt or not answer or max(len(prompt), len(answer)) > 16 * 1024 * 1024:
        raise ValueError("Record exceeds native audit framing limits")
    return prompt, answer


def write_frame(rows, path):
    with Path(path).open("xb") as output:
        output.write(b"NIYTOK1\n")
        for row in rows:
            prompt, answer = framed_bytes(row)
            output.write(struct.pack("<II", len(prompt), len(answer)))
            output.write(prompt)
            output.write(answer)


def measurements(rows, stdout_path, stderr_path, context, tokenizer_identity):
    summary = strict_json(Path(stderr_path).read_text(encoding="utf-8").strip())
    if (summary.get("status") != "passed" or summary.get("records") != len(rows)
            or summary.get("context_length") != context
            or summary.get("tokenizer_identity") != tokenizer_identity):
        raise ValueError("Native tokenizer audit summary mismatch")
    measured = []
    with Path(stdout_path).open(encoding="utf-8") as output:
        for index, line in enumerate(output):
            if index >= len(rows):
                raise ValueError("Native tokenizer emitted extra records")
            item = strict_json(line)
            prompt, answer = framed_bytes(rows[index])
            for key in ("index", "prompt_bytes", "response_bytes", "prompt_tokens",
                        "response_tokens", "tokens_with_bos_eos", "transitions",
                        "loss_start", "supervised_targets"):
                if type(item.get(key)) is not int or item[key] < 0:
                    raise ValueError("Invalid native tokenizer count: " + key)
            pt, at = item["prompt_tokens"], item["response_tokens"]
            expected = {"index": index, "prompt_bytes": len(prompt), "response_bytes": len(answer),
                        "transitions": pt + at + 1, "tokens_with_bos_eos": pt + at + 2,
                        "loss_start": pt, "supervised_targets": at + 1}
            if not pt or not at or any(item[k] != v for k, v in expected.items()):
                raise ValueError("Native tokenizer record contract mismatch")
            if (item.get("roundtrip") is not True or item.get("shard_contract") is not True
                    or type(item.get("fits_context")) is not bool
                    or item["fits_context"] != (pt + at + 1 <= context)):
                raise ValueError("Native tokenizer roundtrip/context contract mismatch")
            measured.append(item)
    if len(measured) != len(rows):
        raise ValueError("Native tokenizer emitted an incomplete stream")
    return measured


def select(rows, measured, effective_batch=8, eval_limit=64, generation_limit=16):
    if effective_batch <= 0 or eval_limit <= 0 or generation_limit <= 0 or len(rows) != len(measured):
        raise ValueError("Invalid selection geometry")
    pools = {name: [] for name in ("train", "validation", "test")}
    excluded = []
    for row, count in zip(rows, measured):
        item = {**row, "_meta": {**row["_meta"], "native_tokens": count}}
        if not count["fits_context"]:
            excluded.append({"id": row["_meta"]["id"], "source": row["_meta"]["source"],
                             "source_row": row["_meta"]["source_row"],
                             "reason": "complete_record_exceeds_native_context", "native_tokens": count})
        else:
            pools[row["_meta"]["partition"]].append(item)
    for name in pools:
        pools[name].sort(key=lambda row: row["_meta"]["id"])
    # Move complete singleton groups before freezing the experiment. No repeated
    # records are added merely to fill the final batch; no heldout enters training.
    group_sizes = Counter(row["_meta"]["group"] for row in rows)
    remainder = len(pools["train"]) % effective_batch
    move = [row for row in reversed(pools["train"])
            if group_sizes[row["_meta"]["group"]] == 1][:remainder]
    if len(move) != remainder:
        raise ValueError("Cannot form complete batches without splitting a source group")
    moved = {row["_meta"]["id"] for row in move}
    pools["train"] = [row for row in pools["train"] if row["_meta"]["id"] not in moved]
    for row in move:
        row["_meta"].update(partition="validation", original_partition="train",
                            split_adjustment="whole_singleton_group_for_complete_train_batches")
        pools["validation"].append(row)
    for name in pools:
        pools[name].sort(key=lambda row: row["_meta"]["id"])
        if not pools[name]:
            raise ValueError("No complete eligible records for split: " + name)
    evaluation = {name: pools[name][:eval_limit] for name in ("validation", "test")}
    generation = [row for row in evaluation["test"]
                  if row["_meta"]["native_tokens"]["response_tokens"] <= 64
                  and row["_meta"]["native_tokens"]["prompt_tokens"] <= 128][:generation_limit]
    stats = {"pool_counts": {k: len(v) for k, v in pools.items()},
             "evaluation_counts": {k: len(v) for k, v in evaluation.items()},
             "generation_count": len(generation), "effective_batch": effective_batch,
             "fullpass_updates": len(pools["train"]) // effective_batch,
             "moved_train_ids_to_validation": sorted(moved),
             "over_context_count": len(excluded), "text_truncated": False,
             "train_source_counts": dict(Counter(r["_meta"]["source"] for r in pools["train"])),
             "train_origin_counts": dict(Counter(r["_meta"]["synthetic"] for r in pools["train"]))}
    return pools, evaluation, generation, excluded, stats
