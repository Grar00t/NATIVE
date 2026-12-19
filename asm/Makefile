CC ?= cc
BIN := build
NATIVE_FLAGS := -nostdlib -static -no-pie -Wl,--build-id=none,-z,noexecstack
FREESTANDING := -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns
LANG_SRC := ../lang/src
MORPH := src/morph_tokenizer
IR := $(BIN)/tensor
ASM_TOOLS := trigram attention_lm continual_lora exactcalc tile_allocator nexus_audit
.PHONY: all clean
.DELETE_ON_ERROR:
NEXUS_NAMES := nexus_verify nexus_verify_qk nexus_verify_softmax
NEXUS_VERIFIERS := $(addprefix $(BIN)/,$(NEXUS_NAMES))
all: $(addprefix $(BIN)/,$(ASM_TOOLS)) $(BIN)/tile_probe $(NEXUS_VERIFIERS) $(BIN)/morph-tokenizer $(IR)/project

$(BIN) $(IR):
	mkdir -p $@

$(BIN)/%: src/%.s | $(BIN)
	$(CC) $(NATIVE_FLAGS) -o $@ $<

$(BIN)/trigram: data/corpus.txt
$(BIN)/attention_lm: data/corpus.txt data/heldout.txt
$(BIN)/nexus_audit: $(BIN)/exactcalc

$(BIN)/tile_probe: src/tile_probe.s src/tile_kernels.s | $(BIN)
	$(CC) $(NATIVE_FLAGS) -o $@ $^

# The nexus verifiers are assembled by $(CC) and linked by one ld command, so
# CC=gcc (GNU as) and CC=clang (LLVM) give identical files: rule T1 of
# docs/specs/nexus-phase1-attention.md, checked by verify-nexus-toolchains.
NEXUS_LD := ld -static -nostdlib --build-id=none -z noexecstack
NEXUS_OBJ := $(BIN)/nexus

$(NEXUS_OBJ):
	mkdir -p $@

$(NEXUS_OBJ)/%.o: src/%.s | $(NEXUS_OBJ)
	$(CC) -c -o $@ $<

$(BIN)/nexus_verify: $(addprefix $(NEXUS_OBJ)/,nexus_verify.o nexus_report.o tile_kernels.o tile_kernels_i8.o)
	$(NEXUS_LD) -o $@ $^

$(BIN)/nexus_verify_qk: $(addprefix $(NEXUS_OBJ)/,nexus_verify_qk.o nexus_report.o tile_kernels.o attn_qk.o)
	$(NEXUS_LD) -o $@ $^

$(BIN)/nexus_verify_softmax: $(addprefix $(NEXUS_OBJ)/,nexus_verify_softmax.o nexus_report.o tile_kernels.o attn_softmax.o)
	$(NEXUS_LD) -o $@ $^

# Exit 77 means AVX2 or AMX is unavailable and every path that ran matched
# (the softmax verifier needs AVX2 only).
# NEXUS_REQUIRE_AMX=1 makes that a failure on the AMX target machine.
.PHONY: verify-nexus
verify-nexus: $(NEXUS_VERIFIERS)
	@for v in $(NEXUS_VERIFIERS); do \
	  rc=0; $$v || rc=$$?; \
	  test $$rc -eq 0 || { test $$rc -eq 77 && test "$(NEXUS_REQUIRE_AMX)" != 1; } || exit 1; \
	done

.PHONY: verify-nexus-mutants
verify-nexus-mutants:
	sh tests/nexus-mutants.sh

NEXUS_GNU_CC ?= gcc
NEXUS_LLVM_CC ?= clang
.PHONY: verify-nexus-toolchains
verify-nexus-toolchains:
	rm -rf $(BIN)/t1
	$(MAKE) --no-print-directory BIN=$(BIN)/t1/gnu "CC=$(NEXUS_GNU_CC) -Wa,-mx86-used-note=no" $(addprefix $(BIN)/t1/gnu/,$(NEXUS_NAMES))
	$(MAKE) --no-print-directory BIN=$(BIN)/t1/llvm CC=$(NEXUS_LLVM_CC) $(addprefix $(BIN)/t1/llvm/,$(NEXUS_NAMES))
	@for v in $(NEXUS_NAMES); do cmp $(BIN)/t1/gnu/$$v $(BIN)/t1/llvm/$$v || exit 1; sha256sum $(BIN)/t1/gnu/$$v; done

$(BIN)/morph-tokenizer: $(MORPH)/start.s $(MORPH)/tokenizer.c $(MORPH)/vocab.h $(LANG_SRC)/morph.c $(LANG_SRC)/morph.h $(LANG_SRC)/lexer.h | $(BIN)
	$(CC) $(FREESTANDING) $(NATIVE_FLAGS) -I$(LANG_SRC) -o $@ $(MORPH)/start.s $(MORPH)/tokenizer.c $(LANG_SRC)/morph.c

$(IR)/project.nir: examples/tensor_arabic.niyah ../lang/niyahc-tile | $(IR)
	../lang/niyahc-tile --ir $< > $@

$(IR)/intervals: $(IR)/project.nir
	../lang/niyahc-tile --intervals $< > $@

$(IR)/assignment: $(IR)/intervals $(BIN)/tile_allocator
	$(BIN)/tile_allocator < $< > $@

$(IR)/project.s: $(IR)/project.nir $(IR)/assignment
	../lang/niyahc-tile --asm $^ > $@

$(IR)/project: $(IR)/project.s src/tensor_runtime.s src/tensor_dispatch.s src/gemm_i8.s src/ge.p.s src/ge.v.s src/g4_dual_plan_runner.s g4_text_plan_60x32.bin g4_vision_plan_27x32.bin
	$(CC) $(NATIVE_FLAGS) -o $@ $(filter %.s,$^)

clean:
	rm -rf $(BIN)

$(BIN)/i8-gemm-check: tests/i8_gemm_harness.c tests/i8_dot.s src/niyah_i8_gemm.s | $(BIN)
	$(CC) -O2 -std=c11 -Wall -Wextra -static -Wl,-z,noexecstack -o $@ $^ -lm

.PHONY: check-i8
check-i8: $(BIN)/i8-gemm-check
	@rc=0; $(BIN)/i8-gemm-check || rc=$$?; test $$rc -eq 0 || test $$rc -eq 77

QKV_BUILD ?= build/qkv
QKV_LDFLAGS ?= -static
# QKV fixtures use GNU as --defsym syntax. Keep the hosted C checker on CC.
QKV_AS_FLAGS := $(if $(findstring clang,$(shell $(CC) --version 2>/dev/null | head -n 1)),-fno-integrated-as)
QKV_EXPORT_FLAGS := $(QKV_AS_FLAGS) -nostdlib -static -Wl,-no-pie,-z,noexecstack -Wa,--defsym,SAMPLE_LEN=0,--defsym,EXPORT_WEIGHTS=1
QKV_LIVE := $(addprefix $(QKV_BUILD)/current/,initial step trained)
QKV_FIXED := $(addprefix $(QKV_BUILD)/reference/,initial step trained)
QKV_RATE := $(addprefix $(QKV_BUILD)/schedule/,epoch1 epoch2)
QKV_MODELS := $(QKV_LIVE) $(QKV_FIXED) $(QKV_RATE)

$(filter %/initial,$(QKV_MODELS)): private QKV_EPOCHS := -Wa,--defsym,EPOCHS=0
$(filter %/step,$(QKV_MODELS)): private QKV_EPOCHS := -Wa,--defsym,EPOCHS=1,--defsym,ONE_STEP=1
$(filter %/trained,$(QKV_MODELS)): private QKV_EPOCHS := -Wa,--defsym,EPOCHS=240
$(QKV_BUILD)/schedule/epoch1: private QKV_EPOCHS := -Wa,--defsym,EPOCHS=1
$(QKV_BUILD)/schedule/epoch2: private QKV_EPOCHS := -Wa,--defsym,EPOCHS=2
$(QKV_RATE): private QKV_DIR := $(QKV_BUILD)/schedule
$(QKV_RATE): $(QKV_BUILD)/schedule/data/corpus.txt $(QKV_BUILD)/schedule/data/heldout.txt
$(QKV_BUILD)/schedule/data/corpus.txt:
	@mkdir -p "$(@D)"
	printf 'abcdefgha' > "$@"
$(QKV_BUILD)/schedule/data/heldout.txt: $(QKV_BUILD)/schedule/data/corpus.txt
	cp "$<" "$@"

$(QKV_LIVE): private QKV_DIR := .
$(QKV_FIXED): private QKV_DIR := tests/qkv
$(QKV_LIVE): data/corpus.txt data/heldout.txt
$(QKV_FIXED): tests/qkv/data/corpus.txt tests/qkv/data/heldout.txt
$(QKV_MODELS): src/attention_lm.s Makefile
	@mkdir -p "$(@D)"
	cd "$(QKV_DIR)" && $(CC) $(QKV_EXPORT_FLAGS) $(QKV_EPOCHS) -o "$(abspath $@)" "$(abspath src/attention_lm.s)"

$(QKV_BUILD)/check: tests/test_qkv_gradients.c
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) $(QKV_LDFLAGS) -o $@ $< -lm

.PHONY: test-qkv-gradients
test-qkv-gradients: $(QKV_BUILD)/check $(QKV_MODELS)
	@set -eu; tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	  for run in current reference; do \
	    corpus=data/corpus.txt; if [ "$$run" = reference ]; then corpus=tests/qkv/data/corpus.txt; fi; \
	    printf 'QKV corpus %s\n' "$$corpus"; \
	    timeout 60 "$(QKV_BUILD)/$$run/initial" > "$$tmp/initial"; \
	    timeout 60 "$(QKV_BUILD)/$$run/step" > "$$tmp/step"; \
	    "$(QKV_BUILD)/check" "$$corpus" "$$tmp/initial" "$$tmp/step"; \
	    timeout 60 "$(QKV_BUILD)/$$run/trained" > "$$tmp/trained"; \
	    "$(QKV_BUILD)/check" --trained "$$tmp/trained"; \
	  done; \
	  "$(QKV_BUILD)/schedule/epoch1" > "$$tmp/one"; \
	  "$(QKV_BUILD)/schedule/epoch2" > "$$tmp/two"; \
	  "$(QKV_BUILD)/check" --second-rate "$(QKV_BUILD)/schedule/data/corpus.txt" "$$tmp/one" "$$tmp/two"

TRAINING_DATA ?= $(CURDIR)/data
TRAINING_TIMEOUT ?= 300
.PHONY: test-training
test-training: $(QKV_BUILD)/check
	@set -eu; tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	  ln -s "$(abspath $(TRAINING_DATA))" "$$tmp/data"; \
	  cd "$$tmp"; \
	  $(CC) $(QKV_EXPORT_FLAGS) -Wa,--defsym,EPOCHS=240 -o trainer "$(abspath src/attention_lm.s)"; \
	  timeout "$(TRAINING_TIMEOUT)" ./trainer > weights; \
	  "$(abspath $(QKV_BUILD)/check)" --trained weights; \
	  head -c -38464 weights
.PHONY: test-g4-plan test-g4-vision test-g4-all test-detect g4-tensor-link tarab-test

test-g4-plan: $(BIN)/test_g4_plan
	$(BIN)/test_g4_plan

$(BIN)/test_g4_plan: src/ge.p.s tests/test_g4_plan.s g4_text_plan_60x32.bin | $(BIN)
	$(CC) $(NATIVE_FLAGS) -o $@ src/ge.p.s tests/test_g4_plan.s

test-g4-vision: $(BIN)/test_g4_vision
	$(BIN)/test_g4_vision

$(BIN)/test_g4_vision: src/ge.v.s tests/test_g4_vision.s g4_vision_plan_27x32.bin | $(BIN)
	$(CC) $(NATIVE_FLAGS) -o $@ src/ge.v.s tests/test_g4_vision.s

test-g4-all: $(BIN)/test_g4_all
	$(BIN)/test_g4_all

$(BIN)/test_g4_all: src/ge.p.s src/ge.v.s src/g4_dual_plan_runner.s tests/test_g4_all.s g4_text_plan_60x32.bin g4_vision_plan_27x32.bin g4_pread_slice.s $(BIN)/g4_stage_nd_spans.o | $(BIN)
	$(CC) $(NATIVE_FLAGS) -o $@ src/ge.p.s src/ge.v.s src/g4_dual_plan_runner.s tests/test_g4_all.s g4_pread_slice.s $(BIN)/g4_stage_nd_spans.o

test-detect: $(BIN)/test_detect
	$(BIN)/test_detect

$(BIN)/test_detect: tests/test_detect.s src/tile_kernels.s src/tensor_dispatch.s | $(BIN)
	$(CC) $(NATIVE_FLAGS) -o $@ tests/test_detect.s src/tile_kernels.s src/tensor_dispatch.s

G4_SHARD_DIR ?= /home/user/Downloads
G4_SHARD_PATHS_S := $(BIN)/g4_shard_paths.s

$(G4_SHARD_PATHS_S): FORCE | $(BIN)
	@printf '%s\n' \
		'.section .rodata' \
		'.globl g4_v1d_shard_0_path' \
		'g4_v1d_shard_0_path:' \
		'    .asciz "$(G4_SHARD_DIR)/model-00001-of-00002.safetensors"' \
		'.globl g4_tns_shard_0_path' \
		'g4_tns_shard_0_path:' \
		'    .asciz "$(G4_SHARD_DIR)/model-00001-of-00002.safetensors"' \
		'.globl g4_tns_shard_1_path' \
		'g4_tns_shard_1_path:' \
		'    .asciz "$(G4_SHARD_DIR)/model-00002-of-00002.safetensors"' \
		'.globl g4_shard1_path' \
		'g4_shard1_path:' \
		'    .asciz "$(G4_SHARD_DIR)/model-00001-of-00002.safetensors"' \
		'.globl g4_shard2_path' \
		'g4_shard2_path:' \
		'    .asciz "$(G4_SHARD_DIR)/model-00002-of-00002.safetensors"' > $@.tmp
	@if [ ! -f $@ ] || ! cmp -s $@.tmp $@; then mv $@.tmp $@; else rm -f $@.tmp; fi

.PHONY: g4-shard-paths FORCE
g4-shard-paths: $(G4_SHARD_PATHS_S)
FORCE:

g4-tensor-link: $(BIN)/g4_tensor_runtime.o

$(BIN)/g4_stage_nd_spans.o: g4_stage_nd_spans.s | $(BIN)
	$(CC) -c -o $@ g4_stage_nd_spans.s

$(BIN)/g4_pread_slice.o: g4_pread_slice.s | $(BIN)
	$(CC) -c -o $@ g4_pread_slice.s

$(BIN)/g4_tensor_runtime.o: src/tensor_runtime.s src/ge.p.s src/ge.v.s src/g4_dual_plan_runner.s g4_text_plan_60x32.bin g4_vision_plan_27x32.bin $(BIN)/g4_pread_slice.o $(BIN)/g4_stage_nd_spans.o | $(BIN)
	$(CC) -c -o $(BIN)/tensor_runtime.g4.o src/tensor_runtime.s
	$(CC) -c -o $(BIN)/ge.p.o src/ge.p.s
	$(CC) -c -o $(BIN)/ge.v.o src/ge.v.s
	$(CC) -c -o $(BIN)/g4_dual_plan_runner.o src/g4_dual_plan_runner.s
	ld -r -o $@ $(BIN)/tensor_runtime.g4.o $(BIN)/ge.p.o $(BIN)/ge.v.o $(BIN)/g4_dual_plan_runner.o $(BIN)/g4_pread_slice.o $(BIN)/g4_stage_nd_spans.o

tarab-test: ../engine/src/tarab_core.c ../engine/src/niyah_tarab.c ../engine/tests/test_niyah_tarab.c | $(BIN)
	$(CC) -O2 -std=c11 -Wall -Wextra -I../engine/src -I../engine/include -o $(BIN)/test_niyah_tarab ../engine/src/tarab_core.c ../engine/src/niyah_tarab.c ../engine/tests/test_niyah_tarab.c -lm
	$(BIN)/test_niyah_tarab
