"""Bind a completed curator index and independently check prompt protection.

The index is opened read-only, without replaying a WAL. Only hashes, numeric
associations and protection levels enter the temporary verification database;
prompt text is checked transiently and original source files are not reopened.
"""
from pathlib import Path

from near import sketch
from quality import (canonical, canonical_keys, content_issues, digest, identity,
                     protection_prompts, strict_json)
from receipt_contract import file_identity, integer, require, sha_value


SCHEMA = {
    "items": ("id", "hash", "prompt", "body", "eligible", "protected", "source",
              "row", "language", "license", "synthetic", "issue", "group_id", "conflicting"),
    "prompts": ("id", "hash", "text", "protected", "language"),
    "item_prompts": ("item_id", "prompt_id"),
}


class PromptChecks:
    def __init__(self, ledger, root):
        self.db, self.ledger = ledger.db, ledger
        self.path = Path(root).resolve() / "index.sqlite"
        require(self.path.resolve().parent == Path(root).resolve(), "Curator index escapes run directory")
        self.no_sidecars()
        self.binding = file_identity(self.path)
        require(self.binding["bytes"] > 0, "Curator index is empty")
        # The completed receipt alone cannot prove the writer closed. Refuse
        # journal sidecars and check the entire bound file again after reading.
        uri = self.path.as_uri() + "?mode=ro&immutable=1"
        self.db.execute("ATTACH DATABASE ? AS curator_index", (uri,))
        self.db.execute("PRAGMA trusted_schema=OFF")
        tables = self.db.execute("SELECT name,type,sql FROM curator_index.sqlite_master "
                                 "WHERE type IN ('table','view')").fetchall()
        require({row[0] for row in tables} == set(SCHEMA)
                and all(row[1] == "table" and row[2].upper().startswith("CREATE TABLE")
                        for row in tables), "Curator index table schema differs")
        for table, columns in SCHEMA.items():
            actual = tuple(row[1] for row in self.db.execute(
                "PRAGMA curator_index.table_info(" + table + ")"))
            require(actual == columns, "Curator index columns differ: " + table)
        self.db.executescript("""
          CREATE TABLE prompt_nodes(pid INTEGER PRIMARY KEY, hash TEXT UNIQUE NOT NULL,
            parent INTEGER NOT NULL, size INTEGER DEFAULT 1,
            recorded INTEGER NOT NULL, expected INTEGER DEFAULT 0, backed INTEGER DEFAULT 0);
          CREATE TABLE expected_item_prompts(rid INTEGER, pid INTEGER,
            PRIMARY KEY(rid,pid)) WITHOUT ROWID;
          CREATE INDEX expected_prompt_items ON expected_item_prompts(pid);
          CREATE TABLE observed_bodies(rid INTEGER PRIMARY KEY);
          CREATE TABLE prompt_edges(first INTEGER, second INTEGER,
            PRIMARY KEY(first,second)) WITHOUT ROWID;
          CREATE TABLE eligible_origins(rid INTEGER PRIMARY KEY, protection INTEGER);
          CREATE TABLE allowed_sources(sid INTEGER PRIMARY KEY);
        """)
        self.db.executemany("INSERT INTO allowed_sources VALUES(?)",
                            [(sid,) for sid, source in enumerate(ledger.sources)
                             if source["training_allowed"]])
        self.db.execute("""
          INSERT INTO eligible_origins
          SELECT o.rid,MAX(o.protection) FROM origins o JOIN allowed_sources a ON o.sid=a.sid
          LEFT JOIN quarantine q ON o.sid=q.sid AND o.row=q.row
          WHERE q.row IS NULL AND o.license_issue=0 GROUP BY o.rid
        """)
        self.check_items()
        self.hash_checked = 0
        for pid, key, text, level, lang in self.db.execute(
                "SELECT id,hash,text,protected,language FROM curator_index.prompts ORDER BY id"):
            integer(pid, "indexed prompt ID", 1); sha_value(key, "indexed prompt")
            require(type(level) is int and level in (0, 1, 2)
                    and isinstance(text, str) and lang in {"ar", "other"},
                    "Invalid indexed prompt metadata")
            if text:
                require(identity(text) == text and digest(text) == key and not content_issues(text),
                        "Indexed prompt text/hash or quality differs")
                self.hash_checked += 1
            self.db.execute("INSERT INTO prompt_nodes(pid,hash,parent,recorded) VALUES(?,?,?,?)",
                            (pid, key, pid, level))
        orphan = self.db.execute("""
          SELECT 1 FROM heldout_ids h LEFT JOIN prompt_nodes p ON h.pid=p.pid
          WHERE p.pid IS NULL LIMIT 1
        """).fetchone()
        require(orphan is None, "Heldout prompt ID is missing from completed index")
        for pid, level in self.db.execute("""
          SELECT i.pid,MAX(h.protection) FROM heldout_ids i
          JOIN heldouts h ON i.sid=h.sid AND i.row=h.row GROUP BY i.pid
        """):
            self.db.execute("UPDATE prompt_nodes SET expected=?,backed=1 WHERE pid=?", (level, pid))
        self.db.execute("""
          INSERT OR IGNORE INTO expected_item_prompts
          SELECT o.rid,h.pid FROM heldout_ids h JOIN origins o ON h.sid=o.sid AND h.row=o.row
        """)

    def no_sidecars(self):
        require(not any(Path(str(self.path) + suffix).exists()
                        for suffix in ("-wal", "-shm", "-journal")),
                "Curator index is not closed and checkpointed; journal sidecar exists")

    def check_items(self):
        count = self.db.execute("SELECT COUNT(*) FROM curator_index.items").fetchone()[0]
        require(count == self.db.execute("SELECT COUNT(*) FROM hashes").fetchone()[0],
                "Curator index item count differs from source ledger")
        mismatch = self.db.execute("""
          SELECT 1 FROM curator_index.items i LEFT JOIN hashes h ON i.id=h.n
          LEFT JOIN eligible_origins o ON i.id=o.rid
          LEFT JOIN curator_index.items g ON i.group_id=g.id
          WHERE h.n IS NULL OR i.hash<>h.hash OR typeof(i.id)<>'integer'
            OR typeof(i.protected)<>'integer' OR i.protected NOT IN (0,1,2)
            OR typeof(i.eligible)<>'integer' OR i.eligible<>CASE WHEN o.rid IS NULL THEN 0 ELSE 1 END
            OR typeof(i.group_id)<>'integer' OR g.id IS NULL OR g.group_id<>i.group_id
          LIMIT 1
        """).fetchone()
        require(mismatch is None, "Curator index item identity, eligibility or group differs from ledger")

    def observe(self, rid, body):
        indexed = self.db.execute("SELECT hash,eligible FROM curator_index.items WHERE id=?",
                                  (rid,)).fetchone()
        require(indexed is not None and indexed[1] == 1
                and canonical(body) == body and canonical_keys(body)[0] == indexed[0],
                "Indexed eligible body differs from canonical content")
        self.db.execute("INSERT INTO observed_bodies VALUES(?)", (rid,))
        level = self.db.execute("SELECT protection FROM eligible_origins WHERE rid=?", (rid,)).fetchone()[0]
        for value in protection_prompts(body):
            key = digest(identity(value))
            row = self.db.execute("SELECT pid FROM prompt_nodes WHERE hash=?", (key,)).fetchone()
            require(row is not None, "Canonical content prompt is missing from completed index")
            self.db.execute("INSERT OR IGNORE INTO expected_item_prompts VALUES(?,?)", (rid, row[0]))
            self.db.execute("UPDATE prompt_nodes SET expected=MAX(expected,?),backed=1 WHERE pid=?",
                            (level, row[0]))

    def find(self, pid):
        path = []
        while True:
            row = self.db.execute("SELECT parent FROM prompt_nodes WHERE pid=?", (pid,)).fetchone()
            require(row is not None, "Recorded near edge references an absent prompt ID")
            if row[0] == pid:
                break
            path.append(pid); pid = row[0]
        self.db.executemany("UPDATE prompt_nodes SET parent=? WHERE pid=?", [(pid, n) for n in path])
        return pid

    def edge(self, first, second, similarity):
        require(first < second, "Recorded prompt near edge order differs")
        self.db.execute("INSERT INTO prompt_edges VALUES(?,?)", (first, second))
        roots = [self.find(pid) for pid in (first, second)]
        rows = self.db.execute("SELECT id,text FROM curator_index.prompts WHERE id IN (?,?) ORDER BY id",
                               (first, second)).fetchall()
        require(len(rows) == 2 and all(row[1] for row in rows), "Prompt near edge lacks indexed text")
        parts = [sketch(row[1]) for row in rows]
        require(all(parts) and parts[0][1] == parts[1][1], "Prompt near edge has incompatible sketches")
        actual = len(parts[0][0] & parts[1][0]) / len(parts[0][0] | parts[1][0])
        require(actual >= .9 and abs(actual - similarity) <= 1e-12,
                "Recorded prompt near similarity differs from indexed content")
        if roots[0] != roots[1]:
            sizes = [self.db.execute("SELECT size FROM prompt_nodes WHERE pid=?", (pid,)).fetchone()[0]
                     for pid in roots]
            if sizes[0] < sizes[1]:
                roots.reverse(); sizes.reverse()
            self.db.execute("UPDATE prompt_nodes SET parent=? WHERE pid=?", (roots[0], roots[1]))
            self.db.execute("UPDATE prompt_nodes SET size=? WHERE pid=?", (sum(sizes), roots[0]))

    def finish(self):
        # Eligible conflicts are reference-only but still participate in prompt
        # groups. Check their existing indexed body transiently; never copy it.
        for rid, serial in self.db.execute("""
          SELECT i.id,i.body FROM curator_index.items i
          LEFT JOIN observed_bodies b ON i.id=b.rid WHERE i.eligible=1 AND b.rid IS NULL
        """):
            require(isinstance(serial, str) and serial, "Eligible indexed record has no body")
            self.observe(rid, strict_json(serial))
        require(self.db.execute("SELECT 1 FROM prompt_nodes WHERE recorded<>expected OR backed=0 LIMIT 1")
                .fetchone() is None, "Indexed prompt protection or provenance differs from ledgers")
        for first, second in (("curator_index.item_prompts", "expected_item_prompts"),
                              ("expected_item_prompts", "curator_index.item_prompts")):
            left, right = (("item_id", "prompt_id"), ("rid", "pid"))
            if first == "expected_item_prompts":
                left, right = right, left
            query = ("SELECT 1 FROM " + first + " a LEFT JOIN " + second + " b ON a."
                     + left[0] + "=b." + right[0] + " AND a." + left[1] + "=b." + right[1]
                     + " WHERE b." + right[0] + " IS NULL LIMIT 1")
            require(self.db.execute(query).fetchone() is None,
                    "Indexed item/prompt associations differ from canonical content and source ledger")
        for pid, in self.db.execute("SELECT pid FROM prompt_nodes WHERE parent<>pid"):
            self.find(pid)
        self.db.executescript("""
          CREATE TABLE prompt_levels(root INTEGER PRIMARY KEY, protection INTEGER);
          INSERT INTO prompt_levels SELECT parent,MAX(expected) FROM prompt_nodes GROUP BY parent;
          CREATE TABLE item_levels(rid INTEGER PRIMARY KEY, protection INTEGER);
          INSERT INTO item_levels SELECT rid,MAX(protection) FROM origins GROUP BY rid;
        """)
        for rid, level in self.db.execute("""
          SELECT ip.rid,MAX(l.protection) FROM expected_item_prompts ip
          JOIN prompt_nodes p ON ip.pid=p.pid JOIN prompt_levels l ON p.parent=l.root GROUP BY ip.rid
        """):
            self.db.execute("UPDATE item_levels SET protection=MAX(protection,?) WHERE rid=?", (level, rid))
        mismatch = self.db.execute("""
          SELECT 1 FROM item_levels l JOIN curator_index.items i ON l.rid=i.id
          WHERE l.protection<>i.protected LIMIT 1
        """).fetchone()
        require(mismatch is None, "Completed index lost propagated heldout prompt protection")
        grouped = self.db.execute("""
          SELECT p.parent FROM expected_item_prompts ip JOIN prompt_nodes p ON ip.pid=p.pid
          JOIN emitted e ON ip.rid=e.rid GROUP BY p.parent HAVING COUNT(DISTINCT e.gid)>1 LIMIT 1
        """).fetchone()
        require(grouped is None, "An exact or recorded near prompt component crosses output groups")
        for group_column, checked_column in (("i.group_id", "e.gid"), ("e.gid", "i.group_id")):
            query = ("SELECT 1 FROM emitted e JOIN curator_index.items i ON e.rid=i.id GROUP BY "
                     + group_column + " HAVING COUNT(DISTINCT " + checked_column + ")<>1 LIMIT 1")
            require(self.db.execute(query).fetchone() is None, "Output groups differ from completed index")
        for level, partition in self.db.execute("""
          SELECT MAX(l.protection),MAX(e.partition) FROM emitted e JOIN item_levels l ON e.rid=l.rid
          GROUP BY e.gid HAVING MAX(e.partition) IS NOT NULL
        """):
            require(not level or partition == ("test" if level == 2 else "validation"),
                    "Protected heldout prompt component leaked into an incorrect output split")
        self.no_sidecars()
        count = lambda table: self.db.execute("SELECT COUNT(*) FROM " + table).fetchone()[0]
        return {"indexed_prompts": count("prompt_nodes"), "indexed_prompt_text_hashes_checked": self.hash_checked,
                "source_heldout_prompt_links": count("heldout_ids"),
                "verified_item_prompt_links": count("expected_item_prompts"),
                "verified_recorded_near_edges": count("prompt_edges"),
                "protected_items": self.db.execute("SELECT COUNT(*) FROM item_levels WHERE protection>0").fetchone()[0],
                "original_source_prompts_reopened": False, "near_candidate_discovery_repeated": False}
