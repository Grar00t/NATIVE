#!/usr/bin/env python3
"""Side-by-side generation check for Niyah checkpoints.

Same prompts, same decoding, every model. Prompts: tools/niyah_eval/prompts_ar.jsonl
plus continuation prompts cut from the two held-out sets (government/web and
Hindawi books). Decoding: greedy and temperature 0.7 / seed 3.
Per output it measures: word-level repeated 4-gram rate, distinct-2, share of
words not in the training lexicon (words seen >= 3 times in the training text),
and non-Arabic letters. Writes gen_compare.md (to read) and gen_compare.json."""
import argparse, collections, json, re, subprocess, sys
from pathlib import Path

TASHKEEL = re.compile(r"[\u0610-\u061A\u064B-\u065F\u0670\u06D6-\u06ED\u0640]")
AR_WORD = re.compile(r"[\u0621-\u064A]+")
LETTER = re.compile(r"[^\W\d_]")
AR = re.compile(r"[\u0621-\u064A]")

p = argparse.ArgumentParser()
p.add_argument("--niyah", required=True)
p.add_argument("--tokenizer", required=True)
p.add_argument("--model", action="append", required=True, help="name=path.ckpt")
p.add_argument("--prompts", required=True)
p.add_argument("--heldout", action="append", default=[], help="name=file, 6 continuation prompts each")
p.add_argument("--lexicon-text", action="append", default=[])
p.add_argument("--lexicon-cache", required=True)
p.add_argument("--out-dir", required=True)
p.add_argument("--max-new-tokens", type=int, default=100)
a = p.parse_args()
out = Path(a.out_dir); out.mkdir(parents=True, exist_ok=True)
for f in ("gen_compare.md", "gen_compare.json"):
    if (out / f).exists():
        sys.exit(f"refusing to overwrite {out / f}")

def words(t):
    return AR_WORD.findall(TASHKEEL.sub("", t))

cache = Path(a.lexicon_cache)
if cache.exists():
    lex = set(cache.read_text(encoding="utf-8").split("\n"))
else:
    c = collections.Counter()
    for f in a.lexicon_text:
        with open(f, encoding="utf-8", errors="ignore") as fh:
            for line in fh:
                c.update(words(line))
    lex = {w for w, n in c.items() if n >= 3}
    cache.write_text("\n".join(sorted(lex)), encoding="utf-8")
print("lexicon words (>=3 occurrences):", len(lex), flush=True)

prompts = [json.loads(l) for l in open(a.prompts, encoding="utf-8") if l.strip()]
for spec in a.heldout:
    name, path = spec.split("=", 1)
    lines = [l.strip() for l in open(path, encoding="utf-8") if len(l.strip()) > 120]
    step = max(len(lines) // 6, 1)
    for i in range(6):
        ws = lines[i * step].split()
        prompts.append({"id": f"{name}_{i+1:02d}", "kind": name, "prompt": " ".join(ws[:12])})

def generate(ckpt, prompt, temp, seed):
    r = subprocess.run([a.niyah, "run", "--tokenizer", a.tokenizer, "--checkpoint", ckpt,
                        "--prompt", prompt, "--max-new-tokens", str(a.max_new_tokens),
                        "--temperature", str(temp), "--seed", str(seed)],
                       capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
    lines = r.stdout.splitlines()
    body = [l for l in lines if not l.startswith("execution_status=")]
    return r.returncode, "\n".join(body).strip()

def metrics(t):
    w = words(t)
    grams4 = [tuple(w[i:i + 4]) for i in range(len(w) - 3)]
    grams2 = [tuple(w[i:i + 2]) for i in range(len(w) - 1)]
    letters = LETTER.findall(t)
    return {
        "words": len(w),
        "rep4": round(1 - len(set(grams4)) / len(grams4), 4) if grams4 else 0.0,
        "distinct2": round(len(set(grams2)) / len(grams2), 4) if grams2 else 0.0,
        "oov": round(sum(x not in lex for x in w) / len(w), 4) if w else 1.0,
        "non_ar_letters": len(letters) - sum(1 for ch in letters if AR.match(ch)),
        "bad_utf8": t.count("\ufffd"),
    }

models = [m.split("=", 1) for m in a.model]
modes = [("greedy", 0, 1), ("t0.7", 0.7, 3)]
rows = []
for pr in prompts:
    for mode, temp, seed in modes:
        for name, ckpt in models:
            rc, text = generate(ckpt, pr["prompt"], temp, seed)
            rows.append({"id": pr["id"], "kind": pr["kind"], "prompt": pr["prompt"], "mode": mode,
                         "model": name, "rc": rc, "text": text, **metrics(text)})
    print("done", pr["id"], flush=True)

(out / "gen_compare.json").write_text(json.dumps(rows, ensure_ascii=False, indent=1), encoding="utf-8")

def avg(rs, k):
    return round(sum(r[k] for r in rs) / len(rs), 4) if rs else 0.0
kinds = sorted({r["kind"] for r in rows})
md = ["# Niyah generation comparison", "",
      "Same prompts and decoding for every model. rep4 = repeated 4-word sequences (lower is better); "
      "distinct2 = unique word pairs (higher is better); oov = words never seen 3+ times in training "
      "(broken or invented words; lower is better).", ""]
md.append("| group | mode | model | rep4 | distinct2 | oov | non-Arabic letters | broken bytes | failures |")
md.append("|---|---|---|---|---|---|---|---|---|")
summary = []
for kind in ["ALL"] + kinds:
    for mode, _, _ in modes:
        for name, _ in models:
            rs = [r for r in rows if r["mode"] == mode and r["model"] == name and (kind == "ALL" or r["kind"] == kind)]
            s = {"group": kind, "mode": mode, "model": name, "rep4": avg(rs, "rep4"),
                 "distinct2": avg(rs, "distinct2"), "oov": avg(rs, "oov"),
                 "non_ar": sum(r["non_ar_letters"] for r in rs), "bad_utf8": sum(r["bad_utf8"] for r in rs), "fail": sum(r["rc"] != 0 for r in rs)}
            summary.append(s)
            md.append(f"| {kind} | {mode} | {name} | {s['rep4']} | {s['distinct2']} | {s['oov']} | {s['non_ar']} | {s['bad_utf8']} | {s['fail']} |")
md += ["", "## Outputs", ""]
for pr in prompts:
    md.append(f"### {pr['id']} ({pr['kind']})")
    md.append(f"**Prompt:** {pr['prompt']}")
    md.append("")
    for mode, _, _ in modes:
        for name, _ in models:
            r = next(x for x in rows if x["id"] == pr["id"] and x["mode"] == mode and x["model"] == name)
            md.append(f"- **{name} / {mode}** (rep4 {r['rep4']}, oov {r['oov']}): {r['text'].replace(chr(10), ' ⏎ ')}")
    md.append("")
(out / "gen_compare.md").write_text("\n".join(md), encoding="utf-8")
for s in summary:
    if s["group"] == "ALL" or s["mode"] == "greedy":
        print(s)
print("wrote", out / "gen_compare.md")
