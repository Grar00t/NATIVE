.file "g4_full_run_check.s"
.intel_syntax noprefix

.section .text
.global _start
.extern nx_run_g4_all_plans, nx_i8_scalar
.extern g4_text_iter_count, g4_vision_iter_count, g4_total_iter_count, g4_other_lm_norm_u16, g4_other_vt_std_bias_u16, g4_other_vt_std_scale_u16, g4_probe_embed_tok_u16, g4_probe_pos_emb_u16, g4_other_ev_emb_proj_u16, g4_other_vt_input_proj_u16, g4_nd_window_l0_gate_u16, g4_l0_gate_sweep_chunks, g4_l0_gate_last_u16
.extern g4_v1d_s_v0_input_layernorm_weight_u16, g4_v1d_s_v26_input_layernorm_weight_u16, g4_tns_s_t0_model_language_model_layers_0_input_layernorm_weight_u16, g4_tns_s_t59_model_language_model_layers_59_input_layernorm_weight_u16

_start:
        lea r15, [rip+nx_i8_scalar]
        call nx_run_g4_all_plans
        test eax, eax
        jnz .Lerr_run

        cmp qword ptr [rip+g4_text_iter_count], 60
        jne .Lerr_counts
        cmp qword ptr [rip+g4_vision_iter_count], 27
        jne .Lerr_counts
        cmp qword ptr [rip+g4_total_iter_count], 87
        jne .Lerr_counts

        cmp word ptr [rip+g4_v1d_s_v0_input_layernorm_weight_u16], 0xbbc8
        jne .Lguard_fail_20
        cmp word ptr [rip+g4_v1d_s_v26_input_layernorm_weight_u16], 0x4047
        jne .Lguard_fail_21
        cmp word ptr [rip+g4_tns_s_t0_model_language_model_layers_0_input_layernorm_weight_u16], 0x4095
        jne .Lguard_fail_22
        cmp word ptr [rip+g4_tns_s_t59_model_language_model_layers_59_input_layernorm_weight_u16], 0x3f41
        jne .Lguard_fail_23

# === BEGIN OTHER 1D SENTINEL CHECKS ===
        cmp word ptr [rip+g4_other_lm_norm_u16], 0x40c6
        jne .Lguard_fail_24
        cmp word ptr [rip+g4_other_vt_std_bias_u16], 0x4287
        jne .Lguard_fail_25
        cmp word ptr [rip+g4_other_vt_std_scale_u16], 0x3a91
        jne .Lguard_fail_26
# === END OTHER 1D SENTINEL CHECKS ===

# === BEGIN ND SLICE CHECKS ===
        cmp word ptr [rip+g4_probe_embed_tok_u16], 0xbaef
        jne .Lguard_fail_27
        cmp word ptr [rip+g4_probe_pos_emb_u16], 0x3d1b
        jne .Lguard_fail_28
# === END ND SLICE CHECKS ===

# === BEGIN OTHER 2D CHECKS ===
        cmp word ptr [rip+g4_other_ev_emb_proj_u16], 0x3bd0
        jne .Lguard_fail_29
        cmp word ptr [rip+g4_other_vt_input_proj_u16], 0xbaea
        jne .Lguard_fail_30
# === END OTHER 2D CHECKS ===

# === BEGIN ND WINDOW CHECK ===
        cmp word ptr [rip+g4_nd_window_l0_gate_u16], 0xbc15
        jne .Lguard_fail_31
# === END ND WINDOW CHECK ===

# === BEGIN L0 GATE SWEEP CHECK ===
        cmp qword ptr [rip+g4_l0_gate_sweep_chunks], 220
        jne .Lguard_fail_32
        cmp word ptr [rip+g4_l0_gate_last_u16], 0xbc8a
        jne .Lguard_fail_33
        jmp .Lguard_success
# === END L0 GATE SWEEP CHECK ===

.Lguard_fail_20:
        mov edi, 20
        mov eax, 60
        syscall
.Lguard_fail_21:
        mov edi, 21
        mov eax, 60
        syscall
.Lguard_fail_22:
        mov edi, 22
        mov eax, 60
        syscall
.Lguard_fail_23:
        mov edi, 23
        mov eax, 60
        syscall
.Lguard_fail_24:
        mov edi, 24
        mov eax, 60
        syscall
.Lguard_fail_25:
        mov edi, 25
        mov eax, 60
        syscall
.Lguard_fail_26:
        mov edi, 26
        mov eax, 60
        syscall
.Lguard_fail_27:
        mov edi, 27
        mov eax, 60
        syscall
.Lguard_fail_28:
        mov edi, 28
        mov eax, 60
        syscall
.Lguard_fail_29:
        mov edi, 29
        mov eax, 60
        syscall
.Lguard_fail_30:
        mov edi, 30
        mov eax, 60
        syscall
.Lguard_fail_31:
        mov edi, 31
        mov eax, 60
        syscall
.Lguard_fail_32:
        mov edi, 32
        mov eax, 60
        syscall
.Lguard_fail_33:
        mov edi, 33
        mov eax, 60
        syscall
.Lguard_success:
        xor edi, edi
        mov eax, 60
        syscall

.Lerr_run:
        mov edi, 10
        mov eax, 60
        syscall

.Lerr_counts:
        mov edi, 11
        mov eax, 60
        syscall

.Lerr_sentinels:
        mov edi, 12
        mov eax, 60
        syscall

.section .note.GNU-stack,"",@progbits
