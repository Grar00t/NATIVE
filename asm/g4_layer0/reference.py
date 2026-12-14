"""Float64 reference for Gemma 4 31B layer 0, transcribed from transformers'
modeling_gemma4.py (Gemma4RMSNorm, Gemma4TextAttention, eager_attention_forward,
Gemma4TextMLP, Gemma4TextDecoderLayer, Gemma4TextScaledWordEmbedding).

Weights come from a different path than the assembly: layer 0 tensors from the
guard's extracted files, the embedding rows located through the shard's own
JSON header. Usage: reference.py SHARD1 L0_DIR tokens.u32 out.f64
"""
import json, struct, sys
import numpy as np

shard, l0dir, tokfile, outfile = sys.argv[1:5]
H, NH, NKV, HD, FF, EPS = 5376, 32, 16, 256, 21504, 1e-6

def bf16(raw, shape):
    u = np.frombuffer(raw, "<u2").astype(np.uint32) << 16
    return u.view(np.float32).astype(np.float64).reshape(shape)

def load(name, shape):
    return bf16(open(f"{l0dir}/l0_{name}.bf16", "rb").read(), shape)

def linear(x, name, out, inp, chunk=2048):          # y = x W^T, W [out][in]
    y = np.empty((x.shape[0], out))
    with open(f"{l0dir}/l0_{name}.bf16", "rb") as f:
        for r in range(0, out, chunk):
            n = min(chunk, out - r)
            W = bf16(f.read(n * inp * 2), (n, inp))
            y[:, r:r + n] = x @ W.T
    return y

def rmsnorm(x, w=None):
    y = x * np.power(np.mean(x * x, axis=-1, keepdims=True) + EPS, -0.5)
    return y * w if w is not None else y

ids = np.frombuffer(open(tokfile, "rb").read(), "<u4")
T = len(ids)

with open(shard, "rb") as f:                         # embedding rows via the header
    hl = struct.unpack("<Q", f.read(8))[0]
    hdr = json.loads(f.read(hl))
    a = hdr["model.language_model.embed_tokens.weight"]["data_offsets"][0]
    rows = []
    for t in ids:
        f.seek(8 + hl + a + int(t) * H * 2)
        rows.append(bf16(f.read(H * 2), (H,)))
x = np.stack(rows) * np.sqrt(H)

# attention block
h = rmsnorm(x, load("input_layernorm", (H,)))
q = linear(h, "q_proj", NH * HD, H).reshape(T, NH, HD)
k = linear(h, "k_proj", NKV * HD, H).reshape(T, NKV, HD)
v = linear(h, "v_proj", NKV * HD, H).reshape(T, NKV, HD)
q = rmsnorm(q, load("q_norm", (HD,)))
k = rmsnorm(k, load("k_norm", (HD,)))
v = rmsnorm(v)
inv = 1.0 / (10000.0 ** (np.arange(0, HD, 2) / HD))
ang = np.arange(T)[:, None] * inv[None, :]
cos = np.concatenate([np.cos(ang)] * 2, -1)[:, None, :]
sin = np.concatenate([np.sin(ang)] * 2, -1)[:, None, :]
rot = lambda z: np.concatenate([-z[..., HD // 2:], z[..., :HD // 2]], -1)
q = q * cos + rot(q) * sin
k = k * cos + rot(k) * sin
kk = np.repeat(k, NH // NKV, axis=1)                  # repeat_kv
vv = np.repeat(v, NH // NKV, axis=1)
s = np.einsum("thd,jhd->htj", q, kk)                  # scaling = 1.0
s = s + np.triu(np.full((T, T), -np.inf), 1)[None]    # causal; window 1024 > T
p = np.exp(s - s.max(-1, keepdims=True)); p /= p.sum(-1, keepdims=True)
o = np.einsum("htj,jhd->thd", p, vv).reshape(T, NH * HD)
o = linear(o, "o_proj", H, NH * HD)
x = x + rmsnorm(o, load("post_attn_ln", (H,)))

# MLP block
h = rmsnorm(x, load("pre_ffn_ln", (H,)))
gte = linear(h, "gate_proj", FF, H)
up = linear(h, "up_proj", FF, H)
act = 0.5 * gte * (1 + np.tanh(np.sqrt(2 / np.pi) * (gte + 0.044715 * gte ** 3)))
m = linear(act * up, "down_proj", H, FF)
x = x + rmsnorm(m, load("post_ffn_ln", (H,)))
x = x * load("layer_scalar", (1,))[0]
x.astype("<f8").tofile(outfile)
