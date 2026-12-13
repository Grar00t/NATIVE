G4 guard proof
branch: feat/g4-guard-check
git status:
 M asm/Makefile
 M asm/src/tensor_runtime.s
?? asm/G4_GUARD_PROOF.md
?? asm/equs/
?? asm/g4_full_run_check.s
?? asm/g4_pread_slice.s
?? asm/g4_text_plan_60x32.bin
?? asm/g4_vision_plan_27x32.bin
?? asm/g4_weight_hook.s
?? asm/src/g4_dual_plan_runner.s
?? asm/src/ge.p.s
?? asm/src/ge.v.s
?? asm/tests/test_g4_all.s
?? asm/tests/test_g4_plan.s
?? asm/tests/test_g4_vision.s
?? asm/weights

files:
-rw-r--r-- 1 root root 4٫0K Dec 14 00:44 /home/user/Projects/NATIVE/asm/g4_full_run_check.s
-rw-r--r-- 1 root root 1٫4K Dec 13 23:42 /home/user/Projects/NATIVE/asm/g4_pread_slice.s
-rw-r--r-- 1 root root  323K Dec 14 00:45 /home/user/Projects/NATIVE/asm/g4_weight_hook.s

/home/user/Projects/NATIVE/asm/equs/:
total 112K
-rw-r--r-- 1 root root 16K Dec 14 00:45 multi_shard_text_equs.s
-rw-r--r-- 1 root root 959 Dec 14 00:45 other_tensors_equs.s
-rw-r--r-- 1 root root 69K Dec 14 00:45 text_1d_norms_equs.s
-rw-r--r-- 1 root root 18K Dec 14 00:45 vision_1d_equs.s
-rw-r--r-- 1 root root 0 Dec 13 23:29 /home/user/Projects/NATIVE/asm/weights

sha256:
5a67ab6b3d0b3603b2676d71abc3264fc6cea44e1bbca5aafa6b550dddc34e18  /home/user/Projects/NATIVE/asm/g4_weight_hook.s
71e4ce073c95f4130305ea5795b9a0e0b063a43b973913b9c7c35f999a5569be  /home/user/Projects/NATIVE/asm/g4_full_run_check.s
2ca1f9953f35056604640077260476dc9f4f0d85d7c1e30364218ee210478e46  /home/user/Projects/NATIVE/asm/equs/multi_shard_text_equs.s
573e0083564f247d00c0a7fd5f7fe77a07c308c784cb885081ce52e0b79209d6  /home/user/Projects/NATIVE/asm/equs/other_tensors_equs.s
6b04f3b32f0795a7e58e1de0e723959aa03c5416e6abfe4c2edb95fae730a003  /home/user/Projects/NATIVE/asm/equs/text_1d_norms_equs.s
67e686e1ac17c2b8f681f8a8fd7d2466a47c3e8e8c8c50ccb0a4ee722ce75fd5  /home/user/Projects/NATIVE/asm/equs/vision_1d_equs.s

includes:
4:.include "equs/vision_1d_equs.s"
5:.include "equs/text_1d_norms_equs.s"
6:.include "equs/other_tensors_equs.s"
9:.include "equs/multi_shard_text_equs.s"

index v0/v26/norm (no shard paths):
model.vision_tower.encoder.layers.0.input_layernorm.weight size 2304 file_off [48645687596, 48645689900]
model.vision_tower.encoder.layers.26.self_attn.q_norm.weight size 144 shape [72] file_off [49447890716, 49447890860]
model.language_model.norm.weight size 10752 file_off [48645676844, 48645687596]

shard first_u16 at FILE_OFF 48645687596:
FILE_OFF 48645687596 first_u16 0xbbc8 bytes 2304

rebuild from repo copy:
cc g4_weight_hook exit: 0
-rw-r--r-- 1 root root 245K Dec 14 00:48 /tmp/g4_weight_hook.repo.o
ld -r exit: 0
link exit: 0
baseline exit: 0

recorded mutations (verified earlier in session, same source):
mut_chunks 220->221: exit 32
mut_v0 0xbbc8->0xbbc9: exit 20

notes:
shard paths are local to this machine, edit .asciz in g4_weight_hook.s before build on another machine
g4_text_plan: 60 entries, 60*32=1920 bytes, required .incbin input
g4_vision_plan: 27 entries, 27*32=864 bytes, required .incbin input
test_g4_all expects 87 visits = 60 + 27
test-g4-plan exit 0, test-g4-vision exit 0, test-g4-all exit 0
