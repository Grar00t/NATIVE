.file "ge.p.s"
.intel_syntax noprefix

# Derived 32-byte per-layer descriptor (4 x uint64_t, little-endian):
#   +0  : uint64_t layer_idx_and_flags   # bits[15:0]=layer_idx, bit 16: 1=full_attn, bit 17: k_eq_v, bits[23:20]=shard_id(1|2)
#   +8  : uint64_t attn_geom             # bits[31:0]=head_dim (256|512), bits[63:32]=kv_heads (16|4)
#   +16 : uint64_t window_or_rope_code   # sliding_window (1024) for sliding_attention; 0 for full_attention
#   +24 : uint64_t layer_scalar_ptr      # pointer to model.language_model.layers.{i}.layer_scalar (or 0 if unmapped)

.section .rodata
.balign 64
.global g4_text_plan, g4_text_plan_count
g4_text_plan_count:
    .quad 60

g4_text_plan:
    # Populate 60 entries (0..59) matching config.json layer_types and shard routing:
    #   sliding layers -> flags = (layer_idx | (1 << 20)), head_dim=256, kv_heads=16, window=1024
    #   full layers    -> flags = (layer_idx | (1 << 16) | (1 << 17) | (2 << 20)), head_dim=512, kv_heads=4, window=0
    .incbin "g4_text_plan_60x32.bin"
