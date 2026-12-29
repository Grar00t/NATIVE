#!/usr/bin/env python3
"""Author-disjoint Hindawi train/heldout export for Niyah.

Heldout authors are chosen in sha256("niyah-hindawi-author-v1:<author>") order,
only from authors that are neither in --contaminated (selection.csv, all rows)
nor empty. Every book by a heldout author goes to heldout; every other book to
train. Lines: tashkeel/tatweel stripped, lines whose letters are < 60% Arabic
dropped, lines found in --exclude dropped. Refuses to overwrite anything."""
import argparse, collections, csv, hashlib, json, re, sys, unicodedata
from pathlib import Path
import pyarrow as pa, pyarrow.ipc as ipc

TASHKEEL = re.compile(r"[\u0610-\u061A\u064B-\u065F\u0670\u06D6-\u06ED\u0640]")
AR = re.compile(r"[\u0621-\u064A]")
LETTER = re.compile(r"[^\W\d_]")
SALT = "niyah-hindawi-author-v1:"
AUTHOR_FOLD = str.maketrans({"إ": "ا", "أ": "ا", "آ": "ا", "ٱ": "ا", "ى": "ي", "ة": "ه", "ؤ": "و", "ئ": "ي"})

def author_key(name):
    """Identity of an author: NFKC, no tashkeel/tatweel, folded alef/ya/ta-marbuta/hamza seats,
    punctuation to spaces. 'إبراهيم رَمزي' and 'إبراهيم رمزي' are the same author."""
    s = TASHKEEL.sub("", unicodedata.normalize("NFKC", name or "")).translate(AUTHOR_FOLD)
    s = re.sub(r"\([^)]*\)", " ", s)  # "ألف ليلة وليلة (الجزء الثاني)" -> same work as the other parts
    s = re.sub(r"[^\w\u0600-\u06ff]+", " ", s)
    return re.sub(r"\s+", " ", s).strip()

p = argparse.ArgumentParser()
p.add_argument("arrow")
p.add_argument("--contaminated", required=True, help="selection.csv; all its authors are barred from heldout")
p.add_argument("--exclude", action="append", default=[])
p.add_argument("--out-dir", required=True)
p.add_argument("--held-min-bytes", type=int, default=6_000_000)
p.add_argument("--held-max-bytes", type=int, default=8_000_000)
p.add_argument("--held-min-books", type=int, default=17)
p.add_argument("--held-max-books", type=int, default=25)
p.add_argument("--held-max-books-per-author", type=int, default=2,
               help="authors with more books stay entirely in train, keeping heldout diverse")
p.add_argument("--min-ar-share", type=float, default=0.6)
a = p.parse_args()

out = Path(a.out_dir)
files = {"train": out / "hindawi_train.txt", "heldout": out / "hindawi_heldout.txt",
         "manifest": out / "manifest.csv", "report": out / "export.json"}
for f in files.values():
    if f.exists():
        sys.exit(f"refusing to overwrite {f}")
out.mkdir(parents=True, exist_ok=True)

def key(line):
    return re.sub(r"\s+", " ", TASHKEEL.sub("", line)).strip()
exclude = set()
for e in a.exclude:
    with open(e, encoding="utf-8") as fh:
        exclude.update(key(l) for l in fh if l.strip())

with pa.memory_map(a.arrow, "r") as src:
    batches = list(ipc.open_stream(src))
    meta, texts = [], []
    for b in batches:
        cols = {c: b.column(c).to_pylist() for c in
                ("booknr", "author", "category.main", "wc", "translation", "origlang")}
        tcol = b.column("text")
        for i in range(b.num_rows):
            meta.append({k: cols[k][i] for k in cols})
            texts.append(tcol[i].as_py() or "")

nr_author = {m["booknr"]: author_key(m["author"]) for m in meta}
contam_rows = list(csv.DictReader(open(a.contaminated, encoding="utf-8")))
contam_authors = {nr_author[int(r["booknr"])] for r in contam_rows}

drop = collections.Counter()
clean = []
for m, text in zip(meta, texts):
    kept = []
    for line in text.splitlines():
        line = TASHKEEL.sub("", line.strip())
        if not line:
            continue
        letters = len(LETTER.findall(line))
        if letters and len(AR.findall(line)) / letters < a.min_ar_share:
            drop["non_arabic_lines"] += 1; continue
        if exclude and key(line) in exclude:
            drop["excluded_overlap_lines"] += 1; continue
        kept.append(line)
    body = "\n".join(kept)
    clean.append(body)
    if not kept:
        drop["empty_books"] += 1

by_author = collections.defaultdict(list)
for idx, m in enumerate(meta):
    if clean[idx]:
        by_author[author_key(m["author"])].append(idx)

def nbytes(idx):
    return len(clean[idx].encode("utf-8")) + 2

held_authors, held_idx, held_bytes = [], [], 0
candidates = sorted((au for au in by_author if au and au not in contam_authors),
                    key=lambda au: hashlib.sha256((SALT + au).encode()).hexdigest())
for au in candidates:
    if held_bytes >= a.held_min_bytes and len(held_idx) >= a.held_min_books:
        break
    books = by_author[au]
    if len(books) > a.held_max_books_per_author:
        continue
    add = sum(nbytes(i) for i in books)
    if held_bytes + add > a.held_max_bytes or len(held_idx) + len(books) > a.held_max_books:
        continue
    held_authors.append(au); held_idx += books; held_bytes += add
held_set = set(held_idx)
held_author_set = set(held_authors)
train_idx = [i for i in range(len(meta)) if clean[i] and i not in held_set]

stats = {}
with open(files["manifest"], "w", encoding="utf-8", newline="") as mf:
    w = csv.DictWriter(mf, fieldnames=["split", "booknr", "author", "category", "wc", "translation",
                                       "origlang", "text_bytes", "text_sha256"])
    w.writeheader()
    for split, idxs in (("heldout", held_idx), ("train", train_idx)):
        s = {"books": 0, "authors": set(), "lines": 0, "chars": 0}
        with open(files[split], "w", encoding="utf-8", newline="\n") as fh:
            for i in idxs:
                body = clean[i]; m = meta[i]
                fh.write(body + "\n\n")
                raw = body.encode("utf-8")
                s["books"] += 1; s["authors"].add(author_key(m["author"]))
                s["lines"] += body.count("\n") + 1; s["chars"] += len(body) + 2
                w.writerow({"split": split, "booknr": m["booknr"], "author": m["author"] or "",
                            "category": m["category.main"], "wc": m["wc"], "translation": m["translation"],
                            "origlang": m["origlang"], "text_bytes": len(raw),
                            "text_sha256": hashlib.sha256(raw).hexdigest()})
        s["authors"] = len(s["authors"]); s["bytes"] = files[split].stat().st_size
        stats[split] = s

train_authors = {author_key(meta[i]["author"]) for i in train_idx}
checks = {
    "book_overlap": len({meta[i]["booknr"] for i in held_idx} & {meta[i]["booknr"] for i in train_idx}),
    "author_overlap": len(held_author_set & train_authors),
    "heldout_authors_in_selection_csv": len(held_author_set & contam_authors),
    "diacritics_train": len(TASHKEEL.findall(files["train"].read_text(encoding="utf-8"))),
    "diacritics_heldout": len(TASHKEEL.findall(files["heldout"].read_text(encoding="utf-8"))),
}
rep = {"input_arrow": a.arrow, "strip_tashkeel": 1,
       "split_rule": "author-disjoint; heldout authors taken in sha256(salt+author) order, "
                     "skipping empty authors and all authors of --contaminated, until byte/book targets",
       "hash_salt": SALT, "author_key": "NFKC + strip tashkeel/tatweel + fold أإآٱ→ا ى→ي ة→ه ؤ→و ئ→ي + punct→space + drop (parenthesised) parts", "contaminated_csv": a.contaminated,
       "contaminated_authors": len(contam_authors), "exclude_files": a.exclude,
       "min_ar_share": a.min_ar_share,
       "held_max_books_per_author": a.held_max_books_per_author,
       "targets": {"bytes": [a.held_min_bytes, a.held_max_bytes], "books": [a.held_min_books, a.held_max_books]},
       "heldout_authors": held_authors, "heldout_author_spellings": sorted({meta[i]["author"] for i in held_idx}), "splits": stats, "dropped": dict(drop), "checks": checks}
files["report"].write_text(json.dumps(rep, ensure_ascii=False, indent=1))
print(json.dumps({k: rep[k] for k in ("splits", "dropped", "checks")}, ensure_ascii=False))
