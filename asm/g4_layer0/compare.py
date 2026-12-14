import sys, numpy as np
a = np.fromfile(sys.argv[1], "<f4").astype(np.float64).reshape(-1, 5376)
r = np.fromfile(sys.argv[2], "<f8").reshape(-1, 5376)
rel = np.linalg.norm(a - r, axis=1) / np.linalg.norm(r, axis=1)
print(f"values compared: {a.size}")
print(f"relative error: {rel.max():.2e}")
print("asm:      ", np.array2string(a[1,:6], precision=5))
print("reference:", np.array2string(r[1,:6], precision=5))
