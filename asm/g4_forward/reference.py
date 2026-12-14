"""Float64 reference for the first N layers of google/gemma-4-31B-it (and the
head when N = 60), transcribed from transformers' modeling_gemma4.py and
modeling_rope_utils.py. Reads tensors through the shards' own headers.
Usage: reference.py SHARD1 SHARD2 N tokens.u32 out.f64"""
import json, struct, sys
import numpy as np

s1, s2, N, tokfile, outfile = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5]
H, NH, FF, EPS, V = 5376, 32, 21504, 1e-6, 262144
idx = {}
for path in (s1, s2):
    f = open(path, "rb"); hl = struct.unpack("<Q", f.read(8))[0]
    for n, m in json.loads(f.read(hl)).items():
        if n != "__metadata__": idx[n] = (f, 8 + hl + m["data_offsets"][0], m["shape"])

def bf16(raw):
    return (np.frombuffer(raw, "<u2").astype(np.uint32) << 16).view(np.float32).astype(np.float64)

def vec(name):
    f, off, shape = idx[name]; f.seek(off); return bf16(f.read(2 * int(np.prod(shape))))

def linear(x, name, chunk=2048):
    f, off, (out, inp) = idx[name]; y = np.empty((x.shape[0], out))
    for r in range(0, out, chunk):
        n = min(chunk, out - r); f.seek(off + r * inp * 2)
        y[:, r:r + n] = x @ bf16(f.read(n * inp * 2)).reshape(n, inp).T
    return y

def rmsnorm(x, w=None):
    y = x * np.power(np.mean(x * x, -1, keepdims=True) + EPS, -0.5)
    return y if w is None else y * w

ids = np.frombuffer(open(tokfile, "rb").read(), "<u4"); T = len(ids)
P = "model.language_model."
f, off, _ = idx[P + "embed_tokens.weight"]
rows = []
for t in ids:
    f.seek(off + int(t) * H * 2); rows.append(bf16(f.read(H * 2)))
x = np.stack(rows) * np.sqrt(H)
pos = np.arange(T)[:, None]
for L in range(N):
    p = f"{P}layers.{L}."
    full = L % 6 == 5
    hd, nkv, theta, pairs = (512, 4, 1e6, 64) if full else (256, 16, 1e4, 128)
    h = rmsnorm(x, vec(p + "input_layernorm.weight"))
    q = linear(h, p + "self_attn.q_proj.weight").reshape(T, NH, hd)
    kr = linear(h, p + "self_attn.k_proj.weight").reshape(T, nkv, hd)
    vr = kr if full else linear(h, p + "self_attn.v_proj.weight").reshape(T, nkv, hd)
    q = rmsnorm(q, vec(p + "self_attn.q_norm.weight"))
    k = rmsnorm(kr, vec(p + "self_attn.k_norm.weight"))
    v = rmsnorm(vr)
    inv = np.concatenate([1.0 / theta ** (np.arange(0, 2 * pairs, 2) / hd), np.zeros(hd // 2 - pairs)])
    ang = pos * inv[None, :]
    cos = np.concatenate([np.cos(ang)] * 2, -1)[:, None]; sin = np.concatenate([np.sin(ang)] * 2, -1)[:, None]
    rot = lambda z: np.concatenate([-z[..., hd // 2:], z[..., :hd // 2]], -1)
    q = q * cos + rot(q) * sin; k = k * cos + rot(k) * sin
    kk = np.repeat(k, NH // nkv, 1); vv = np.repeat(v, NH // nkv, 1)
    s = np.einsum("thd,jhd->htj", q, kk) + np.triu(np.full((T, T), -np.inf), 1)[None]
    pr = np.exp(s - s.max(-1, keepdims=True)); pr /= pr.sum(-1, keepdims=True)
    o = linear(np.einsum("htj,jhd->thd", pr, vv).reshape(T, NH * hd), p + "self_attn.o_proj.weight")
    x = x + rmsnorm(o, vec(p + "post_attention_layernorm.weight"))
    h = rmsnorm(x, vec(p + "pre_feedforward_layernorm.weight"))
    g = linear(h, p + "mlp.gate_proj.weight"); u = linear(h, p + "mlp.up_proj.weight")
    a = 0.5 * g * (1 + np.tanh(np.sqrt(2 / np.pi) * (g + 0.044715 * g ** 3)))
    x = x + rmsnorm(linear(a * u, p + "mlp.down_proj.weight"), vec(p + "post_feedforward_layernorm.weight"))
    x = x * vec(p + "layer_scalar")[0]
    print(f"reference layer {L}", file=sys.stderr, flush=True)
if N == 60:
    h = rmsnorm(x[-1:], vec(P + "norm.weight"))
    out = 30 * np.tanh(linear(h, P + "embed_tokens.weight", 16384)[0] / 30)
else:
    out = x
out.astype("<f8").tofile(outfile)
