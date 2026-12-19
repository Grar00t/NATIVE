# G4 guard proof

branch: feat/g4-guard-check
commits: 81c0e1b guard fix, a8022ed plans and tests

## guard
baseline: exit 0
mut_chunks 220->221: exit 32
mut_v0 0xbbc8->0xbbc9: exit 20

## vision v0
vision v0 input_layernorm: first_u16 0xbbc8 bytes 2304 FILE_OFF 48645687596

## 6 vision input_layernorm first_u16, layers 0..5, live from shard
vision v0 input_layernorm: first_u16 0xbbc8 bytes 2304 FILE_OFF 48645687596
vision v1 input_layernorm: first_u16 0x4041 bytes 2304 FILE_OFF 48686063180
vision v2 input_layernorm: first_u16 0x4072 bytes 2304 FILE_OFF 49130194604
vision v3 input_layernorm: first_u16 0x402f bytes 2304 FILE_OFF 49453199276
vision v4 input_layernorm: first_u16 0x3f31 bytes 2304 FILE_OFF 49493574860
vision v5 input_layernorm: first_u16 0x3fda bytes 2304 FILE_OFF 49533950444

## vision v26 and norm
vision v26 q_norm: bytes 144 shape [72] FILE_OFF 49447890716
language_model norm: bytes 10752 FILE_OFF 48645676844

## plans and tests
g4_text_plan: 60 entries, 60*32=1920 bytes, required .incbin input
g4_vision_plan: 27 entries, 27*32=864 bytes, required .incbin input
test_g4_all expects 87 hook visits = 60 + 27, 0 program calls
test-g4-plan exit 0, test-g4-vision exit 0, test-g4-all exit 0
rebuild from repo copy: cc 0, ld -r 0, link 0, baseline 0

## files, sha256, relative paths only
9b560844f36cb52be28b66f122463b565931e570813ae519dfcf4649aa8bd4d1  asm/g4_weight_hook.s
71e4ce073c95f4130305ea5795b9a0e0b063a43b973913b9c7c35f999a5569be  asm/g4_full_run_check.s
202a01bd03c6434cc70b170ae234a60c04be2dd3f76ee8c1dba53c5e241eae5a  asm/g4_pread_slice.s
7ebb5d0c60d64776e0b7a78d4aebea63d20cbbbb42f1e9cca6f285501016d868  asm/g4_stage_nd_spans.s
67e686e1ac17c2b8f681f8a8fd7d2466a47c3e8e8c8c50ccb0a4ee722ce75fd5  asm/equs/vision_1d_equs.s
6b04f3b32f0795a7e58e1de0e723959aa03c5416e6abfe4c2edb95fae730a003  asm/equs/text_1d_norms_equs.s
573e0083564f247d00c0a7fd5f7fe77a07c308c784cb885081ce52e0b79209d6  asm/equs/other_tensors_equs.s
2ca1f9953f35056604640077260476dc9f4f0d85d7c1e30364218ee210478e46  asm/equs/multi_shard_text_equs.s
1ec0c0c9e25c683a5d98cdf8f5d657ea6afcda51e5e7687f4519f677eb9e8107  asm/src/g4_dual_plan_runner.s
893b8a51ee4d01dc86cbef0e3544c726307d98428f0ffe5768bfdfe2220424de  asm/src/ge.p.s
ced8c1eafd9ebcf424a916086275a004e5473de32a4b237cd9b145a2f2674e49  asm/src/ge.v.s
0ad18553818e91c15bbd770369cb11d5c944e559b22d068b27a2a8cd33bedc7a  asm/tests/test_g4_all.s
bc61f2045c719acad24a14c9d66209ba74c6752b082e8c51ab617e5b14c605a4  asm/tests/test_g4_plan.s
414c443c8b222c94a5cf5d577052bf96ecb8247bd5c456b9da7b1e1bec40017a  asm/tests/test_g4_vision.s
621b2ab324a4f002d13b7f05d8a5d5a4c73588e15d3dd8e7e04688cfa6b54f46  asm/g4_text_plan_60x32.bin
ffb51ce715f580f8bc967c94349a260d878eaa198d61679a80894d9291af8f2a  asm/g4_vision_plan_27x32.bin
1065160dc00f85c9a3a9c408b7052c7a38641e1ab317fff3b94fb11556b499b6  asm/Makefile
169ecc50ad75e10e9119b3e9fdeaba5f65d631e1665c4286eef59c66871fa645  asm/src/tensor_runtime.s

## includes
g4_weight_hook.s: equs/vision_1d_equs.s, equs/text_1d_norms_equs.s, equs/other_tensors_equs.s, equs/multi_shard_text_equs.s

## notes
shard paths are generated into build/g4_shard_paths.s via G4_SHARD_DIR in asm/Makefile
bins are required .incbin inputs, not generated artifacts
asm/weights is 0 bytes, deleted, ignored
