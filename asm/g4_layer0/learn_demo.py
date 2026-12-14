"""Continual learning outside the frozen weights, with asm/build/continual_lora.

The base matrix WQ (16x16, from the native attention model) is frozen. Only a
rank-2 adapter B.A is trained. Two tests:
  1. a new rule the frozen weights cannot express, with replay of old behaviour
  2. a rule that contradicts old behaviour: the adapter must refuse it
Usage: learn_demo.py REPO_ROOT WORKDIR
"""
import os, subprocess, sys
import numpy as np

root, work = sys.argv[1], sys.argv[2]
BIN = f"{root}/asm/build/continual_lora"
os.chdir(work)
os.makedirs("data", exist_ok=True)
for f in ("corpus.txt", "heldout.txt"):
    open(f"data/{f}", "wb").write(open(f"{root}/asm/data/{f}", "rb").read())
subprocess.run(["cc", "-static", "-nostdlib", "-no-pie", "-Wl,-z,noexecstack",
                "-Wa,--defsym,EXPORT_WEIGHTS=1,--defsym,EPOCHS=4", "-o", "export",
                f"{root}/asm/src/attention_lm.s"], check=True)
open("base.f32", "wb").write(subprocess.run(["./export"], capture_output=True, check=True).stdout[-38464:])

WQ = np.frombuffer(open("base.f32", "rb").read(), "<f4", 256, 35392).reshape(16, 16).astype(np.float64)
rng = np.random.default_rng(7)

def make_rule(mask):
    u = rng.uniform(-1, 1, 16); v = rng.uniform(-1, 1, 16) * mask
    return u * 0.9 / np.abs(u).max(), v * 0.9 / np.abs(v).max()

def sample(n, dims, rule=None):
    x = np.zeros((n, 16)); x[:, dims] = rng.uniform(-1, 1, (n, len(dims)))
    y = x @ WQ.T + (np.outer(x @ rule[1], rule[0]) if rule else 0)
    return x.astype("<f4"), y.astype("<f4")

def save(path, x, y):
    open(path, "wb").write(b"".join(a.tobytes() + b.tobytes() for a, b in zip(x, y)))

def error(adapter, x, y):
    p = []
    for xi in x:
        open("x.f32", "wb").write(xi.tobytes())
        out = subprocess.run([BIN, "predict", "base.f32", adapter, "x.f32"], capture_output=True, check=True).stdout
        p.append(np.frombuffer(out, "<f4"))
    return float(np.mean(0.5 * np.sum((np.array(p, dtype=np.float64) - y) ** 2, axis=1)))

def run(title, rule, new_dims, rounds):
    if os.path.exists("a0.lora"): os.remove("a0.lora")
    subprocess.run([BIN, "init", "base.f32", "a0.lora"], check=True)
    test_new, test_old = sample(100, new_dims, rule), sample(100, range(8))
    print(f"\n{title}")
    print("  round  update     new rule error  old behaviour error   (100 unseen inputs each)")
    adapter = "a0.lora"
    print(f"  {0:5d}  {'-':9s}  {error(adapter, *test_new):14.4f}  {error(adapter, *test_old):19.6f}")
    for r in range(1, rounds + 1):
        save("new.f32", *sample(16, new_dims, rule)); save("replay.f32", *sample(16, range(8)))
        nxt = f"a{r}.lora"
        if os.path.exists(nxt): os.remove(nxt)
        ok = subprocess.run([BIN, "update", "base.f32", adapter, "new.f32", "replay.f32", nxt, "4"],
                            capture_output=True).returncode == 0
        if ok: adapter = nxt
        print(f"  {r:5d}  {'accepted' if ok else 'refused':9s}  {error(adapter, *test_new):14.4f}  {error(adapter, *test_old):19.6f}")
    return adapter

mask_hi = np.r_[np.zeros(8), np.ones(8)]
rule = make_rule(mask_hi)
final = run("Test 1: new rule on inputs 9-16, old behaviour on inputs 1-8 must stay", rule, range(8, 16), 6)
P = np.frombuffer(open(final, "rb").read()[64 + 38464:64 + 38464 + 256], "<f4").astype(np.float64)
D = P[32:].reshape(16, 2) @ P[:32].reshape(2, 16)
T = np.outer(*rule)
print(f"  adapter vs hidden rule: relative error {np.linalg.norm(D - T) / np.linalg.norm(T):.2e}")
run("Test 2: a rule that contradicts old behaviour (same inputs)", make_rule(np.ones(16)), range(16), 4)
