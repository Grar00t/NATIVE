.file "ge.v.s"
.intel_syntax noprefix

.section .rodata
.balign 64
.global g4_vision_plan_count
g4_vision_plan_count:
	.quad 27

.balign 64
.global g4_vision_plan
g4_vision_plan:
	.incbin "g4_vision_plan_27x32.bin"

.section .note.GNU-stack,"",@progbits
