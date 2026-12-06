"""Explicit synthetic contract fixtures; never source-gate or training evidence."""
from collections import Counter
import json
from pathlib import Path
import sqlite3
from unittest.mock import patch

from quality import canonical, canonical_keys
from receipt_contract import FixtureGuard
from receipt_ledger import Ledger
from receipt_prompts import PromptChecks
from test_validate_receipt import ReceiptFixture


class PromptReceiptTests(ReceiptFixture):
    def add(self, rows, source_index):
        source = json.loads(self.policy_path.read_text())["sources"][source_index]
        with Path(source["path"]).open("a", encoding="utf-8") as stream:
            for row in rows:
                stream.write(json.dumps(row, ensure_ascii=False) + "\n")

    def protected_pair(self, near=False):
        for number in range(100):
            # Keep numeric sequences fixed when testing a near-prompt edge.
            suffix = chr(0x0628 + number % 10) * (number // 10 + 1)
            prompt = ("اشرح بالتفصيل كيف يمكن تنظيم العمل مع تحديد الخطوات اللازمة لتحقيق هدف واضح "
                      "وقابل للقياس باستخدام الموارد المتاحة ضمن الوقت المحدد مع مراجعة النتائج "
                      "وتحسين الخطة بشكل منتظم " + suffix if near else "اكتب رمز الحالة المحمية " + str(number))
            pair = {"prompt": prompt, "answer": "الجواب محفوظ"}
            key = canonical_keys(canonical(pair))[0]
            if int(key[:8], 16) % 100 >= 10:
                break
        self.add([pair], 0)
        self.add([{"prompt": prompt + ("." if near else "")}], 2)
        self.rebuild()
        selected = next(row for row in self.rows("merged") if row["_meta"]["id"] == key)
        self.assertEqual(selected["_meta"]["partition"], "test")
        if near:
            self.assertTrue(any(row["scope"] == "prompt" for row in self.rows("near_duplicates")))
        return key

    def move_to_train(self, key):
        rows = self.rows("merged")
        chosen = next(row for row in rows if row["_meta"]["id"] == key)
        group = chosen["_meta"]["group"]
        self.assertGreaterEqual(int(group[:8], 16) % 100, 10)
        for row in rows:
            if row["_meta"]["group"] == group:
                row["_meta"]["partition"] = "train"
        self.replace_rows("merged", rows)
        for split in ("train", "validation", "test"):
            self.replace_rows(split, [row for row in rows if row["_meta"]["partition"] == split])
        candidates = self.rows("native_candidates")
        for row in candidates:
            if row["_meta"]["group"] == group:
                row["_meta"]["partition"] = "train"
        self.replace_rows("native_candidates", candidates)
        receipt = self.receipt()
        receipt["output_counts"].update(Counter(row["_meta"]["partition"] for row in rows))
        for split in ("train", "validation", "test"):
            receipt["output_counts"][split] = sum(row["_meta"]["partition"] == split for row in rows)
        self.save_receipt(receipt)

    def modify_index(self, sql, values=()):
        with sqlite3.connect(self.run / "index.sqlite") as db:
            db.execute(sql, values)
        db.close()

    def test_available_heldout_prompt_without_answer_is_verified(self):
        self.protected_pair()
        report = self.check()
        self.assertGreater(report["prompt_protection"]["source_heldout_prompt_links"], 0)
        self.assertEqual(report["curator_index"]["path"], str(self.run / "index.sqlite"))

    def test_available_heldout_prompt_without_answer_cannot_move_to_train(self):
        key = self.protected_pair()
        self.move_to_train(key)
        self.check(1, "Protected heldout prompt component leaked")

    def test_near_heldout_prompt_without_answer_is_verified(self):
        self.protected_pair(near=True)
        result = self.check()
        self.assertGreater(result["prompt_protection"]["verified_recorded_near_edges"], 0)

    def test_near_heldout_prompt_without_answer_cannot_move_to_train(self):
        key = self.protected_pair(near=True)
        self.move_to_train(key)
        self.check(1, "Protected heldout prompt component leaked")

    def test_missing_completed_index_rejected(self):
        (self.run / "index.sqlite").unlink()
        self.check(1, "FileNotFoundError")

    def test_uncheckpointed_index_rejected_without_replaying_wal(self):
        (self.run / "index.sqlite-wal").write_bytes(b"uncheckpointed fixture")
        self.check(1, "not closed and checkpointed")

    def test_missing_heldout_prompt_id_rejected(self):
        self.modify_index("DELETE FROM prompts WHERE protected>0")
        self.check(1, "Heldout prompt ID is missing")

    def test_indexed_prompt_text_hash_tamper_rejected(self):
        self.modify_index("UPDATE prompts SET text=text||' تغيير' WHERE id=(SELECT MIN(id) FROM prompts)")
        self.check(1, "Indexed prompt text/hash")

    def test_missing_item_prompt_association_rejected(self):
        self.modify_index("DELETE FROM item_prompts WHERE item_id=(SELECT MIN(item_id) FROM item_prompts)")
        self.check(1, "item/prompt associations differ")

    def test_extra_item_prompt_association_rejected(self):
        with sqlite3.connect(self.run / "index.sqlite") as db:
            other = db.execute("SELECT i.id,p.id FROM items i CROSS JOIN prompts p "
                               "LEFT JOIN item_prompts ip ON i.id=ip.item_id AND p.id=ip.prompt_id "
                               "WHERE ip.item_id IS NULL LIMIT 1").fetchone()
            db.execute("INSERT INTO item_prompts VALUES(?,?)", other)
        db.close()
        self.check(1, "item/prompt associations differ")

    def test_index_identity_change_during_verification_rejected(self):
        original = PromptChecks.finish
        def changed(checks):
            result = original(checks)
            # Appending bytes leaves the opened read-only SQLite view intact,
            # but changes its complete file identity after verification began.
            with checks.path.open("ab") as stream:
                stream.write(b"changed during validation")
            return result
        with patch.object(PromptChecks, "finish", changed):
            self.check(1, "Curator index changed during verification")

    def test_heldout_source_id_substitution_rejected(self):
        rows = self.rows("source_index")
        held = next(row for row in rows if row["kind"] == "heldout_prompt_index")
        with sqlite3.connect(self.run / "index.sqlite") as db:
            unused = db.execute("SELECT id FROM prompts WHERE protected=0 ORDER BY id LIMIT 1").fetchone()[0]
        db.close()
        held["prompt_ids"] = [unused]
        self.replace_rows("source_index", rows)
        self.check(1, "protection or provenance differs")

    def test_forged_protection_level_in_index_rejected(self):
        self.protected_pair()
        self.modify_index("UPDATE prompts SET protected=0")
        self.check(1, "protection or provenance differs")

    def test_forged_item_protection_in_index_rejected(self):
        key = self.protected_pair()
        self.modify_index("UPDATE items SET protected=0 WHERE hash=?", (key,))
        self.check(1, "lost propagated heldout prompt protection")

    def test_recorded_near_similarity_tamper_rejected(self):
        self.protected_pair(near=True)
        edges = self.rows("near_duplicates")
        edge = next(row for row in edges if row["scope"] == "prompt")
        edge["sampled_shingle_jaccard"] = .9 if edge["sampled_shingle_jaccard"] != .9 else .91
        self.replace_rows("near_duplicates", edges)
        self.check(1, "near similarity differs")

    def test_eligible_reference_conflicts_keep_prompt_associations(self):
        self.add([{"prompt": "سؤال متعارض للفحص", "answer": "جواب أول"},
                  {"prompt": "سؤال متعارض للفحص", "answer": "جواب آخر"}], 0)
        self.rebuild()
        self.assertTrue(any(row["reason"] == "prompt_answer_conflict_review"
                            for row in self.rows("reference_index")))
        self.check()

    def test_canonical_prompt_protection_not_available_in_raw_schema(self):
        # The accepted translation adapter adds a user prompt while raw
        # protection_prompts cannot extract a prompt from arabic/english fields.
        self.add([{"arabic": "نص عربي قصير", "english": "short text"}], 2)
        self.rebuild()
        self.check()

    def test_attached_curator_index_rejects_writes(self):
        receipt = self.receipt()
        with sqlite3.connect(":memory:", uri=True) as db:
            ledger = Ledger(db, [info["policy"] for info in receipt["files"]], receipt["files"], FixtureGuard())
            ledger.source_index(self.rows("source_index"))
            ledger.quarantine_index(self.rows("quarantine_index"))
            PromptChecks(ledger, self.run)
            with self.assertRaisesRegex(sqlite3.OperationalError, "readonly"):
                db.execute("UPDATE curator_index.prompts SET protected=0")
        db.close()
