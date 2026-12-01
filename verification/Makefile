CC ?= cc
NM ?= nm
OUT ?= ../build/verification
BPF_CC ?= clang
BPF_ARCH_INCLUDE ?= /usr/include/$(shell $(CC) -dumpmachine)
ASAN_OPTIONS ?= detect_leaks=1:halt_on_error=1
UBSAN_OPTIONS ?= halt_on_error=1
STRICT = -std=c11 -Wall -Wextra -Wpedantic -Werror
CORE_FLAGS = $(STRICT) -O2 -ffreestanding -fno-builtin -fno-stack-protector
CORE = mmr.c sha256.c
HEADERS = mmr.h sha256.h
PACKET = ../kspike/packet.c
PACKET_HEADERS = ../kspike/kspike.h

.PHONY: all check oracle sanitize freestanding check-symbols bpf kernel clean
.DELETE_ON_ERROR:
all: $(OUT)/test_mmr $(OUT)/test_packet

$(OUT):
	mkdir -p "$@"

$(OUT)/test_mmr: test_mmr.c $(CORE) $(HEADERS) | $(OUT)
	$(CC) $(STRICT) -O2 $(CPPFLAGS) $(CFLAGS) test_mmr.c $(CORE) $(LDFLAGS) -o "$@"

$(OUT)/test_packet: ../kspike/test_packet.c $(PACKET) $(PACKET_HEADERS) $(CORE) $(HEADERS) | $(OUT)
	$(CC) $(STRICT) -O2 $(CPPFLAGS) $(CFLAGS) ../kspike/test_packet.c $(PACKET) $(CORE) $(LDFLAGS) -o "$@"

$(OUT)/mmr.o: mmr.c $(HEADERS) | $(OUT)
	$(CC) $(CORE_FLAGS) -c mmr.c -o "$@"

$(OUT)/sha256.o: sha256.c sha256.h | $(OUT)
	$(CC) $(CORE_FLAGS) -c sha256.c -o "$@"

$(OUT)/packet.o: $(PACKET) $(PACKET_HEADERS) $(HEADERS) | $(OUT)
	$(CC) $(CORE_FLAGS) -c $(PACKET) -o "$@"

$(OUT)/freestanding: freestanding_probe.c start_x86_64.S $(OUT)/mmr.o $(OUT)/sha256.o $(OUT)/packet.o $(HEADERS)
	$(CC) $(CORE_FLAGS) -fno-pie -nostdlib -static -Wl,--no-undefined -Wl,-e,_start \
		start_x86_64.S freestanding_probe.c $(OUT)/mmr.o $(OUT)/sha256.o $(OUT)/packet.o -o "$@"

check-symbols: $(OUT)/freestanding
	@symbols="$$($(NM) -u "$(OUT)/freestanding")" || exit $$?; \
		if [ -n "$$symbols" ]; then printf '%s\n' "$$symbols"; exit 1; fi
	@printf '%s\n' 'freestanding link: zero undefined symbols; no libc or allocator linked'

freestanding: check-symbols
	$(OUT)/freestanding

$(OUT)/oracle: oracle.c ../engine/src/niyah_sha256.c ../engine/src/niyah_sha256.h $(CORE) $(HEADERS) $(PACKET) $(PACKET_HEADERS) | $(OUT)
	$(CC) $(STRICT) -O2 $(CPPFLAGS) $(CFLAGS) oracle.c ../engine/src/niyah_sha256.c $(CORE) $(PACKET) $(LDFLAGS) -o "$@"

oracle: $(OUT)/oracle
	$(OUT)/oracle $(OUT)/fixtures

check: all freestanding oracle
	$(OUT)/test_mmr
	$(OUT)/test_packet

sanitize: | $(OUT)
	$(CC) $(STRICT) -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie test_mmr.c $(CORE) -o $(OUT)/test_mmr_sanitize
	$(CC) $(STRICT) -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie ../kspike/test_packet.c $(PACKET) $(CORE) -o $(OUT)/test_packet_sanitize
	ASAN_OPTIONS="$(ASAN_OPTIONS)" UBSAN_OPTIONS="$(UBSAN_OPTIONS)" $(OUT)/test_mmr_sanitize
	ASAN_OPTIONS="$(ASAN_OPTIONS)" UBSAN_OPTIONS="$(UBSAN_OPTIONS)" $(OUT)/test_packet_sanitize
	$(CC) $(STRICT) -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -no-pie oracle.c ../engine/src/niyah_sha256.c $(CORE) $(PACKET) -o $(OUT)/oracle_sanitize
	ASAN_OPTIONS="$(ASAN_OPTIONS)" UBSAN_OPTIONS="$(UBSAN_OPTIONS)" $(OUT)/oracle_sanitize $(OUT)/fixtures_sanitize

# This is a separate gate: a host compiler cannot validate a BPF object.
$(OUT)/kspike.bpf.o: ../kspike/kspike.c $(PACKET) $(PACKET_HEADERS) $(CORE) $(HEADERS) | $(OUT)
	$(BPF_CC) -target bpf -mcpu=v3 -DNATIVE_BPF=1 -std=c11 -O2 -g -ffreestanding -fno-builtin \
		-fno-stack-protector -Wall -Wextra -Werror -I$(BPF_ARCH_INCLUDE) \
		-c ../kspike/kspike.c -o "$@"

bpf: $(OUT)/kspike.bpf.o

kernel: bpf oracle
	bash kernel_test.sh $(OUT)/kspike.bpf.o $(OUT)/fixtures $(OUT)/kernel-receipt.json

clean:
	rm -f $(OUT)/test_mmr $(OUT)/test_packet $(OUT)/oracle \
		$(OUT)/mmr.o $(OUT)/sha256.o $(OUT)/packet.o $(OUT)/freestanding \
		$(OUT)/test_mmr_sanitize $(OUT)/test_packet_sanitize $(OUT)/oracle_sanitize $(OUT)/kspike.bpf.o
