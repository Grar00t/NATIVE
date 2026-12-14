"""Compare g4_forward's 60-layer logits (FP32) with reference.py's (float64).
Usage: compare_logits.py asm.f32 ref.f64"""
import sys
import numpy as np
a = np.fromfile(sys.argv[1], "<f4").astype(np.float64)
r = np.fromfile(sys.argv[2], "<f8")
print(f"logits relative error: {np.linalg.norm(a - r) / np.linalg.norm(r):.2e}")
for name, v in (("asm", a), ("reference", r)):
    top = np.argsort(-v)[:5]
    print(f"{name:9s} top 5: " + "  ".join(f"{t}:{v[t]:.4f}" for t in top))
