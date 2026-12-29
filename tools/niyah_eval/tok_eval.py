#!/usr/bin/env python3
"""Compare tokenizers (compression) and tokenizer+model pairs (bits per byte)
on the same held-out text.

  tok_eval.py --heldout heldout_arabic_clean.txt --exclude-seen train.txt \
      --tok v1_8k=PATH --tok v2_8k=PATH ... \
      --model m_v1=TOK:CKPT --model m_v2=TOK:CKPT ... \
      --out-dir ~/niyah-data/evals

Bytes per token depends on the tokenizer only. Bits per byte needs a model
and is the only loss number that compares models with different tokenizers:
both count the same bytes. --exclude-seen drops held-out lines whose
normalized text also appears in any listed training file, so no model is
scored on text it trained on. Writes tok_eval.csv and tok_eval.json.
"""
import argparse
import csv
import json
import os
import subprocess
import sys

import duckdb

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def norm_sql():
    src = open(os.path.join(HERE, "corpus_audit.py"), encoding="utf-8").read()
    return src.split('NORM_SQL = r"""')[1].split('"""')[0]


def build_tokbench(build_dir):
    lib = os.path.join(build_dir, "libniyah.a")
    if not os.path.exists(lib):
        sys.exit(f"missing {lib}: build the engine first")
    out = os.path.join(ROOT, "build", "niyah_eval", "tokbench")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-I", os.path.join(ROOT, "engine", "include"),
                    os.path.join(HERE, "tokbench.c"), lib, "-lpthread", "-lm", "-o", out], check=True)
    return out


def unseen_heldout(heldout, seen_files, out_path):
    con = duckdb.connect()
    con.execute(norm_sql())
    seen = set()
    for p in seen_files:
        text = open(p, "rb").read().decode("utf-8", errors="ignore")
        con.execute("CREATE OR REPLACE TABLE s AS SELECT DISTINCT norm(unnest(string_split(?, chr(10)))) AS n", [text])
        seen.update(r[0] for r in con.execute("SELECT n FROM s WHERE n <> ''").fetchall())
    kept = dropped = 0
    prev_empty = True
    with open(heldout, encoding="utf-8") as f, open(out_path, "w", encoding="utf-8") as o:
        for line in f:
            line = line.rstrip("\n")
            if line == "":
                if not prev_empty:
                    o.write("\n")
                prev_empty = True
                continue
            n = con.execute("SELECT norm(?)", [line]).fetchone()[0]
            if n in seen:
                dropped += 1
                continue
            o.write(line + "\n")
            prev_empty = False
            kept += 1
    return kept, dropped


def parse_kv(lines):
    d = {}
    for ln in lines.splitlines():
        if "=" in ln:
            k, v = ln.split("=", 1)
            d[k.strip()] = v.strip()
    return d


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--heldout", required=True)
    ap.add_argument("--exclude-seen", action="append", default=[])
    ap.add_argument("--tok", action="append", default=[], help="NAME=PATH")
    ap.add_argument("--model", action="append", default=[], help="NAME=TOK:CKPT")
    ap.add_argument("--engine-build", default=os.path.join(ROOT, "build", "engine-omp"))
    ap.add_argument("--out-dir", required=True)
    a = ap.parse_args()
    os.makedirs(a.out_dir, exist_ok=True)

    evalfile = a.heldout
    info = {"heldout": a.heldout}
    if a.exclude_seen:
        evalfile = os.path.join(a.out_dir, "heldout_unseen.txt")
        kept, dropped = unseen_heldout(a.heldout, a.exclude_seen, evalfile)
        info.update({"exclude_seen": a.exclude_seen, "unseen_lines": kept, "seen_lines_dropped": dropped})
    info["eval_file"] = evalfile
    info["eval_bytes"] = os.path.getsize(evalfile)

    tokbench = build_tokbench(a.engine_build)
    rows = []
    for spec in a.tok:
        name, path = spec.split("=", 1)
        out = subprocess.run([tokbench, "encode", path, evalfile, "1"], capture_output=True, text=True, check=True).stdout
        kv = dict(x.split("=", 1) for x in out.split() if "=" in x)
        rows.append({"kind": "tokenizer", "name": name, "path": path,
                     "version": out.split()[1], "bytes": int(kv["bytes"]), "tokens": int(kv["tokens"]),
                     "bytes_per_token": float(kv["bytes_per_token"]), "tokens_per_kb": float(kv["tokens_per_kb"])})
    niyah = os.path.join(a.engine_build, "niyah")
    for spec in a.model:
        name, pair = spec.split("=", 1)
        tok, ckpt = pair.split(":", 1)
        r = subprocess.run([niyah, "eval", "--tokenizer", tok, "--checkpoint", ckpt, "--heldout", evalfile],
                           capture_output=True, text=True)
        kv = parse_kv(r.stdout)
        if r.returncode != 0 or "bits_per_byte" not in kv:
            sys.exit(f"eval failed for {name}: {r.stdout[-400:]} {r.stderr[-400:]}")
        rows.append({"kind": "model", "name": name, "tokenizer": tok, "checkpoint": ckpt,
                     "tokens": int(kv["token_count"]), "bits_per_token": float(kv["bits_per_token"]),
                     "bits_per_byte": float(kv["bits_per_byte"]),
                     "baseline_bits_per_byte": float(kv["baseline_bits_per_byte"]),
                     "byte_denominator": int(kv["byte_denominator"])})

    with open(os.path.join(a.out_dir, "tok_eval.json"), "w", encoding="utf-8") as f:
        json.dump({"info": info, "rows": rows}, f, ensure_ascii=False, indent=1)
    keys = sorted({k for r in rows for k in r})
    with open(os.path.join(a.out_dir, "tok_eval.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=keys)
        w.writeheader()
        w.writerows(rows)
    print(json.dumps(info, ensure_ascii=False))
    for r in rows:
        if r["kind"] == "tokenizer":
            print(f"TOK   {r['name']:12} v{r['version'][-1]} bytes/token={r['bytes_per_token']:.3f} tokens/KB={r['tokens_per_kb']:.1f}")
        else:
            print(f"MODEL {r['name']:12} bpb={r['bits_per_byte']:.4f} (unigram baseline {r['baseline_bits_per_byte']:.4f})")


if __name__ == "__main__":
    main()
