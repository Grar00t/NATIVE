#!/usr/bin/env python3
"""Draw tok_eval.json and ab_eval.jsonl into one figure (SVG, then PNG).

  plot_eval.py --dir ~/niyah-data/evals

Only numbers read from those files are drawn. The PNG is rendered from the
SVG with rsvg-convert, inkscape or ImageMagick, whichever is installed.
"""
import argparse
import json
import os
import shutil
import subprocess

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402


def bar(ax, labels, values, title, ylabel, fmt, colors=None):
    xs = range(len(values))
    bars = ax.bar(xs, values, color=colors or "#4C72B0")
    ax.set_xticks(list(xs))
    ax.set_xticklabels(labels, rotation=30, ha="right", fontsize=8)
    ax.set_title(title, fontsize=10)
    ax.set_ylabel(ylabel, fontsize=9)
    ax.spines[["top", "right"]].set_visible(False)
    for b, v in zip(bars, values):
        ax.annotate(fmt.format(v), (b.get_x() + b.get_width() / 2, b.get_height()),
                    ha="center", va="bottom", fontsize=7)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--name", default="niyah_eval")
    a = ap.parse_args()
    tok = json.load(open(os.path.join(a.dir, "tok_eval.json"), encoding="utf-8"))
    ab = [json.loads(l) for l in open(os.path.join(a.dir, "ab_eval.jsonl"), encoding="utf-8")]
    info = tok["info"]
    toks = [r for r in tok["rows"] if r["kind"] == "tokenizer"]
    models = [r for r in tok["rows"] if r["kind"] == "model"]
    names = list(dict.fromkeys(r["model"] for r in ab))
    pal = ["#4C72B0", "#DD8452", "#55A868", "#C44E52"]

    fig, axes = plt.subplots(2, 2, figsize=(12, 8.5))
    bar(axes[0][0], [t["name"] for t in toks], [t["bytes_per_token"] for t in toks],
        "Tokenizer compression (higher = fewer tokens)", "bytes per token", "{:.2f}",
        ["#DD8452" if t["version"] == "v1" else "#4C72B0" for t in toks])
    bar(axes[0][1], [m["name"] for m in models], [m["bits_per_byte"] for m in models],
        "Model bits per byte (lower = better)", "bits per byte", "{:.3f}")
    ax = axes[1][0]
    metrics = [("gen_tok_s", "gen tok/s"), ("words", "words/answer"),
               ("wall_s_incl_load", "wall s (incl. load)")]
    width = 0.8 / len(names)
    for j, n in enumerate(names):
        rs = [r for r in ab if r["model"] == n and r["exit"] == 0]
        vals = [sum(r[k] for r in rs) / len(rs) for k, _ in metrics]
        xs = [i + j * width for i in range(len(metrics))]
        bs = ax.bar(xs, vals, width, label=n, color=pal[j % len(pal)])
        for b, v in zip(bs, vals):
            ax.annotate(f"{v:.1f}", (b.get_x() + b.get_width() / 2, b.get_height()),
                        ha="center", va="bottom", fontsize=7)
    ax.set_xticks([i + width * (len(names) - 1) / 2 for i in range(len(metrics))])
    ax.set_xticklabels([m[1] for m in metrics], fontsize=8)
    ax.set_title(f"A/B on {len(ab) // max(1, len(names))} Arabic prompts: averages", fontsize=10)
    ax.legend(fontsize=8, frameon=False)
    ax.spines[["top", "right"]].set_visible(False)

    ax = axes[1][1]
    ids = list(dict.fromkeys(r["id"] for r in ab))
    for j, n in enumerate(names):
        by = {r["id"]: r for r in ab if r["model"] == n}
        ax.plot(range(len(ids)), [by[i]["repeated_4gram_rate"] if i in by else float("nan") for i in ids],
                marker="o", ms=3, label=f"{n}: repeated 4-grams", color=pal[j % len(pal)])
        ax.plot(range(len(ids)), [by[i]["non_arabic_letter_share"] if i in by else float("nan") for i in ids],
                marker="x", ms=3, ls="--", label=f"{n}: non-Arabic letters", color=pal[j % len(pal)])
    ax.set_xticks(range(len(ids)))
    ax.set_xticklabels(ids, rotation=60, ha="right", fontsize=7)
    ax.set_ylabel("share of answer", fontsize=9)
    ax.set_title("Per prompt: repetition and non-Arabic leakage", fontsize=10)
    ax.legend(fontsize=7, frameon=False)
    ax.spines[["top", "right"]].set_visible(False)

    fig.suptitle(f"Held-out: {os.path.basename(info['eval_file'])}, {info['eval_bytes']:,} bytes "
                 f"({info.get('unseen_lines', '?')} lines not seen in training)", fontsize=10)
    fig.tight_layout()
    svg = os.path.join(a.dir, a.name + ".svg")
    png = os.path.join(a.dir, a.name + ".png")
    fig.savefig(svg)
    if shutil.which("rsvg-convert"):
        subprocess.run(["rsvg-convert", "-d", "150", "-p", "150", "-o", png, svg], check=True)
    elif shutil.which("inkscape"):
        subprocess.run(["inkscape", svg, "--export-type=png", f"--export-filename={png}", "--export-dpi=150"], check=True)
    else:
        subprocess.run(["magick", "-density", "150", svg, png], check=True)
    print(svg)
    print(png)


if __name__ == "__main__":
    main()
