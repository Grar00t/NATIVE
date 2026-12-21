# Tests match English tool output (readelf prints translated labels otherwise).
export LC_ALL := C
JOBS ?= 2
CMAKE_JOBS = $(if $(filter --jobserver-auth=% --jobserver-fds=%,$(MAKEFLAGS)),,--parallel $(JOBS))
ENGINE_DIR := build/engine
# hadeed/ is a pinned import. Its GNU as sources carry no .note.GNU-stack
# section, so ld warns that kernel.elf has an executable stack.
HADEED_MAKE = $(MAKE) -C hadeed AS="$(AS) --noexecstack"
.DEFAULT_GOAL := all
.PHONY: all engine lang asm hadeed check check-host check-boot clean test-probes

all: engine lang asm hadeed

engine:
	cmake -S engine -B $(ENGINE_DIR) -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static -DNIYAH_BUILD_TESTS=ON
	+cmake --build $(ENGINE_DIR) $(CMAKE_JOBS)

lang:
	$(MAKE) -C lang all tensor-backend

asm: lang
	$(MAKE) -C asm

hadeed:
	$(HADEED_MAKE)

# Win32 probe programs (tests/win32_probes) built with clang and lld-link and
# run under the Hadeed Win32 host runner.
test-probes:
	$(MAKE) -C tests/win32_probes test

check-host: all
	sh tests/stream-progress.sh build/think
	sh tests/check-engine.sh "$(ENGINE_DIR)" model/build
	$(MAKE) -C lang test
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Iengine/include -static -o build/tensor-oracle tests/tensor_oracle.c $(ENGINE_DIR)/libniyah.a -lm
	sh tests/integration.sh
	sh tests/assembly-models.sh
	$(HADEED_MAKE) static-test memory-test trace-verify m4-trace-verify
	$(MAKE) -C hadeed -f desktop/Makefile text-test

check-boot: hadeed
	$(HADEED_MAKE) runtime-test
	$(HADEED_MAKE) -f desktop/Makefile check

.PHONY: check-memory
check-memory:
	CC="$(CC)" sh tests/check-memory.sh "$(JOBS)"

check: check-host
	$(MAKE) check-boot

clean:
	$(MAKE) -C asm clean
	$(MAKE) -C lang clean
	$(HADEED_MAKE) clean
	rm -rf build

.PHONY: check-imports
check-imports:
	sh tests/check-imports.sh

POLICY_CHECKS := check-imports check-local-only check-no-telemetry
check-host: $(POLICY_CHECKS)

# Network code, host names and identifiers need a reviewed entry; see
# docs/privacy.md.
.PHONY: check-no-telemetry
check-no-telemetry:
	sh tests/check-no-telemetry.sh
	sh tests/check-no-telemetry-test.sh

.PHONY: check-local-only
check-local-only:
	sh tests/check-local-only.sh

.PHONY: check-policy
check-policy:
	$(MAKE) check-native-sources $(POLICY_CHECKS)

# Not part of check: it needs strace and a network namespace, and fails when
# either is missing.
.PHONY: check-dalw-offline
build/net-probe: tests/net_probe.c
	mkdir -p $(@D)
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -static $< -o $@

check-dalw-offline: build/net-probe
	$(MAKE) -C retrieval/lowlevel CC="$(CC) -static" dalw-cli
	rm -rf build/dalw-offline
	sh tests/check-dalw-offline.sh retrieval/lowlevel/dalw-cli build/net-probe build/dalw-offline

.PHONY: model retrieval
all: model retrieval
model:
	$(MAKE) -C model all
retrieval:
	$(MAKE) -C retrieval/lowlevel CC="$(CC) -static" all
	cmake -S retrieval/search -B build/search -DCMAKE_EXE_LINKER_FLAGS=-static
	+cmake --build build/search $(CMAKE_JOBS)

.PHONY: check-components clean-components test-qkv-gradients
test-qkv-gradients:
	$(MAKE) -C asm test-qkv-gradients

check-host: check-components
check-components: model retrieval asm test-qkv-gradients
	$(MAKE) -C model check
	$(MAKE) -C asm check-i8
	$(MAKE) -C retrieval/native LDLIBS="-static -lm" test
	$(MAKE) -C retrieval/lowlevel CC="$(CC) -static" test test-adapter test-json
	ctest --test-dir build/search --output-on-failure
clean: clean-components
clean-components:
	$(MAKE) -C ribat clean
	$(MAKE) -C model clean
	$(MAKE) -C retrieval/native clean
	$(MAKE) -C retrieval/lowlevel clean

.PHONY: bench-search
SEARCH_SOURCES = retrieval/search/niyah_index.c retrieval/lowlevel/dalw.c retrieval/lowlevel/sha256.c retrieval/lowlevel/intersect.c
build/search-bench: tests/search_bench.c $(SEARCH_SOURCES) retrieval/search/niyah_index.h retrieval/lowlevel/dalw.h retrieval/lowlevel/dalw_analysis.h retrieval/native/niyah_utf8.h
	mkdir -p build
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Iretrieval/search -Iretrieval/lowlevel -o $@ tests/search_bench.c $(SEARCH_SOURCES) -lm

bench-search: build/search-bench
	./build/search-bench

THINK_CPP = tools/agents.cpp tools/agent_connectors.cpp
THINK_HEADERS = tools/think.h tools/agent_connectors.hpp retrieval/native/niyah_utf8.h

build/think-core.o: tools/think.c tools/think.h Makefile
	mkdir -p $(@D)
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -DTHINK_WITH_AGENTS -c $< -o $@

build/think: build/think-core.o $(THINK_CPP) $(THINK_HEADERS) Makefile
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -static $(THINK_CPP) $< -o $@

.PHONY: check-agents
check-agents: build/think
	sh tests/agents.sh build/think

all: build/think
check-host: check-agents

.PHONY: check-pe check-compat
check-components: check-pe check-compat
check-pe:
	$(MAKE) -C tools/pe test
	$(MAKE) -C tools/router test

check-compat:
	$(MAKE) -C hadeed/compat test

.PHONY: test-p1 test-wat check-freestanding-objdump
test-p1 test-wat check-freestanding-objdump:
	$(MAKE) -C hadeed/compat $@

.PHONY: check-ribat check-al-kimiyya
check-components: check-ribat check-al-kimiyya
check-ribat:
	$(MAKE) -C ribat test

build/al-kimiyya: experiments/al-kimiyya/vigenere.c
	mkdir -p $(@D)
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

check-al-kimiyya: build/al-kimiyya
	test "$$($< encrypt LEMON ATTACKATDAWN)" = LXFOPVEFRNHR
	test "$$($< decrypt LEMON LXFOPVEFRNHR)" = ATTACKATDAWN
	test "$$($< encrypt A '')" = ''
	! $< encrypt '' ABC
	! $< encrypt A 'A B'

.PHONY: check-verification check-kspike-bpf check-kspike-kernel
check-host: check-verification
check-verification:
	$(MAKE) -C verification check
	bash tests/clean-native-repo.sh

# Require an explicit invocation: Linux BPF capabilities are not available in
# every development environment. Failure to compile or load remains a failure.
check-kspike-bpf:
	$(MAKE) -C verification bpf

check-kspike-kernel:
	$(MAKE) -C verification kernel

.PHONY: check-native-sources
check-native-sources:
	sh tests/check-native-sources.sh
	sh tests/check-native-sources-test.sh

check-host: check-native-sources

PE64_SRCS = tools/pe/pe64_arena.c tools/pe/pe64_win32_abi.c
PE64_HDRS = tools/pe/pe64_arena.h tools/pe/pe64_win32_abi.h

build/pe64-run: tools/pe/pe64_cli.c $(PE64_SRCS) $(PE64_HDRS)
	mkdir -p $(@D)
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -static $(PE64_SRCS) $< -o $@

.PHONY: check-pe64
check-pe64: build/pe64-run
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -static tools/pe/pe64_arena.c tools/pe/test_pe64_arena.c -o build/test_pe64_arena
	$(CC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -static $(PE64_SRCS) tools/pe/test_pe64_exec.c -o build/test_pe64_exec
	./build/test_pe64_arena
	./build/test_pe64_exec
# INT8 tile GEMM: scalar oracle, AVX2 verification path and AMX target must
# match bit for bit. NEXUS_REQUIRE_AMX=1 fails when AMX is unavailable.
.PHONY: verify-nexus
check-host: verify-nexus
verify-nexus: asm
	$(MAKE) -C asm verify-nexus

# Each mutant in asm/tests/nexus-mutants.sh must make its verifier fail under
# GNU as and clang. Needs clang and a host with AVX2 and AMX.
.PHONY: verify-nexus-mutants
verify-nexus-mutants:
	$(MAKE) -C asm verify-nexus-mutants

# Rule T1: the nexus verifiers built with GNU as and with clang must be
# identical files. Needs clang.
.PHONY: verify-nexus-toolchains
verify-nexus-toolchains:
	$(MAKE) -C asm verify-nexus-toolchains
