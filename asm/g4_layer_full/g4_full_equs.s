# FILE_OFF = 8 + header_len + data_offsets[0] in S2 (12761549884 bytes); all tensors BF16.
.equ H,          5376
.equ FF,         21504
.equ HD_FULL,    512          # global_head_dim
.equ NQ_FULL,    16384        # 32 heads x 512
.equ NKV_FULL,   2048         # 4 global KV heads x 512 (attention_k_eq_v=true, no v_proj)
.equ ROT_DIM,    128          # HD_FULL * partial_rotary_factor (512 * 0.25)
.equ HALF_ROT,   64           # ROT_DIM / 2 (cos/sin pairs per token)
.equ TMAX,       32

# Layer 5 (S2)
.equ L5_INPUT_LAYERNORM_OFF,            9094982710   # [5376]
.equ L5_LAYER_SCALAR_OFF,               9094993462   # [1]
.equ L5_DOWN_PROJ_OFF,                  9094993464   # [5376, 21504]
.equ L5_GATE_PROJ_OFF,                  9326204472   # [21504, 5376]
.equ L5_UP_PROJ_OFF,                    9557415480   # [21504, 5376]
.equ L5_POST_ATTENTION_LAYERNORM_OFF,   9788626488   # [5376]
.equ L5_POST_FEEDFORWARD_LAYERNORM_OFF, 9788637240   # [5376]
.equ L5_PRE_FEEDFORWARD_LAYERNORM_OFF,  9788647992   # [5376]
.equ L5_K_NORM_OFF,                     9788658744   # [512]
.equ L5_K_PROJ_OFF,                     9788659768   # [2048, 5376]
.equ L5_O_PROJ_OFF,                     9810679864   # [5376, 16384]
.equ L5_Q_NORM_OFF,                     9986840632   # [512]
.equ L5_Q_PROJ_OFF,                     9986841656   # [16384, 5376]
.equ L5_MAP_END,                        10163002424  # 9986841656 + 176160768

# Layer 59 (S2)
.equ L59_INPUT_LAYERNORM_OFF,            11693530170  # [5376]
.equ L59_LAYER_SCALAR_OFF,               11693540922  # [1]
.equ L59_DOWN_PROJ_OFF,                  11693540924  # [5376, 21504]
.equ L59_GATE_PROJ_OFF,                  11924751932  # [21504, 5376]
.equ L59_UP_PROJ_OFF,                    12155962940  # [21504, 5376]
.equ L59_POST_ATTENTION_LAYERNORM_OFF,   12387173948  # [5376]
.equ L59_POST_FEEDFORWARD_LAYERNORM_OFF, 12387184700  # [5376]
.equ L59_PRE_FEEDFORWARD_LAYERNORM_OFF,  12387195452  # [5376]
.equ L59_K_NORM_OFF,                     12387206204  # [512]
.equ L59_K_PROJ_OFF,                     12387207228  # [2048, 5376]
.equ L59_O_PROJ_OFF,                     12409227324  # [5376, 16384]
.equ L59_Q_NORM_OFF,                     12585388092  # [512]
.equ L59_Q_PROJ_OFF,                     12585389116  # [16384, 5376]
.equ L59_MAP_END,                        12761549884  # exact S2 EOF
