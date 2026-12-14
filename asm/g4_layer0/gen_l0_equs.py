"""Regenerate g4_l0_equs.s from the shard's own safetensors header."""
import json, struct, sys
shard = sys.argv[1]
with open(shard, "rb") as f:
    hl = struct.unpack("<Q", f.read(8))[0]
    h = json.loads(f.read(hl))
p = "model.language_model."
names = {"embed": p + "embed_tokens.weight"}
for k in ["input_layernorm", "post_attention_layernorm", "pre_feedforward_layernorm", "post_feedforward_layernorm"]:
    names[k] = f"{p}layers.0.{k}.weight"
names["layer_scalar"] = p + "layers.0.layer_scalar"
for k in ["q_proj", "k_proj", "v_proj", "o_proj", "q_norm", "k_norm"]:
    names[k] = f"{p}layers.0.self_attn.{k}.weight"
for k in ["gate_proj", "up_proj", "down_proj"]:
    names[k] = f"{p}layers.0.mlp.{k}.weight"
out = ["# Generated from the model-00001-of-00002.safetensors header (google/gemma-4-31B-it).",
       "# FILE_OFF = 8 + header_len + data_offsets[0]; all tensors BF16."]
end = 0
for k, n in names.items():
    m = h[n]; a, b = m["data_offsets"]; assert m["dtype"] == "BF16"
    out.append(f".equ L0_{k.upper()}_OFF, {8 + hl + a}   # {m['shape']}")
    end = max(end, 8 + hl + b)
out.append(f".equ L0_MAP_END, {end}")
print("\n".join(out))
