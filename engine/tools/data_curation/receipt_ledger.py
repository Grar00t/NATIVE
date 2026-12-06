"""Reconcile curation source/quarantine ledgers without rereading source corpora."""
from collections import Counter
import json
from pathlib import Path

from receipt_contract import (BASE_COUNTS, QUALITY_FLAGS, integer, normalized_license,
                              path_key, require, sha_value, stable_id)


class Ledger:
    def __init__(self, db, sources, files, guard):
        self.db, self.sources, self.files, self.guard = db, sources, files, guard
        self.paths = {path_key(s["path"]): i for i, s in enumerate(sources)}
        require(len(self.paths) == len(sources), "Policy has duplicate source paths")
        self.observed = [Counter() for _ in sources]
        self.multiple_flags = 0
        db.executescript("""
          PRAGMA journal_mode=OFF;
          PRAGMA synchronous=OFF;
          PRAGMA temp_store=FILE;
          PRAGMA cache_size=-32768;
          CREATE TABLE hashes(n INTEGER PRIMARY KEY, hash TEXT NOT NULL UNIQUE);
          CREATE TABLE origins(sid INTEGER, row INTEGER, rid INTEGER,
            license TEXT, synthetic TEXT, protection INTEGER, license_issue INTEGER,
            PRIMARY KEY(sid,row)) WITHOUT ROWID;
          CREATE INDEX origins_identity ON origins(rid);
          CREATE TABLE heldouts(sid INTEGER, row INTEGER, prompts INTEGER,
            protection INTEGER, PRIMARY KEY(sid,row)) WITHOUT ROWID;
          CREATE TABLE heldout_ids(sid INTEGER, row INTEGER, pid INTEGER,
            PRIMARY KEY(sid,row,pid)) WITHOUT ROWID;
          CREATE INDEX heldout_prompt_ids ON heldout_ids(pid);
          CREATE TABLE quarantine(sid INTEGER, row INTEGER, kind TEXT, issues TEXT,
            PRIMARY KEY(sid,row)) WITHOUT ROWID;
          CREATE TABLE families(family TEXT, rid INTEGER, PRIMARY KEY(family,rid)) WITHOUT ROWID;
          CREATE TABLE emitted(rid INTEGER PRIMARY KEY, gid INTEGER, partition TEXT,
            record_hash TEXT, native INTEGER, prompt TEXT, split_seen INTEGER DEFAULT 0,
            native_seen INTEGER DEFAULT 0);
          CREATE INDEX emitted_group ON emitted(gid);
          CREATE UNIQUE INDEX emitted_prompt ON emitted(prompt) WHERE prompt IS NOT NULL;
        """)

    def location(self, row, row_key="row"):
        key = path_key(row.get("source"))
        require(key in self.paths, "Ledger references a source outside the policy")
        sid = self.paths[key]
        number = integer(row.get(row_key), "source row", 1)
        maximum = self.files[sid]["counts"].get("records", 0)
        require(number <= maximum and self.sources[sid]["scope"] == "record_audit",
                "Ledger row exceeds the completed source scan")
        return sid, number

    def rid(self, key):
        sha_value(key, "record id")
        found = self.db.execute("SELECT n FROM hashes WHERE hash=?", (key,)).fetchone()
        require(found is not None, "Record lacks a source-index identity")
        return found[0]

    def source_index(self, rows):
        previous = (-1, -1, -1)
        for row in rows:
            self.guard.inspect(row, "source_index")
            sid, number = self.location(row)
            source, counts = self.sources[sid], self.observed[sid]
            kind = row.get("kind")
            require(kind in {"record", "heldout_prompt_index"}, "Unknown source-index event")
            current = (sid, number, int(kind == "record"))
            require(current > previous, "Source-index order or row uniqueness differs")
            previous = current
            protection = integer(row.get("partition_protection"), "partition protection")
            require(protection in (0, 1, 2), "Invalid partition protection")
            if source.get("partition") == "test":
                require(protection == 2, "Test source lost its holdout protection")
            if source.get("partition") == "validation":
                require(protection >= 1, "Validation source lost its holdout protection")
            require(row.get("synthetic") == source["synthetic"], "Source provenance differs")
            if kind == "heldout_prompt_index":
                require(set(row) == {"kind", "source", "row", "prompt_ids", "partition_protection",
                                     "license", "row_license", "synthetic"}, "Invalid heldout event schema")
                require(protection > 0 and row["license"] == source["license"],
                        "Heldout event lost its source policy")
                ids = row["prompt_ids"]
                require(isinstance(ids, list), "Missing heldout prompt IDs")
                for pid in ids:
                    integer(pid, "heldout prompt id", 1)
                require(len(ids) == len(set(ids)), "Duplicate prompt ID in one heldout event")
                self.db.execute("INSERT INTO heldouts VALUES(?,?,?,?)",
                                (sid, number, len(ids), protection))
                self.db.executemany("INSERT INTO heldout_ids VALUES(?,?,?)",
                                    [(sid, number, pid) for pid in ids])
                counts["protected_prompts_indexed"] += len(ids)
                continue
            require(set(row) == {"kind", "hash", "source", "row", "license", "source_policy_license",
                                 "row_license", "synthetic", "source_record_id", "family_id", "adapter",
                                 "partition_protection"}, "Invalid source record schema")
            require(row["source_policy_license"] == source["license"]
                    and row["adapter"] == source.get("adapter"), "Source adapter or policy license differs")
            claim = row["row_license"]
            empty = claim is None or (isinstance(claim, str)
                                      and claim.strip().lower() in {"", "unknown", "unspecified"})
            effective = source["license"] if empty or not isinstance(claim, str) else claim
            issue = not empty and (not isinstance(claim, str)
                                   or normalized_license(claim) != normalized_license(source["license"]))
            require(row["license"] == effective, "Per-record license claim was overridden")
            key = sha_value(row["hash"], "source record")
            cursor = self.db.execute("INSERT OR IGNORE INTO hashes(hash) VALUES(?)", (key,))
            counts["unique_records" if cursor.rowcount == 1 else "exact_duplicate_records"] += 1
            rid = self.rid(key)
            self.db.execute("INSERT INTO origins VALUES(?,?,?,?,?,?,?)",
                            (sid, number, rid, effective, source["synthetic"], protection, int(issue)))
            counts["schema_valid"] += 1; counts["records"] += 1
            family = row["family_id"]
            if isinstance(family, str) and family:
                namespace = source.get("family_namespace", source.get("dataset", str(Path(source["path"]).parent)))
                self.db.execute("INSERT OR IGNORE INTO families VALUES(?,?)",
                                (stable_id([namespace, family]), rid))

    def quarantine_index(self, rows):
        for row in rows:
            self.guard.inspect(row, "quarantine_index")
            sid, number = self.location(row)
            counts = self.observed[sid]
            origin = self.db.execute("SELECT rid FROM origins WHERE sid=? AND row=?", (sid, number)).fetchone()
            if "reasons" in row:
                require(set(row) == {"source", "row", "hash", "reasons"}, "Invalid quality-review schema")
                issues = row["reasons"]
                require(isinstance(issues, list) and issues and all(isinstance(x, str) for x in issues)
                        and len(issues) == len(set(issues)) and not set(issues) - QUALITY_FLAGS,
                        "Invalid or duplicate quality-review reasons")
                require(origin is not None and origin[0] == self.rid(row["hash"]),
                        "Quality review lacks its matching source record")
                counts["quality_review"] += 1
                counts.update(issues)
                self.multiple_flags += int(len(issues) > 1)
                kind = "quality"
            else:
                require(set(row) == {"source", "row", "reason"} and
                        isinstance(row["reason"], str) and row["reason"], "Invalid quarantine reason")
                require(origin is None, "A rejected schema row also appears as schema-valid")
                reason = row["reason"]
                invalid = reason in {"csv_column_count", "blank_record", "record_exceeds_reader_limit",
                                     "invalid_utf8"} or reason.startswith("invalid_json:")
                kind = "invalid_records" if invalid else "unsupported_or_invalid"
                counts[kind] += 1; counts["records"] += 1
                issues = [reason]
            self.db.execute("INSERT INTO quarantine VALUES(?,?,?,?)",
                            (sid, number, kind, json.dumps(issues)))

    def reconcile_files(self):
        for sid, (source, reported, measured) in enumerate(zip(self.sources, self.files, self.observed)):
            expected = reported["counts"]
            for key in (BASE_COUNTS | QUALITY_FLAGS) - {"protected_prompt_unavailable"}:
                require(measured[key] == expected.get(key, 0),
                        "Source ledger count mismatch: " + source["path"] + ":" + key)
            total = measured["records"]
            require(total == measured["schema_valid"] + measured["invalid_records"]
                    + measured["unsupported_or_invalid"], "Source record classification does not reconcile")
            require(measured["schema_valid"] == measured["unique_records"]
                    + measured["exact_duplicate_records"], "Deduplication counters do not reconcile")
            require(measured["control_character"] <= measured["quality_review"]
                    <= measured["schema_valid"], "Quality-review overlap counts are inconsistent")
            flags = sum(measured[k] for k in QUALITY_FLAGS)
            require(flags >= measured["quality_review"], "Quality review lost its reason flags")
            covered = self.db.execute("""
              SELECT COUNT(*),MIN(row),MAX(row) FROM (
                SELECT row FROM origins WHERE sid=?
                UNION ALL SELECT row FROM quarantine WHERE sid=? AND kind<>'quality')
            """, (sid, sid)).fetchone()
            require(covered[0] == total and (total == 0 or covered[1:] == (1, total)),
                    "Source ledger does not cover every scanned row")
            empty = self.db.execute("SELECT COUNT(*) FROM heldouts WHERE sid=? AND prompts=0",
                                    (sid,)).fetchone()[0]
            absent = self.db.execute("""
              SELECT COUNT(*) FROM quarantine q LEFT JOIN heldouts h ON q.sid=h.sid AND q.row=h.row
              WHERE q.sid=? AND q.kind<>'quality' AND h.row IS NULL
            """, (sid,)).fetchone()[0]
            unavailable = expected.get("protected_prompt_unavailable", 0)
            if source.get("partition") in {"validation", "test"}:
                require(unavailable == empty + absent, "Protected unavailable-prompt count differs")
                held_count = self.db.execute("SELECT COUNT(*) FROM heldouts WHERE sid=?", (sid,)).fetchone()[0]
                require(held_count + absent == total, "Protected source row lacks its holdout event")
            else:
                require(empty <= unavailable <= empty + absent,
                        "Unavailable-prompt count exceeds its possible source rows")
            if "declared_rows" in reported:
                require(integer(reported["declared_rows"], "declared Parquet rows") == total,
                        "Parquet declared rows differ from complete scan")
        return sum(c["records"] for c in self.observed)
