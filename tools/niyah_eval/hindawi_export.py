#!/usr/bin/env python3
"""Export Hindawi .arrow shards to Niyah plain-text train/heldout files.
Split is by book (hash of booknr), never by line, so no book is in both.
Lines that already appear in --exclude (e.g. heldout_unseen.txt) are dropped.
Refuses to overwrite outputs."""
import argparse, json, re, sys
from pathlib import Path
import pyarrow as pa, pyarrow.ipc as ipc, xxhash

TASHKEEL = re.compile(r"[\u0610-\u061A\u064B-\u065F\u0670\u06D6-\u06ED\u0640]")
AR = re.compile(r"[\u0621-\u064A]")
LETTER = re.compile(r"[^\W\d_]")

p = argparse.ArgumentParser()
p.add_argument("arrow", nargs="+")
p.add_argument("--out-dir", required=True)
p.add_argument("--heldout-every", type=int, default=50, help="1 book in N goes to heldout")
p.add_argument("--strip-tashkeel", type=int, default=1)
p.add_argument("--exclude", action="append", default=[])
p.add_argument("--min-ar-share", type=float, default=0.6)
a = p.parse_args()

out = Path(a.out_dir); out.mkdir(parents=True, exist_ok=True)
paths = {k: out / f"hindawi_{k}.txt" for k in ("train", "heldout")}
rep_path = out / "hindawi_export.json"
for f in [*paths.values(), rep_path]:
    if f.exists():
        sys.exit(f"refusing to overwrite {f}")

def norm_key(line):
    return re.sub(r"\s+", " ", TASHKEEL.sub("", line)).strip()

exclude = set()
for e in a.exclude:
    with open(e, encoding="utf-8") as fh:
        exclude.update(norm_key(l) for l in fh if l.strip())

st = {k: {"books": 0, "lines": 0, "chars": 0} for k in paths}
drop = {"non_arabic": 0, "excluded_overlap": 0, "empty_books": 0}
seen_books = set()
fh = {k: open(v, "w", encoding="utf-8") for k, v in paths.items()}
for arrow in a.arrow:
    with pa.memory_map(arrow, "r") as src:
        for batch in ipc.open_stream(src):
            nrs = batch.column("booknr").to_pylist()
            for i, nr in enumerate(nrs):
                if nr in seen_books:
                    continue
                seen_books.add(nr)
                text = batch.column("text")[i].as_py() or ""
                split = "heldout" if xxhash.xxh64(str(nr).encode()).intdigest() % a.heldout_every == 0 else "train"
                kept = []
                for line in text.splitlines():
                    line = line.strip()
                    if not line:
                        continue
                    if a.strip_tashkeel:
                        line = TASHKEEL.sub("", line)
                    letters = len(LETTER.findall(line))
                    if letters and len(AR.findall(line)) / letters < a.min_ar_share:
                        drop["non_arabic"] += 1
                        continue
                    if exclude and norm_key(line) in exclude:
                        drop["excluded_overlap"] += 1
                        continue
                    kept.append(line)
                if not kept:
                    drop["empty_books"] += 1
                    continue
                body = "\n".join(kept) + "\n\n"
                fh[split].write(body)
                s = st[split]; s["books"] += 1; s["lines"] += len(kept); s["chars"] += len(body)
for f in fh.values():
    f.close()
rep = {"inputs": a.arrow, "strip_tashkeel": a.strip_tashkeel, "heldout_every": a.heldout_every,
       "splits": st, "dropped": drop,
       "bytes": {k: v.stat().st_size for k, v in paths.items()}}
rep_path.write_text(json.dumps(rep, ensure_ascii=False, indent=1))
print(json.dumps(rep, ensure_ascii=False))
