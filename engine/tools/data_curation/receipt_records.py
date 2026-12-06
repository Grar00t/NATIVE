"""Check accepted content, provenance, split union, and native-candidate subsets."""
from collections import Counter
import json
import math

from quality import canonical, canonical_keys, content_issues, native_pair, texts
from receipt_contract import (ALLOWED_LICENSES, integer, normalized_license,
                              require, sha_value, stable_id)


META_KEYS = {"id", "source", "source_row", "language", "license", "synthetic",
             "group", "conflicting_prompt"}


class RecordChecks:
    def __init__(self, ledger, prompts):
        self.ledger, self.db = ledger, ledger.db
        self.prompts = prompts
        self.counts, self.native_exclusions, self.near = Counter(), Counter(), Counter()

    def metadata(self, meta, partitioned):
        require(isinstance(meta, dict), "Missing record metadata")
        self.ledger.guard.inspect(meta, "record metadata")
        require(set(meta) == META_KEYS | ({"partition"} if partitioned else set()),
                "Record metadata differs from actual curator schema")
        sid, number = self.ledger.location(meta, "source_row")
        rid, gid = self.ledger.rid(meta["id"]), self.ledger.rid(meta["group"])
        origin = self.db.execute("SELECT rid,license,synthetic,protection,license_issue FROM origins "
                                 "WHERE sid=? AND row=?", (sid, number)).fetchone()
        require(origin is not None and origin[0] == rid, "Record has no matching source occurrence")
        require(meta["license"] == origin[1] and meta["synthetic"] == origin[2],
                "Selected source license/provenance differs from source ledger")
        require(meta["language"] in {"ar", "other"} and type(meta["conflicting_prompt"]) is bool,
                "Invalid language or conflict metadata")
        if partitioned:
            require(meta["partition"] in {"train", "validation", "test"}, "Invalid split label")
        quarantine = self.db.execute("SELECT kind,issues FROM quarantine WHERE sid=? AND row=?",
                                     (sid, number)).fetchone()
        return rid, gid, sid, origin, quarantine

    def merged(self, rows):
        for item in rows:
            meta = item.get("_meta")
            rid, gid, sid, origin, quarantine = self.metadata(meta, True)
            source = self.ledger.sources[sid]
            require(source["training_allowed"] is True and
                    normalized_license(meta["license"]) in ALLOWED_LICENSES and
                    normalized_license(meta["license"]) == normalized_license(source["license"]),
                    "Accepted record has an ineligible source/license policy")
            require(not origin[4] and quarantine is None and meta["conflicting_prompt"] is False,
                    "Accepted record was quarantined or has conflicting provenance")
            body = {k: v for k, v in item.items() if k != "_meta"}
            require(set(body) in ({"messages"}, {"text"}) and canonical(body) == body,
                    "Accepted content is not canonical curator output")
            require(not any(content_issues(text) for text in texts(body)),
                    "Accepted content contains a quality-review condition")
            key, prompt = canonical_keys(body)
            require(key == meta["id"], "Accepted canonical identity mismatch")
            self.prompts.observe(rid, body)
            pair, reason = native_pair(body)
            native = meta["language"] == "ar" and pair is not None
            if meta["language"] != "ar":
                self.native_exclusions["not_arabic"] += 1
            elif reason:
                self.native_exclusions[reason] += 1
            self.db.execute("INSERT INTO emitted(rid,gid,partition,record_hash,native,prompt) "
                            "VALUES(?,?,?,?,?,?)",
                            (rid, gid, meta["partition"], stable_id(item), int(native), prompt))
            self.counts["merged"] += 1

    def references(self, rows):
        for row in rows:
            require("reason" in row and isinstance(row["reason"], str) and row["reason"],
                    "Missing reference-only reason")
            meta = {k: v for k, v in row.items() if k != "reason"}
            rid, gid, sid, origin, quarantine = self.metadata(meta, False)
            if quarantine is not None:
                require(quarantine[0] == "quality", "Reference record has invalid schema provenance")
                expected = ",".join(json.loads(quarantine[1]))
            elif meta["conflicting_prompt"]:
                expected = "prompt_answer_conflict_review"
            else:
                require(self.ledger.sources[sid]["training_allowed"] is False,
                        "Eligible clean record silently relegated to reference-only")
                expected = "source_policy_reference_only"
            require(row["reason"] == expected, "Reference reason differs from its source evidence")
            self.db.execute("INSERT INTO emitted(rid,gid,partition,record_hash,native,prompt) "
                            "VALUES(?,?,NULL,?,0,NULL)", (rid, gid, stable_id(row)))
            self.counts["reference_index"] += 1

    def split(self, name, rows):
        for row in rows:
            meta = row.get("_meta")
            require(isinstance(meta, dict), "Split record is missing metadata")
            self.ledger.guard.inspect(meta, "split metadata")
            rid = self.ledger.rid(meta.get("id"))
            stored = self.db.execute("SELECT partition,record_hash,split_seen FROM emitted WHERE rid=?",
                                     (rid,)).fetchone()
            require(stored is not None and stored[0] == name and meta.get("partition") == name
                    and stored[1] == stable_id(row) and stored[2] == 0,
                    "Split union, content identity, or duplicate membership differs")
            self.db.execute("UPDATE emitted SET split_seen=1 WHERE rid=?", (rid,))
            self.counts[name] += 1

    def native(self, rows):
        for row in rows:
            require(set(row) == {"prompt", "answer", "_meta"}, "Invalid native-candidate schema")
            meta = row["_meta"]
            self.ledger.guard.inspect(meta, "native candidate metadata")
            require(isinstance(meta, dict), "Native candidate is missing metadata")
            rid = self.ledger.rid(meta.get("id"))
            body = {"messages": [{"role": "user", "content": row["prompt"]},
                                  {"role": "assistant", "content": row["answer"]}]}
            require(not any(content_issues(text) for text in texts(body)), "Native content is invalid")
            pair, issue = native_pair(body)
            require(issue is None and pair == {"prompt": row["prompt"], "answer": row["answer"]},
                    "Native candidate cannot preserve its source text")
            stored = self.db.execute("SELECT record_hash,native,native_seen FROM emitted WHERE rid=?",
                                     (rid,)).fetchone()
            require(stored is not None and stored[1] == 1 and stored[2] == 0
                    and stored[0] == stable_id({**body, "_meta": meta}),
                    "Native candidates are not an exact subset of accepted records")
            self.db.execute("UPDATE emitted SET native_seen=1 WHERE rid=?", (rid,))
            self.counts["native_candidates"] += 1

    def near_pairs(self, rows):
        for row in rows:
            similarity = row.get("sampled_shingle_jaccard")
            require(type(similarity) in (int, float) and math.isfinite(similarity)
                    and .9 <= similarity <= 1, "Invalid reported near-duplicate similarity")
            scope = row.get("scope")
            if scope == "full_record":
                require(set(row) == {"scope", "first_id", "second_id", "sampled_shingle_jaccard"},
                        "Unknown full-record near-edge fields")
                first = integer(row["first_id"], "near first ID", 1)
                second = integer(row["second_id"], "near second ID", 1)
                require(first != second, "Near-duplicate edge points to itself")
                groups = self.db.execute("SELECT gid FROM emitted WHERE rid IN (?,?)",
                                          (first, second)).fetchall()
                require(len(groups) == 2 and groups[0][0] == groups[1][0],
                        "Reported full-record near duplicate crosses groups")
                self.near["near_pairs"] += 1
            elif scope == "prompt":
                require(set(row) == {"scope", "first_prompt_id", "second_prompt_id",
                                     "sampled_shingle_jaccard"}, "Unknown prompt near-edge fields")
                first = integer(row["first_prompt_id"], "first prompt ID", 1)
                second = integer(row["second_prompt_id"], "second prompt ID", 1)
                require(first != second, "Prompt near edge points to itself")
                self.prompts.edge(first, second, similarity)
                self.near["near_prompt_pairs"] += 1
            else:
                require(False, "Unknown near-duplicate scope")

    def finish(self):
        missing = self.db.execute("SELECT COUNT(*) FROM hashes h LEFT JOIN emitted e ON h.n=e.rid "
                                  "WHERE e.rid IS NULL").fetchone()[0]
        require(missing == 0, "Accepted plus reference records do not cover unique source identities")
        require(self.db.execute("SELECT COUNT(*) FROM emitted WHERE partition IS NOT NULL "
                                "AND split_seen<>1").fetchone()[0] == 0,
                "Merged records are missing from the train/validation/test union")
        require(self.db.execute("SELECT COUNT(*) FROM emitted WHERE native<>native_seen").fetchone()[0] == 0,
                "Eligible native candidates are missing from the derivative")
        mismatch = self.db.execute("""
          SELECT e.gid FROM emitted e JOIN hashes h ON e.rid=h.n JOIN hashes g ON e.gid=g.n
          GROUP BY e.gid HAVING MIN(h.hash)<>g.hash
        """).fetchone()
        require(mismatch is None, "Group identity is not its minimum canonical content hash")
        leak = self.db.execute("""
          SELECT gid FROM emitted WHERE partition IS NOT NULL GROUP BY gid
          HAVING COUNT(DISTINCT partition)>1
        """).fetchone()
        require(leak is None, "A source/duplicate group crosses dataset splits")
        family = self.db.execute("""
          SELECT f.family FROM families f JOIN emitted e ON f.rid=e.rid
          GROUP BY f.family HAVING COUNT(DISTINCT e.gid)>1
        """).fetchone()
        require(family is None, "An explicit source family was split into multiple groups")
        for group, protection, partition in self.db.execute("""
          SELECT g.hash,MAX(o.protection),MAX(e.partition)
          FROM emitted e JOIN hashes g ON e.gid=g.n JOIN origins o ON o.rid=e.rid
          GROUP BY e.gid HAVING MAX(e.partition) IS NOT NULL
        """):
            if protection == 2:
                require(partition == "test", "Official test data leaked into another split")
            elif protection == 1:
                require(partition != "train", "Official validation data leaked into training")
            if partition == "train":
                require(int(group[:8], 16) % 100 >= 10, "Hash-assigned heldout group leaked into training")
        return dict(self.counts)
