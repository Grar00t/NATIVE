#!/usr/bin/env python3
"""Audit pdf_chunks.parquet before any Niyah use: language, code share,
dead PDFs, broken Arabic extraction, cross-version near-duplicates, license.
Read-only on inputs; writes one JSON report (refuses to overwrite)."""
import argparse, json, re, sys
from pathlib import Path
import duckdb, pymupdf
from datasketch import MinHash, MinHashLSH

p = argparse.ArgumentParser()
p.add_argument("--chunks", default=str(Path.home() / "niyah-data/pdf_chunks.parquet"))
p.add_argument("--pdfs", default=str(Path.home() / "Downloads/pdfs"))
p.add_argument("--out", default=str(Path.home() / "niyah-data/evals/pdf_audit.json"))
p.add_argument("--jaccard", type=float, default=0.8)
a = p.parse_args()
out = Path(a.out)
if out.exists():
    sys.exit(f"refusing to overwrite {out}")

con = duckdb.connect()
con.execute("SET memory_limit='2GB'")
con.execute(f"""CREATE TABLE c AS SELECT *,
  length(regexp_replace(text, '[^\\x{{0621}}-\\x{{064A}}]', '', 'g')) AS ar,
  length(regexp_replace(text, '[^A-Za-z]', '', 'g')) AS la,
  length(regexp_replace(text, '[^\\x{{FB50}}-\\x{{FEFF}}]', '', 'g')) AS pres,
  regexp_matches(text, '(?i)\\b(select|insert|update|create|alter|begin)\\b[^\\n]{{0,80}}\\b(from|into|set|table|index|end)\\b') AS sqlish,
  regexp_matches(text, '(?i)copyright[^\\n]{{0,40}}oracle') AS oracle_c
  FROM read_parquet('{a.chunks}')""")
con.execute("""ALTER TABLE c ADD COLUMN lang VARCHAR;
UPDATE c SET lang = CASE WHEN ar > 2*la THEN 'ar' WHEN la > 2*ar THEN 'en' ELSE 'mixed' END""")

def rows(q):
    cur = con.execute(q); cols = [d[0] for d in cur.description]
    return [dict(zip(cols, r)) for r in cur.fetchall()]

rep = {}
rep["totals"] = rows("""SELECT count(*) chunks, count(DISTINCT source) sources,
  sum(n_chars) chars, sum(sqlish::INT) sql_chunks, sum(pres>0)::INT broken_ar_chunks FROM c""")[0]
rep["by_lang"] = rows("SELECT lang, count(*) chunks, sum(n_chars) chars FROM c GROUP BY 1 ORDER BY 2 DESC")
rep["by_source"] = rows("""SELECT source, count(*) chunks, sum(n_chars) chars,
  mode(lang) lang, round(avg(sqlish::INT),3) sql_share, bool_or(oracle_c) oracle_copyright
  FROM c GROUP BY 1 ORDER BY 2 DESC""")
rep["oracle_copyright_sources"] = sum(r["oracle_copyright"] for r in rep["by_source"])

seen = {r["source"] for r in rep["by_source"]}
dead = []
for f in sorted(Path(a.pdfs).glob("*.pdf")):
    if f.name in seen:
        continue
    try:
        d = pymupdf.open(f); n = len(d)
        txt = "".join(d[i].get_text("text") for i in range(min(n, 5))); d.close()
        dead.append({"source": f.name, "pages": n, "chars_first5": len(txt),
                     "ar_first5": len(re.findall(r"[\u0621-\u064A]", txt)),
                     "pres_first5": len(re.findall(r"[\uFB50-\uFEFF]", txt))})
    except Exception as e:
        dead.append({"source": f.name, "error": str(e)[:200]})
rep["pdfs_without_chunks"] = dead

lsh = MinHashLSH(threshold=a.jaccard, num_perm=64)
src, sig = {}, {}
for cid, s, t in con.execute("SELECT chunk_id, source, text FROM c").fetchall():
    if cid in src:
        continue
    w = re.sub(r"\s+", " ", t.lower())
    m = MinHash(num_perm=64)
    for i in range(0, max(len(w) - 5, 1), 3):
        m.update(w[i:i + 5].encode())
    src[cid], sig[cid] = s, m
    lsh.insert(cid, m)
pairs, near = {}, 0
for cid, m in sig.items():
    hits = [h for h in lsh.query(m) if h != cid]
    if hits:
        near += 1
        for h in hits:
            if src[h] != src[cid]:
                k = tuple(sorted((src[cid], src[h])))
                pairs[k] = pairs.get(k, 0) + 1
rep["near_dup_chunks"] = near
rep["near_dup_source_pairs"] = [{"a": k[0], "b": k[1], "chunk_hits": v}
                                for k, v in sorted(pairs.items(), key=lambda x: -x[1])[:25]]

out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(json.dumps(rep, ensure_ascii=False, indent=1, default=str))
t = rep["totals"]
print(json.dumps({k: rep[k] for k in ("totals", "by_lang", "oracle_copyright_sources", "near_dup_chunks")},
                 ensure_ascii=False, default=str))
print("pdfs_without_chunks:", json.dumps(dead, ensure_ascii=False))
print("top near-dup pairs:", json.dumps(rep["near_dup_source_pairs"][:8], ensure_ascii=False))
print("report:", out)
