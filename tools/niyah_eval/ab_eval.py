#!/usr/bin/env python3
"""A/B the same Arabic prompts on two or more GGUF models with llama-cli.

  ab_eval.py --llama-cli ~/llama.cpp/build/bin/llama-cli \
      --model niyah_v2=/path/niyah-v2-Q8_0.gguf --model base=/path/base-Q8_0.gguf \
      --prompts prompts_ar.jsonl --out-dir ~/niyah-data/evals

Greedy decoding (temp 0, fixed seed), thinking off, one process per prompt.
Per answer it records: wall time (includes model load), prompt and generation
speed as llama-cli prints them, answer length, repeated 4-gram rate,
share of letters that are not Arabic, and Persian/Urdu/Kurdish letter count.
No quality score is computed: read the answers in ab_eval.jsonl.
"""
import argparse
import csv
import json
import os
import re
import subprocess
import time

ARABIC = re.compile(r"[\u0621-\u064A\u0671-\u06D3]")
OTHER_SCRIPT = re.compile(r"[\u06CC\u06A9\u06D2\u06C1\u06BE\u06BA\u0679\u0688\u0691\u067D\u06B3\u068D"
                          r"\u0681\u0685\u0689\u0693\u0696\u069A\u06AB\u06BC\u06D0\u06CD\u06D5\u06C6"
                          r"\u06CE\u06B5\u0695\u06CA\u06C0\u06AA\u068F\u06BB\u06AD\u06C7\u06C8\u06CB"
                          r"\u067E\u0686\u0698\u06AF\u06F0-\u06F9]")
SPEED = re.compile(r"\[ Prompt: ([0-9.]+) t/s \| Generation: ([0-9.]+) t/s \]")


def metrics(text):
    words = re.findall(r"\w+", text)
    grams = [tuple(words[i:i + 4]) for i in range(len(words) - 3)]
    letters = [c for c in text if c.isalpha()]
    arabic = sum(1 for c in letters if ARABIC.match(c))
    return {
        "chars": len(text), "words": len(words),
        "repeated_4gram_rate": 1 - len(set(grams)) / len(grams) if grams else 0.0,
        "non_arabic_letter_share": 1 - arabic / len(letters) if letters else 0.0,
        "other_script_letters": len(OTHER_SCRIPT.findall(text)),
        "latin_letters": len(re.findall(r"[A-Za-z]", text)),
    }


def answer_of(stdout, prompt):
    # llama-cli echoes the user turn as "> PROMPT"; the answer runs to the speed line
    start = stdout.rfind("> " + prompt)
    body = stdout[start + 2 + len(prompt):] if start >= 0 else stdout
    end = body.find("[ Prompt:")
    return (body[:end] if end >= 0 else body).strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--llama-cli", required=True)
    ap.add_argument("--model", action="append", required=True, help="NAME=PATH.gguf")
    ap.add_argument("--prompts", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--n-predict", type=int, default=320)
    ap.add_argument("--ctx", type=int, default=4096)
    ap.add_argument("--seed", type=int, default=7)
    a = ap.parse_args()
    prompts = [json.loads(l) for l in open(a.prompts, encoding="utf-8") if l.strip()]
    os.makedirs(a.out_dir, exist_ok=True)
    rows = []
    # prompts outer, models inner: both models see the same machine load over time
    for p in prompts:
        for spec in a.model:
            name, path = spec.split("=", 1)
            cmd = [a.llama_cli, "-m", path, "-ngl", "99", "-c", str(a.ctx), "-n", str(a.n_predict),
                   "--temp", "0", "--seed", str(a.seed), "-st", "-rea", "off", "--no-display-prompt",
                   "-p", p["prompt"]]
            t0 = time.monotonic()
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
            wall = time.monotonic() - t0
            sp = SPEED.findall(r.stdout)
            ans = answer_of(r.stdout, p["prompt"])
            row = {"model": name, "gguf": path, "id": p["id"], "kind": p["kind"], "prompt": p["prompt"],
                   "exit": r.returncode, "wall_s_incl_load": round(wall, 2),
                   "prompt_tok_s": float(sp[-1][0]) if sp else None,
                   "gen_tok_s": float(sp[-1][1]) if sp else None,
                   **metrics(ans), "answer": ans}
            rows.append(row)
            print(f"{name:10} {p['id']:9} exit={r.returncode} wall={wall:5.1f}s gen={row['gen_tok_s']} "
                  f"rep4={row['repeated_4gram_rate']:.3f} nonar={row['non_arabic_letter_share']:.3f}", flush=True)
    with open(os.path.join(a.out_dir, "ab_eval.jsonl"), "w", encoding="utf-8") as f:
        for r in rows:
            f.write(json.dumps(r, ensure_ascii=False) + "\n")
    cols = [k for k in rows[0] if k not in ("answer", "prompt", "gguf")]
    with open(os.path.join(a.out_dir, "ab_eval.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=cols, extrasaction="ignore")
        w.writeheader()
        w.writerows(rows)
    summary = {}
    for name in dict.fromkeys(r["model"] for r in rows):
        rs = [r for r in rows if r["model"] == name and r["exit"] == 0]
        avg = lambda k: sum(r[k] for r in rs if r[k] is not None) / max(1, sum(1 for r in rs if r[k] is not None))
        summary[name] = {"answers": len(rs), "failed": sum(1 for r in rows if r["model"] == name) - len(rs),
                         **{k: round(avg(k), 4) for k in ("wall_s_incl_load", "prompt_tok_s", "gen_tok_s", "words",
                                                          "repeated_4gram_rate", "non_arabic_letter_share",
                                                          "other_script_letters", "latin_letters")}}
    with open(os.path.join(a.out_dir, "ab_eval_summary.json"), "w", encoding="utf-8") as f:
        json.dump(summary, f, ensure_ascii=False, indent=1)
    print(json.dumps(summary, ensure_ascii=False, indent=1))


if __name__ == "__main__":
    main()
