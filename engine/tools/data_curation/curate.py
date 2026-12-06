"""Audit full local dataset files and publish traceable, deduplicated derivatives."""
import argparse
from collections import Counter
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import sqlite3
import sys
import time
import uuid

from quality import canonical, canonical_keys, content_issues, digest, identity
from quality import lower_fields, native_pair, protection_prompts, strict_json, texts
from streams import records, sha256_file
from near import NearIndex


def write_json(path, value):
    """Publish a complete JSON document without exposing a truncated old one."""
    path = Path(path)
    data = json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False)
    temporary = path.with_name("." + path.name + "." + uuid.uuid4().hex + ".tmp")
    try:
        with temporary.open("x", encoding="utf-8", newline="\n") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        try:
            temporary.unlink()
        except FileNotFoundError:
            pass


class Heartbeat:
    """Rate-limited observation only; never an acceptance or completion receipt."""
    def __init__(self, path, files_total, interval=5.0, clock=None):
        self.path = Path(path)
        self.files_total = files_total
        self.interval = interval
        self.clock = clock if clock is not None else time.monotonic
        self.last_write = None

    def publish(self, phase, files_completed, counts, *, source=None, row=None,
                source_counts=None, force=False):
        now = self.clock()
        if not force and self.last_write is not None and now - self.last_write < self.interval:
            return False
        value = {"schema": 1, "operation": "curation_observation", "phase": phase,
                 "updated_utc": datetime.now(timezone.utc).isoformat(),
                 "files_completed": files_completed, "files_total": self.files_total,
                 "completed_file_counts": dict(counts), "acceptance_granted": False}
        if source is not None:
            value["current_source"] = str(source)
        if row is not None:
            value["current_source_row"] = row
        if source_counts is not None:
            value["current_source_counts"] = dict(source_counts)
        write_json(self.path, value)
        self.last_write = now
        return True


def emit(stream, value):
    stream.write(json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + "\n")


def language(record, body):
    declared = str(record.get("language_code", record.get("language", ""))).lower()
    if declared in {"arb", "ars", "ar", "arabic", "standard arabic", "ar-sa"}:
        return "ar"
    content = "\n".join(texts(body))
    ar = len(re.findall(r"[\u0621-\u063a\u0641-\u064a]", content))
    letters = sum(c.isalpha() for c in content)
    return "ar" if ar >= 3 and ar / max(1, letters) >= .25 else "other"


def adapt(record, adapter):
    if adapter == "nemotron_answer_only":
        if record.get("tools") not in (None, []):
            raise ValueError("nemotron_tools_require_adapter")
        messages = record.get("messages")
        if not isinstance(messages, list):
            raise ValueError("invalid_messages")
        result = []
        for message in messages:
            if not isinstance(message, dict) or set(message) - {"role", "content", "reasoning_content"}:
                raise ValueError("nemotron_unknown_message_fields")
            if message.get("reasoning_content") is not None and not isinstance(message["reasoning_content"], str):
                raise ValueError("nemotron_non_string_reasoning")
            result.append({"role": message.get("role"), "content": message.get("content")})
        # This explicit dataset adapter selects the published final answer.
        # Reasoning remains available in the immutable source referenced by row/hash.
        return {"messages": result}
    if adapter == "gsm8k":
        return {"prompt": record["question"], "answer": record["answer"]}
    if adapter == "physics":
        return {"prompt": record["input"], "answer": record["output"]}
    return record


def split_protection(source, record):
    split = str(record.get("split", "")).lower() if isinstance(record, dict) else ""
    if source.get("partition") == "test" or split == "test":
        return 2
    if source.get("partition") == "validation" or split in {"val", "validation", "dev"}:
        return 1
    return 0


def row_license_status(source, record):
    """A source allowlist cannot override a conflicting per-record claim."""
    policy = source.get("license", "unknown")
    claim = record.get("license")
    if claim is None or (isinstance(claim, str) and claim.strip().lower() in {"", "unknown", "unspecified"}):
        return policy, claim, None
    if not isinstance(claim, str):
        return policy, claim, "row_license_requires_review"
    normalize = lambda value: str(value).strip().lower().replace("_", "-")
    issue = "row_license_conflicts_with_source_policy" if normalize(claim) != normalize(policy) else None
    return claim, claim, issue


class Groups:
    def __init__(self):
        self.parent = {}

    def find(self, key):
        self.parent.setdefault(key, key)
        while self.parent[key] != key:
            self.parent[key] = self.parent[self.parent[key]]
            key = self.parent[key]
        return key

    def union(self, first, second):
        first, second = self.find(first), self.find(second)
        self.parent[max(first, second)] = min(first, second)


def index_prompts(db, values, record, protected):
    ids = []
    for value in values:
        try:
            key = digest(identity(value))
        except UnicodeError:
            continue
        lang = language(record, {"text": value})
        # Retain only clean Arabic prompts needed for approximate comparison.
        # Other prompts, including quality failures, retain exact identities.
        text = identity(value) if lang == "ar" and not content_issues(value) else ""
        db.execute("""INSERT INTO prompts(hash,text,protected,language) VALUES(?,?,?,?)
            ON CONFLICT(hash) DO UPDATE SET protected=MAX(protected,excluded.protected),
            text=CASE WHEN text='' THEN excluded.text ELSE text END""", (key, text, protected, lang))
        ids.append(db.execute("SELECT id FROM prompts WHERE hash=?", (key,)).fetchone()[0])
    return list(dict.fromkeys(ids))


def screen_prompts(db, groups, counts, near_log, tick=None):
    """Compare like with like: task prompts, including reference-only holdouts."""
    near = NearIndex(); prompt_groups = Groups()
    for pid, text in db.execute("SELECT id,text FROM prompts WHERE text<>'' ORDER BY id"):
        if tick is not None:
            tick()
        for other, similarity in near.add(pid, text):
            prompt_groups.union(pid, other)
            emit(near_log, {"scope": "prompt", "first_prompt_id": other,
                           "second_prompt_id": pid, "sampled_shingle_jaccard": similarity})
            counts["near_prompt_pairs"] += 1
    protection = {}
    for pid, level in db.execute("SELECT id,protected FROM prompts"):
        if tick is not None:
            tick()
        group = prompt_groups.find(pid)
        protection[group] = max(level, protection.get(group, 0))
    first = {}
    for rid, pid in db.execute("SELECT item_id,prompt_id FROM item_prompts"):
        if tick is not None:
            tick()
        group = prompt_groups.find(pid)
        if group in first:
            groups.union(rid, first[group])
        else:
            first[group] = rid
        db.execute("UPDATE items SET protected=MAX(protected,?) WHERE id=?", (protection[group], rid))
    return near


def audit(config_path, out):
    config_path, out = Path(config_path), Path(out)
    config = strict_json(config_path.read_text(encoding="utf-8-sig"))
    if (not isinstance(config, dict) or not isinstance(config.get("sources"), list)
            or not config["sources"]):
        raise ValueError("Expected nonempty policy.sources")
    for source in config["sources"]:
        if (not isinstance(source, dict)
                or type(source.get("training_allowed", False)) is not bool):
            raise ValueError("Source training_allowed must be a boolean")
        if source.get("scope") == "metadata_only" and source.get("training_allowed") is True:
            raise ValueError("Metadata-only source cannot permit training")
    out.mkdir(parents=True, exist_ok=False)
    write_json(out / "policy.json", config)
    db = sqlite3.connect(out / "index.sqlite")
    db.executescript("""
      PRAGMA journal_mode=WAL;
      CREATE TABLE items(id INTEGER PRIMARY KEY, hash TEXT UNIQUE, prompt TEXT,
        body TEXT, eligible INTEGER, protected INTEGER, source TEXT, row INTEGER,
        language TEXT, license TEXT, synthetic TEXT, issue TEXT, group_id INTEGER,
        conflicting INTEGER DEFAULT 0);
      CREATE INDEX prompt_idx ON items(prompt);
      CREATE TABLE prompts(id INTEGER PRIMARY KEY, hash TEXT UNIQUE, text TEXT,
        protected INTEGER, language TEXT);
      CREATE TABLE item_prompts(item_id INTEGER, prompt_id INTEGER,
        PRIMARY KEY(item_id,prompt_id));
    """)
    counts = Counter(); reports = []; fatal = []
    log = (out / "audit.log").open("w", encoding="utf-8")
    rejects = (out / "quarantine_index.jsonl").open("w", encoding="utf-8")
    occurrences = (out / "source_index.jsonl").open("w", encoding="utf-8")
    groups = Groups(); family_first = {}
    heartbeat = Heartbeat(out / "heartbeat.json", len(config["sources"]))
    started = time.monotonic()
    try:
        heartbeat.publish("starting", len(reports), counts, force=True)
        for source in config["sources"]:
            path = Path(source["path"])
            local = Counter(); info = {"path": str(path), "policy": source}
            heartbeat.publish("hashing_source", len(reports), counts, source=path, force=True)
            try:
                before = path.stat()
                info["bytes"] = before.st_size
                info["sha256"] = sha256_file(path)
                if source.get("scope") == "metadata_only":
                    info["status"] = "excluded_from_language_training"
                    rows = ()
                else:
                    rows = records(path, info)
                for row, obj, error in rows:
                    local["records"] += 1
                    # This runs before either rejection path can continue. Live
                    # counts describe records seen, not completed-file evidence.
                    heartbeat.publish("scanning_source", len(reports), counts,
                                      source=path, row=row, source_counts=local)
                    if error:
                        local["invalid_records"] += 1
                        if split_protection(source, {}):
                            local["protected_prompt_unavailable"] += 1
                        emit(rejects, {"source": str(path), "row": row, "reason": error})
                        continue
                    protected = split_protection(source, obj)
                    prompt_ids = []
                    protection_recorded = False
                    try:
                        fields = lower_fields(obj)  # Adapters must not bypass ambiguous-field checks.
                        if protected:
                            prompt_ids = index_prompts(db, protection_prompts(obj), obj, protected)
                            protection_recorded = True
                            local["protected_prompts_indexed"] += len(prompt_ids)
                            if not prompt_ids:
                                local["protected_prompt_unavailable"] += 1
                            emit(occurrences, {"kind": "heldout_prompt_index", "source": str(path),
                                 "row": row, "prompt_ids": prompt_ids, "partition_protection": protected,
                                 "license": source.get("license", "unknown"), "row_license": fields.get("license"),
                                 "synthetic": source.get("synthetic", "unknown")})
                        body = canonical(adapt(obj, source.get("adapter")))
                        issues = sorted({issue for text in texts(body) for issue in content_issues(text)})
                        effective_license, row_license, license_issue = row_license_status(source, fields)
                        if license_issue:
                            issues.append(license_issue)
                        key, prompt = canonical_keys(body)
                    except (ValueError, TypeError, KeyError, UnicodeError) as exc:
                        if protected and not protection_recorded:
                            local["protected_prompt_unavailable"] += 1
                        local["unsupported_or_invalid"] += 1
                        emit(rejects, {"source": str(path), "row": row, "reason": str(exc)[:180]})
                        continue
                    local["schema_valid"] += 1
                    if issues:
                        local["quality_review"] += 1
                        for issue in issues:
                            local[issue] += 1
                        emit(rejects, {"source": str(path), "row": row, "hash": key, "reasons": issues})
                    eligible = source.get("training_allowed") is True and not issues
                    lang = language(obj, body)
                    serial = json.dumps(body, ensure_ascii=False, separators=(",", ":"))
                    # Keep full clean candidate content; quarantined/reference material
                    # retains source pointers instead of being copied into training.
                    payload = serial if eligible else ""
                    previous = db.execute("SELECT id,eligible FROM items WHERE hash=?", (key,)).fetchone()
                    if previous:
                        rid = previous[0]
                        local["exact_duplicate_records"] += 1
                        db.execute("UPDATE items SET protected=MAX(protected,?),eligible=MAX(eligible,?) WHERE id=?", (protected, int(eligible), rid))
                        if eligible and not previous[1]:
                            db.execute("UPDATE items SET body=?,source=?,row=?,license=?,language=?,synthetic=?,issue='' WHERE id=?", (payload, str(path), row, effective_license, lang, source.get("synthetic", "unknown"), rid))
                    else:
                        rid = db.execute("INSERT INTO items(hash,prompt,body,eligible,protected,source,row,language,license,synthetic,issue) VALUES(?,?,?,?,?,?,?,?,?,?,?)", (key, prompt, payload, int(eligible), protected, str(path), row, lang, effective_license, source.get("synthetic", "unknown"), ",".join(issues))).lastrowid
                        local["unique_records"] += 1
                    groups.find(rid)
                    if eligible:
                        prompt_ids.extend(index_prompts(db, protection_prompts(body), obj, protected))
                    db.executemany("INSERT OR IGNORE INTO item_prompts(item_id,prompt_id) VALUES(?,?)",
                                   [(rid, pid) for pid in prompt_ids])
                    family = obj.get("family_id", obj.get("prompt_group"))
                    if isinstance(family, str) and family:
                        family = (source.get("family_namespace", source.get("dataset", str(path.parent))), family)
                        if family in family_first:
                            groups.union(rid, family_first[family])
                        else:
                            family_first[family] = rid
                    emit(occurrences, {"kind": "record", "hash": key, "source": str(path), "row": row,
                         "license": effective_license, "source_policy_license": source.get("license", "unknown"),
                         "row_license": row_license, "synthetic": source.get("synthetic", "unknown"),
                         "source_record_id": obj.get("uuid", obj.get("id", obj.get("source_row_id"))),
                         "family_id": obj.get("family_id", obj.get("prompt_group")),
                         "adapter": source.get("adapter"), "partition_protection": protected})
                    if row % 10000 == 0:
                        db.commit()
                        print(json.dumps({"file": path.name, "scanned": row}), flush=True)
                after = path.stat()
                if (before.st_size, before.st_mtime_ns) != (after.st_size, after.st_mtime_ns):
                    raise ValueError("input_changed_during_audit")
                info.setdefault("status", "scanned_all_records")
            except Exception as exc:
                info["status"] = "failed_incomplete_scan"
                info["error"] = repr(exc)
                fatal.append({"path": str(path), "error": repr(exc)})
            info["counts"] = dict(local); counts.update(local); reports.append(info)
            db.commit(); emit(log, info); log.flush()
            write_json(out / "progress.json", {"files_completed": len(reports), "files_total": len(config["sources"]), "counts": dict(counts), "fatal_errors": fatal})
            heartbeat.publish("file_finished", len(reports), counts, source=path, force=True)
            print(json.dumps({"file_complete": str(path), "counts": dict(local)}), flush=True)
        # Prompt conflicts are review candidates, not automatic corrections.
        db.execute("UPDATE items SET conflicting=1 WHERE prompt IN (SELECT prompt FROM items GROUP BY prompt HAVING COUNT(*)>1)")
        for prompt, ids in db.execute("SELECT prompt,group_concat(id) FROM items GROUP BY prompt HAVING COUNT(*)>1"):
            values = [int(x) for x in ids.split(",")]
            for other in values[1:]:
                groups.union(values[0], other)
        near = NearIndex()
        heartbeat.publish("matching_prompts", len(reports), counts, force=True)
        with (out / "near_duplicates.jsonl").open("w", encoding="utf-8") as near_log:
            prompt_near = screen_prompts(db, groups, counts, near_log,
                tick=lambda: heartbeat.publish("matching_prompts", len(reports), counts))
            for rid, body in db.execute("SELECT id,body FROM items WHERE eligible=1 AND language='ar' ORDER BY id"):
                heartbeat.publish("matching_records", len(reports), counts)
                for other, similarity in near.add(rid, "\n".join(texts(json.loads(body)))):
                    groups.union(rid, other)
                    emit(near_log, {"scope": "full_record", "first_id": other, "second_id": rid, "sampled_shingle_jaccard": similarity})
                    counts["near_pairs"] += 1
        for rid, in db.execute("SELECT id FROM items").fetchall():
            heartbeat.publish("assigning_groups", len(reports), counts)
            db.execute("UPDATE items SET group_id=? WHERE id=?", (groups.find(rid), rid))
        db.commit()
        protected_groups = dict(db.execute("SELECT group_id,MAX(protected) FROM items GROUP BY group_id"))
        group_hashes = dict(db.execute("SELECT group_id,MIN(hash) FROM items GROUP BY group_id"))
        outputs = {name: (out / (name + ".jsonl")).open("w", encoding="utf-8") for name in ("merged", "train", "validation", "test", "reference_index", "native_candidates")}
        output_counts = Counter(); native_exclusions = Counter()
        try:
            for row in db.execute("SELECT id,hash,body,eligible,source,row,language,license,synthetic,issue,group_id,conflicting FROM items ORDER BY hash"):
                heartbeat.publish("exporting_records", len(reports), counts)
                rid, key, serial, allowed, source, line, lang, license_name, synthetic, issue, group, conflicting = row
                metadata = {"id": key, "source": source, "source_row": line, "language": lang, "license": license_name, "synthetic": synthetic, "group": group_hashes[group], "conflicting_prompt": bool(conflicting)}
                if not allowed or issue or conflicting:
                    emit(outputs["reference_index"], {**metadata, "reason": issue or ("prompt_answer_conflict_review" if conflicting else "source_policy_reference_only")})
                    output_counts["reference_index"] += 1
                    continue
                body = json.loads(serial)
                protected = protected_groups[group]
                bucket = int(group_hashes[group][:8], 16) % 100
                partition = "test" if protected == 2 else "validation" if protected == 1 else "test" if bucket < 5 else "validation" if bucket < 10 else "train"
                item = {**body, "_meta": {**metadata, "partition": partition}}
                emit(outputs["merged"], item); emit(outputs[partition], item)
                output_counts["merged"] += 1; output_counts[partition] += 1
                pair, reason = native_pair(body)
                if lang != "ar":
                    native_exclusions["not_arabic"] += 1
                elif reason:
                    native_exclusions[reason] += 1
                else:
                    emit(outputs["native_candidates"], {**pair, "_meta": {**metadata, "partition": partition}})
                    output_counts["native_candidates"] += 1
        finally:
            for stream in outputs.values():
                stream.close()
        for stream in (log, rejects, occurrences):
            stream.flush()
        heartbeat.publish("finalizing", len(reports), counts, force=True)
        receipt = {"command": [sys.executable, *sys.argv], "exit_code": 1 if fatal else 0,
                   "collected_count": counts["records"], "log_file": str(out / "audit.log"),
                   "created_utc": datetime.now(timezone.utc).isoformat(), "duration_seconds": round(time.monotonic() - started, 3),
                   "source_count": len(reports), "input_counts": dict(counts), "output_counts": dict(output_counts),
                   "native_exclusions_before_token_count": dict(native_exclusions), "fatal_errors": fatal,
                   "near_duplicate_scope": "eligible Arabic full records plus clean Arabic task prompts from eligible and protected sources; 32-value MinHash over at most256evenlydistributed5-token shingles; Jaccard>=0.90; equal numeric sequences; approximate, not exhaustive",
                   "exact_heldout_scope": "available task prompts independent of SFT schema and answer; NFC/newline only, all languages; unavailable prompts counted",
                   "near_candidate_limit_hits": near.candidate_limit_hits + prompt_near.candidate_limit_hits,
                   "near_comparisons": near.comparisons + prompt_near.comparisons,
                   "semantic_correctness_verified": False, "licenses": "source-specific policy; preserved in every record",
                   "outputs": {p.name: {"bytes": p.stat().st_size, "sha256": sha256_file(p)} for p in out.glob("*.jsonl")},
                   "files": reports}
        # Close the writer (including WAL/SHM cleanup) before publishing the
        # final receipt. A close failure must not leave a success receipt.
        for stream in (log, rejects, occurrences):
            stream.close()
        db.close()
        db = None
        write_json(out / "receipt.json", receipt)
        print(json.dumps({k: v for k, v in receipt.items() if k not in {"files", "outputs"}}), flush=True)
        return receipt
    finally:
        for stream in (log, rejects, occurrences):
            stream.close()
        if db is not None:
            db.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--policy", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    result = audit(args.policy, args.output)
    return result["exit_code"]


if __name__ == "__main__":
    raise SystemExit(main())
