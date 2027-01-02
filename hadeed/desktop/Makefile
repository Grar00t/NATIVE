CC      ?= gcc
AS      ?= as
NASM    ?= nasm
LD      ?= ld
OBJCOPY ?= objcopy
QEMU    ?= qemu-system-x86_64

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

BUILD := build/desktop
IMAGE := $(BUILD)/hadeed-desktop.img
STAGE1_BYTES := 4096
KERNEL_LBA := 9
# Safe kernel.bin ceiling: 8 MiB (16384 sectors), loaded at 0x00100000..0x00900000.
# - stage1.asm uses a 24-bit INT 15h AH=87h move_dest base (strict ceiling 0x01000000 = 16 MiB,
#   max 15 MiB from 0x00100000) and a 16-bit KERNEL_SECTORS count (max 65535 sectors).
# - desktop/linker.ld, kernel/memory.c (LOW_RESERVED_END) and boot/uefi/loader.c
#   (KERNEL_RESERVED_END) all reserve 0x00100000..0x01000000 (15 MiB total), so an 8 MiB
#   kernel.bin leaves 7 MiB for .bss/.idt/.m4meta/.m4pt (currently ~3.72 MiB).
# - hadeed-desktop.img has no FAT32/partition table: sector 0 is boot.bin, sectors 1..8
#   are stage1.pad, sectors 9..16392 hold up to 8 MiB kernel.pad, with 7 spare sectors.
KERNEL_MAX_BYTES := 2097152
KERNEL_MAX_SECTORS := 4096
IMAGE_SECTORS := 4112

CFLAGS := -std=c11 -Oz -ffunction-sections -fdata-sections -Wall -Wextra -Wpedantic -Werror \
          -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
          -fno-pic -fno-pie -mno-red-zone -m64 -mgeneral-regs-only \
          -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables \
          -fno-unwind-tables -Ikernel -Idesktop -I$(BUILD) -MMD -MP $(EXTRA_CFLAGS)

# The same code generation as C, without exceptions, run-time types or
# anything that needs a C++ library.
CXXFLAGS := $(filter-out -std=c11 -Wpedantic,$(CFLAGS)) -std=c++20 -fno-exceptions -fno-rtti \
            -fno-threadsafe-statics -Iui

C_SOURCES := kernel/idt.c kernel/pic.c kernel/pit.c kernel/memory.c kernel/klog.c \
             kernel/heap.c kernel/ata.c kernel/fat32.c kernel/pci.c kernel/pci_cfg.c kernel/disk.c kernel/ahci.c kernel/nvme.c kernel/virtio_blk.c kernel/delay.c kernel/acpi_power.c kernel/acpi_madt.c kernel/power.c kernel/hid_mouse.c kernel/xhci.c \
             desktop/document.c desktop/media.c desktop/shell_line.c desktop/shell_text.c desktop/main.c desktop/input.c desktop/input_decode.c desktop/wm.c desktop/window_manager.c desktop/win32_input.c desktop/pe_info.c desktop/codec_arena.c desktop/llm.c desktop/q4_bridge.c desktop/g4_engine.c desktop/third_party_wiring.c desktop/plutovg_stubs.c \
             kernel/native_object.c tests/exclusive_harness.c tests/fat32_persist.c \
             kernel/user_mode.c kernel/net_stack.c kernel/dhcp.c kernel/tcp.c kernel/dns.c kernel/http.c kernel/tls.c kernel/net_dev.c kernel/e1000.c kernel/rtl8168.c kernel/virtio_net.c kernel/virtio_pci.c kernel/virtio_gpu.c kernel/virtio_snd.c kernel/apic.c kernel/smp.c kernel/dma.c kernel/fw_cfg.c \
             kernel/audio_ring.c kernel/audio_dev.c kernel/hda.c kernel/hda_graph.c
CXX_SOURCES := ui/formula.cpp ui/sheet_model.cpp ui/view.cpp ui/apps.cpp ui/viewer.cpp
ASM_SOURCES := kernel/entry.asm kernel/isr.asm kernel/smp_trampoline.asm desktop/ps2_irq.asm desktop/q4_dot_sse2.asm desktop/q4_dot_avx2.asm kernel/user_entry.asm desktop/user_programs.asm
COMPAT_C_SOURCES := compat/mem_pool.c compat/pe_loader.c compat/pe_page_permissions.c compat/test_pe_loader.c \
                    compat/win32_dispatch.c compat/kernel32_stubs.c compat/kernel32_extra.c compat/user32_gdi_bridge.c \
                    compat/user32_controls.c compat/user32_text.c compat/gdi32_draw.c compat/msvcrt_stubs.c compat/win32_crt_more.c \
                    compat/win32_extra_dlls1.c compat/win32_shlwapi.c compat/win32_shell32.c compat/win32_msvcp60.c compat/win32_media_net.c
COMPAT_OBJS := $(addprefix $(BUILD)/,$(COMPAT_C_SOURCES:.c=.o)) \
               $(BUILD)/compat/scrub_avx512.o $(BUILD)/compat/win32_trampoline.o
OBJECTS := $(addprefix $(BUILD)/,$(C_SOURCES:.c=.o) $(CXX_SOURCES:.cpp=.o) $(ASM_SOURCES:.asm=.o)) $(COMPAT_OBJS)

all: $(IMAGE)

$(BUILD)/%.o: %.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.cpp
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/ui/apps.o: $(wildcard ui/*.xml)

$(BUILD)/%.o: %.asm
	mkdir -p $(dir $@)
	$(AS) --64 $< -o $@

include desktop/text/text.mk

MINIZ_SRCS := vendor/miniz/miniz.c vendor/miniz/miniz_tdef.c vendor/miniz/miniz_tinfl.c vendor/miniz/miniz_zip.c
MINIZ_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(MINIZ_SRCS))
$(MINIZ_OBJS): CFLAGS += -Ivendor/miniz -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DNDEBUG -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -Wno-pedantic -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function
STB_OBJS := $(BUILD)/desktop/stb_wiring.o $(BUILD)/desktop/stb_ttf.o
# The language model is arithmetic: optimise it for speed and let it use SSE.
$(BUILD)/desktop/llm.o: CFLAGS := $(filter-out -Oz -mgeneral-regs-only,$(CFLAGS)) -O3 -msse -msse2 -fno-math-errno -fno-trapping-math
$(BUILD)/desktop/q4_bridge.o: CFLAGS := $(filter-out -Oz -mgeneral-regs-only,$(CFLAGS)) -O3 -msse -msse2 -fno-math-errno -fno-trapping-math
$(BUILD)/desktop/g4_engine.o: CFLAGS := $(filter-out -Oz -mgeneral-regs-only,$(CFLAGS)) -O3 -msse -msse2 -fno-math-errno -fno-trapping-math
$(STB_OBJS): CFLAGS := $(filter-out -mgeneral-regs-only,$(CFLAGS)) -msse -msse2 -D_FORTIFY_SOURCE=0 -isystem vendor/stb
LEXBOR_ALL_SRCS := $(shell find vendor/lexbor/source/lexbor -name '*.c' ! -path '*/ports/*')
LEXBOR_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(LEXBOR_ALL_SRCS))
$(LEXBOR_OBJS): CFLAGS := $(filter-out -mgeneral-regs-only -Wpedantic -Werror,$(CFLAGS)) -msse -msse2 -D_FORTIFY_SOURCE=0 -DLEXBOR_STATIC -Ivendor/lexbor/source -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-missing-field-initializers
# Hadeed's own wrappers keep -Werror -Wpedantic; vendor headers come in as
# system headers.
$(BUILD)/desktop/lexbor_port.o: CFLAGS := $(filter-out -mgeneral-regs-only,$(CFLAGS)) -msse -msse2 -D_FORTIFY_SOURCE=0 -DLEXBOR_STATIC -DHADEED_FREESTANDING_LIBC -isystem vendor/lexbor/source
$(BUILD)/desktop/archive_wiring.o: CFLAGS += -isystem vendor/miniz -DMINIZ_NO_STDIO -DMINIZ_NO_TIME
CODEC_OBJS := $(BUILD)/desktop/lexbor_port.o $(BUILD)/desktop/archive_wiring.o
TEXT_OBJS := $(BUILD)/desktop/text/text.o $(TEXT_GEN)/sheenbidi.o
BEARSSL_SRCS := $(shell find vendor/bearssl/src -name '*.c')
BEARSSL_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(BEARSSL_SRCS))
$(BEARSSL_OBJS): CFLAGS += -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -DBR_USE_URANDOM=0 -DBR_USE_GETENTROPY=0 -DBR_USE_WIN32_RAND=0 -DBR_USE_UNIX_TIME=0 -DBR_USE_WIN32_TIME=0 -DBR_AES_X86NI=0 -DBR_RDRAND=0 -DBR_64=1 -Ivendor/bearssl/inc -Ivendor/bearssl/src -Wno-pedantic -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-type-limits
$(BUILD)/kernel/tls.o: CFLAGS += -isystem vendor/bearssl/inc

$(BUILD)/desktop/main.o: CFLAGS += -Idesktop/text -I$(TEXT_GEN) -Icompat -Iui -DKERNEL_FILE_LIMIT=$(KERNEL_MAX_BYTES)UL -DDESKTOP_IMAGE_SECTORS=$(IMAGE_SECTORS)ULL
$(BUILD)/desktop/pe_info.o: CFLAGS += -Icompat
$(BUILD)/desktop/main.o: desktop/codecs.h desktop/hal.inc ui/ui.h ui/hal.h desktop/input.h desktop/shell_line.h desktop/shell_text.h desktop/rtc.h desktop/theme.h desktop/layout.h desktop/icon_grid.h desktop/third_party/olive.c \
                         desktop/text/text.h $(TEXT_GEN)/atlas.h $(BUILD)/icons.h \
                         $(BUILD)/c11_tokens.h compat/win32_dispatch.h

$(BUILD)/generate-icons: desktop/generate_icons.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

$(BUILD)/icons.h: desktop/icons.txt $(BUILD)/generate-icons
	$(BUILD)/generate-icons $< $@

$(BUILD)/generate-tokens: desktop/generate_tokens.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@ -lm

$(BUILD)/c11_tokens.h: desktop/identity/tokens/c11.tokens.json $(BUILD)/generate-tokens
	$(BUILD)/generate-tokens $< $@

$(BUILD)/compat/%.o: CFLAGS += -DPE_FREESTANDING -Icompat
$(BUILD)/tests/exclusive_harness.o: CFLAGS += -DHADEED_HARNESS_COMPAT -Icompat
$(BUILD)/compat/scrub_avx512.o: compat/scrub_avx512.asm
	mkdir -p $(dir $@)
	$(NASM) -f elf64 -Werror $< -o $@
$(BUILD)/compat/win32_trampoline.o: compat/win32_trampoline.asm
	mkdir -p $(dir $@)
	$(NASM) -f elf64 -Werror $< -o $@

$(BUILD)/desktop/input.o: desktop/input.h

$(BUILD)/kernel.elf: $(OBJECTS) $(TEXT_OBJS) $(MINIZ_OBJS) $(STB_OBJS) $(LEXBOR_OBJS) $(CODEC_OBJS) $(BEARSSL_OBJS) desktop/linker.ld
	$(LD) -m elf_x86_64 -nostdlib --build-id=none -z noexecstack --gc-sections \
	    -T desktop/linker.ld -o $@ $(OBJECTS) $(TEXT_OBJS) $(MINIZ_OBJS) $(STB_OBJS) $(LEXBOR_OBJS) $(CODEC_OBJS) $(BEARSSL_OBJS)
	@undefined=$$(nm -u $@); test -z "$$undefined" || \
	    { echo "undefined kernel symbols: $$undefined" >&2; exit 1; }

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@
	@test $$(wc -c < $@) -gt 0
	@test $$(wc -c < $@) -le $(KERNEL_MAX_BYTES)

$(BUILD)/stage1.o: desktop/stage1.asm desktop/vbe.inc $(BUILD)/kernel.bin
	@set -eu; bytes=$$(wc -c < $(BUILD)/kernel.bin); \
	sectors=$$(( (bytes + 511) / 512 )); \
	test $$sectors -gt 0; test $$sectors -le $(KERNEL_MAX_SECTORS); \
	$(AS) --64 --defsym KERNEL_SECTORS=$$sectors $< -o $@

$(BUILD)/stage1.bin: $(BUILD)/stage1.o
	$(LD) -m elf_x86_64 -nostdlib --build-id=none -Ttext 0x8000 \
	    --oformat binary -e stage1 -o $@ $<
	@test $$(wc -c < $@) -gt 0
	@test $$(wc -c < $@) -le $(STAGE1_BYTES)

$(BUILD)/stage1.pad: $(BUILD)/stage1.bin
	dd if=/dev/zero of=$@ bs=1 count=$(STAGE1_BYTES) status=none
	dd if=$< of=$@ conv=notrunc status=none

$(BUILD)/boot.o: boot/bootloader.asm
	mkdir -p $(dir $@)
	$(AS) --64 $< -o $@

$(BUILD)/boot.bin: $(BUILD)/boot.o
	$(LD) -m elf_x86_64 -nostdlib --build-id=none -Ttext 0x7c00 \
	    --oformat binary -e start -o $@ $<
	@test $$(wc -c < $@) -eq 512
	@test "$$(tail -c 2 $@ | od -An -tx1 | tr -d ' \n')" = 55aa

$(BUILD)/kernel.pad: $(BUILD)/kernel.bin
	@set -eu; bytes=$$(wc -c < $<); sectors=$$(( (bytes + 511) / 512 )); \
	count=$$(( sectors * 512 )); \
	dd if=/dev/zero of=$@ bs=1 count=$$count status=none; \
	dd if=$< of=$@ conv=notrunc status=none

$(IMAGE): $(BUILD)/boot.bin $(BUILD)/stage1.pad $(BUILD)/kernel.pad
	dd if=/dev/zero of=$@ bs=512 count=$(IMAGE_SECTORS) status=none
	dd if=$(BUILD)/boot.bin of=$@ conv=notrunc status=none
	dd if=$(BUILD)/stage1.pad of=$@ bs=512 seek=1 conv=notrunc status=none
	dd if=$(BUILD)/kernel.pad of=$@ bs=512 seek=$(KERNEL_LBA) conv=notrunc status=none

$(BUILD)/qmp-json.o: ../third_party/yyjson/yyjson.c ../third_party/yyjson/yyjson.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -DYYJSON_DISABLE_FILE=1 -DYYJSON_DISABLE_NON_STANDARD=1 -c $< -o $@

$(BUILD)/desktop-check-wm.o: desktop/wm.c desktop/wm.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Idesktop -c $< -o $@

$(BUILD)/desktop-check: desktop/check.cpp $(BUILD)/qmp-json.o $(BUILD)/desktop-check-wm.o
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -Idesktop -I../third_party/yyjson $^ -o $@

$(BUILD)/rtc-test: desktop/rtc_test.c desktop/rtc.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Idesktop $< -o $@

$(BUILD)/hid-mouse-test: tests/hid_mouse_test.c kernel/hid_mouse.c kernel/hid_mouse.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Ikernel tests/hid_mouse_test.c kernel/hid_mouse.c -o $@

$(BUILD)/acpi-power-test: tests/acpi_power_test.c kernel/acpi_power.c kernel/acpi_power.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Ikernel tests/acpi_power_test.c kernel/acpi_power.c -o $@

# Restart and power off without the desktop: QEMU has to end by itself, and
# the log says by which way.
.PHONY: power-boot
power-boot: $(IMAGE)
	@set -eu; b=$(abspath $(BUILD)); \
	for machine in pc q35; do for want in power-off:POWER_OFF restart:POWER_RESTART; do \
	log=$$b/power-boot.log; : > $$log; \
	case $$machine in pc) disk="-drive file=$(IMAGE),format=raw,if=ide,snapshot=on";; \
	q35) disk="-drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0";; esac; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine $$machine,accel=tcg -m 64M -vga std -nic none $$disk -boot c \
	    -fw_cfg name=opt/hadeed/$${want%%:*}-test,string=1 -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "power-boot: $$machine $$want: QEMU did not end by itself" >&2; grep POWER $$log >&2; exit 1; }; \
	grep -q "^POWER_ACPI off=1 " $$log || { echo "power-boot: $$machine 64M: expected POWER_ACPI off=1" >&2; grep POWER $$log >&2; exit 1; }; \
	grep -q "^$${want##*:}$$" $$log || { echo "power-boot: $$machine: no $${want##*:}" >&2; exit 1; }; \
	echo "power-boot: $$machine 64M $${want%%:*} passed"; done; done; \
	for ram in 4G 8G; do for machine in pc q35; do \
	log=$$b/power-boot-$$machine-$$ram.log; : > $$log; \
	case $$machine in pc) disk="-drive file=$(IMAGE),format=raw,if=ide,snapshot=on";; \
	q35) disk="-drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0";; esac; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine $$machine,accel=tcg -m $$ram -vga std -nic none $$disk -boot c \
	    -fw_cfg name=opt/hadeed/power-off-test,string=1 -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "power-boot: $$machine $$ram power-off: QEMU did not end by itself" >&2; grep POWER $$log >&2; exit 1; }; \
	grep -q "^POWER_ACPI off=1 .*tbl_delta=0$$" $$log || { echo "power-boot: $$machine $$ram: expected POWER_ACPI off=1 tbl_delta=0" >&2; grep POWER $$log >&2; exit 1; }; \
	grep -q "^POWER_OFF$$" $$log || { echo "power-boot: $$machine $$ram: no POWER_OFF" >&2; exit 1; }; \
	echo "power-boot: $$machine $$ram power-off passed (off=1 tbl_delta=0)"; done; done

$(BUILD)/shell-test: tests/shell_test.c desktop/shell_line.c desktop/shell_line.h desktop/shell_text.c desktop/shell_text.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Idesktop tests/shell_test.c desktop/shell_line.c desktop/shell_text.c -o $@

.PHONY: shell-test
shell-test: $(BUILD)/shell-test
	$(BUILD)/shell-test

# The C++ interface on the host, with the kernel's fonts and a HAL made of
# memory. The frames it draws are left in $(BUILD)/ui.
$(BUILD)/ui-test: tests/ui_test.cpp $(CXX_SOURCES) $(wildcard ui/*.hpp ui/*.h ui/*.xml) \
                  desktop/text/text.c desktop/text/text.h $(TEXT_GEN)/atlas.h $(TEXT_GEN)/sheenbidi.o
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I$(TEXT) -I$(TEXT_GEN) -I$(SHEEN)/Headers \
	    -c desktop/text/text.c -o $(BUILD)/ui-test-text.o
	$(CXX) -std=c++20 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror \
	    -no-pie -Iui -I$(TEXT) -I$(TEXT_GEN) -I$(SHEEN)/Headers tests/ui_test.cpp $(CXX_SOURCES) $(BUILD)/ui-test-text.o \
	    $(TEXT_GEN)/sheenbidi.o -o $@

.PHONY: ui-test
ui-test: $(BUILD)/ui-test
	mkdir -p $(BUILD)/ui
	$(BUILD)/ui-test $(BUILD)/ui

# The Viewer's decoders on the host, with the real libraries and sanitizers.
CODEC_SAN := -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
.PHONY: llm-test
llm-test: tests/llm_test.c desktop/llm.c desktop/llm.h
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -O1 -g -fno-math-errno -Wall -Wextra -Wpedantic -Werror -D_POSIX_C_SOURCE=200809L \
	    -fsanitize=address,undefined -fno-sanitize-recover=all desktop/llm.c tests/llm_test.c -o $(BUILD)/llm-test
	$(BUILD)/llm-test

.PHONY: q4-bridge-test
q4-bridge-test: tests/q4_bridge_test.c desktop/q4_bridge.c desktop/q4_bridge.h desktop/q4_dot_sse2.asm desktop/q4_dot_avx2.asm
	@mkdir -p $(BUILD)
	$(AS) --64 desktop/q4_dot_sse2.asm -o $(BUILD)/q4_dot_sse2_host.o
	$(AS) --64 desktop/q4_dot_avx2.asm -o $(BUILD)/q4_dot_avx2_host.o
	$(CC) -std=c11 -O1 -g -msse -msse2 -fno-math-errno -Wall -Wextra -Wpedantic -Werror -Idesktop \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    desktop/q4_bridge.c tests/q4_bridge_test.c $(BUILD)/q4_dot_sse2_host.o $(BUILD)/q4_dot_avx2_host.o -lm -o $(BUILD)/q4-bridge-test
	$(BUILD)/q4-bridge-test

.PHONY: g4-engine-test
g4-engine-test: tests/g4_engine_host_test.c desktop/g4_engine.c desktop/g4_engine.h desktop/q4_bridge.c desktop/q4_bridge.h desktop/q4_dot_sse2.asm desktop/q4_dot_avx2.asm
	@mkdir -p $(BUILD)
	$(AS) --64 desktop/q4_dot_sse2.asm -o $(BUILD)/q4_dot_sse2_host.o
	$(AS) --64 desktop/q4_dot_avx2.asm -o $(BUILD)/q4_dot_avx2_host.o
	$(CC) -std=c11 -O1 -g -msse -msse2 -fno-math-errno -Wall -Wextra -Wpedantic -Werror -Idesktop \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    desktop/q4_bridge.c desktop/g4_engine.c tests/g4_engine_host_test.c \
	    $(BUILD)/q4_dot_sse2_host.o $(BUILD)/q4_dot_avx2_host.o -pthread -o $(BUILD)/g4-engine-test
	$(BUILD)/g4-engine-test

.PHONY: g4-full-boot
g4-full-boot: $(IMAGE)
	@test -n "$(G4Q_IMG)" || { echo "Usage: make -f desktop/Makefile g4-full-boot G4Q_IMG=/path/to/model.g4q" >&2; exit 2; }
	@set -eu; b=$(abspath $(BUILD)); log=$$b/g4-full-boot.log; rm -f $$log; : > $$log; \
	timeout -k 2 240 $(QEMU) -machine q35,accel=kvm -cpu host -smp 12 -m 512M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=none,id=bootd,snapshot=on \
	    -device piix3-ide,id=ide0 -device ide-hd,drive=bootd,bus=ide0.0 -boot c \
	    -drive file="$(G4Q_IMG)",format=raw,if=none,id=g4d,readonly=on,cache=writeback \
	    -device virtio-blk-pci,drive=g4d,disable-legacy=on \
	    -fw_cfg name=opt/hadeed/g4-run-test,string=1 \
	    -fw_cfg name=opt/hadeed/power-off-test,string=1 \
	    -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "g4-full-boot: QEMU did not power off" >&2; tail -n 30 $$log >&2; exit 1; }; \
	grep -q '^VIRTIO_BLK ok dev=vda sectors=33729032 ro=1 flush=1$$' $$log || { echo "g4-full-boot: virtio disk mismatch" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^SMP_ONLINE 12/12 ' $$log || { echo "g4-full-boot: expected SMP_ONLINE 12/12" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^SMP_WORKERS active=12 jobs=12 ok=1$$' $$log || { echo "g4-full-boot: SMP workers failed" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^G4_DISK found=vda lba=0 layers=60 file_bytes=17269264384$$' $$log || { echo "g4-full-boot: G4 disk mismatch" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^G4_ISA avx2=1 workers=12$$' $$log || { echo "g4-full-boot: expected AVX2 with 12 workers" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^G4_PROGRESS pos=0 layer=60/60$$' $$log || { echo "g4-full-boot: prefill did not reach 60/60" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^G4_PROGRESS pos=5 layer=60/60$$' $$log || { echo "g4-full-boot: decode did not reach 60/60" >&2; cat $$log >&2; exit 1; }; \
	grep -qE '^G4_TOK0 id=68890 ms=[1-9][0-9]* bytes_read=17270895104$$' $$log || { echo "g4-full-boot: tok0 mismatch or ms=0" >&2; cat $$log >&2; exit 1; }; \
	grep -qE '^G4_TOK1 id=236761 ms=[1-9][0-9]* bytes_read=34541776896$$' $$log || { echo "g4-full-boot: tok1 mismatch or ms=0" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^G4_FULL_BOOT ok=1 layers=60 tok0=68890 tok1=236761$$' $$log || { echo "g4-full-boot: full boot mismatch" >&2; cat $$log >&2; exit 1; }; \
	grep -q '^POWER_OFF$$' $$log || { echo "g4-full-boot: no POWER_OFF" >&2; cat $$log >&2; exit 1; }; \
	grep -E '^(VIRTIO_BLK|SMP_ONLINE|SMP_WORKERS|G4_|POWER_OFF)' $$log; \
	echo "g4-full-boot: passed (60 layers, tok0=68890, tok1=236761)"

.PHONY: q4-bridge-boot
q4-bridge-boot: $(IMAGE)
	@set -eu; b=$(abspath $(BUILD)); log=$$b/q4-bridge-boot.log; : > $$log; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine q35,accel=tcg -smp 4 -m 256M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0 -boot c \
	    -fw_cfg name=opt/hadeed/q4-bridge-test,string=1 -fw_cfg name=opt/hadeed/power-off-test,string=1 \
	    -display none -serial none -monitor none -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "q4-bridge-boot: QEMU did not power off" >&2; tail -n 30 $$log >&2; exit 1; }; \
	grep -q "^SMP_ONLINE 4/4 " $$log || { echo "q4-bridge-boot: expected SMP_ONLINE 4/4" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^SMP_WORKERS active=4 .* ok=1$$" $$log || { echo "q4-bridge-boot: expected SMP_WORKERS active=4 ok=1" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^Q4_BRIDGE_BOOT ok=1 workers=4$$" $$log || { echo "q4-bridge-boot: expected Q4_BRIDGE_BOOT ok=1 workers=4" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^Q4_BRIDGE_HASH 14856488815894124581$$" $$log || { echo "q4-bridge-boot: Q4_BRIDGE_HASH mismatch" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^POWER_OFF$$" $$log || { echo "q4-bridge-boot: no POWER_OFF" >&2; cat $$log >&2; exit 1; }; \
	echo "q4-bridge-boot: q35 -smp 4 passed ($$(grep '^Q4_BRIDGE_BOOT ' $$log), $$(grep '^Q4_BRIDGE_HASH ' $$log))"

# The ai answer guard: Niyah's loop-stop vectors and what is shown per stop.
.PHONY: ai-guard-test
ai-guard-test: tests/ai_guard_test.c desktop/ai_guard.h
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Wpedantic -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all tests/ai_guard_test.c -o $(BUILD)/ai-guard-test
	$(BUILD)/ai-guard-test

CODEC_HOST_SRCS := tests/codecs_test.c desktop/codec_arena.c desktop/stb_wiring.c desktop/stb_ttf.c desktop/lexbor_port.c \
                   desktop/archive_wiring.c
$(BUILD)/codecs-test: $(CODEC_HOST_SRCS) desktop/codecs.h ui/hal.h
	rm -rf $(BUILD)/codecs-host && mkdir -p $(BUILD)/codecs-host
	set -e; for f in $(LEXBOR_ALL_SRCS) $(MINIZ_SRCS); do \
	    $(HOSTCC) -std=c11 $(CODEC_SAN) -D_POSIX_C_SOURCE=200809L -DLEXBOR_STATIC -Ivendor/lexbor/source -Ivendor/miniz \
	        -c $$f -o $(BUILD)/codecs-host/$$(echo $$f | tr / _).o; done
	set -e; for f in $(CODEC_HOST_SRCS); do \
	    $(HOSTCC) -std=c11 $(CODEC_SAN) -Wall -Wextra -Wpedantic -Werror -Idesktop -DLEXBOR_STATIC \
	        -isystem vendor/lexbor/source -isystem vendor/miniz -isystem vendor/stb \
	        -c $$f -o $(BUILD)/codecs-host/$$(basename $$f .c).o; done
	$(HOSTCC) $(CODEC_SAN) $(BUILD)/codecs-host/*.o -o $@

.PHONY: codecs-test
codecs-test: $(BUILD)/codecs-test
	$(BUILD)/codecs-test

# QEMU has no RTL8168, so the driver runs against a model of the chip.
$(BUILD)/rtl8168-test: tests/rtl8168_test.c kernel/rtl8168.c kernel/rtl8168.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DHADEED_HOST_TEST -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wpedantic -Werror -Ikernel \
	    tests/rtl8168_test.c kernel/rtl8168.c -o $@

.PHONY: rtl8168-test
rtl8168-test: $(BUILD)/rtl8168-test
	$(BUILD)/rtl8168-test

$(BUILD)/memory-test: tests/memory_test.c kernel/memory.c kernel/memory.h kernel/dma.c kernel/dma.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DHADEED_HOST_TEST -Wall -Wextra -Wpedantic -Werror -Ikernel tests/memory_test.c kernel/memory.c kernel/dma.c -o $@

.PHONY: memory-test
memory-test: $(BUILD)/memory-test
	$(BUILD)/memory-test

$(BUILD)/klog-test: tests/klog_test.c kernel/klog.c kernel/klog.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Ikernel tests/klog_test.c kernel/klog.c -o $@

.PHONY: klog-test
klog-test: $(BUILD)/klog-test
	$(BUILD)/klog-test

$(BUILD)/hda-graph-test: tests/hda_graph_test.c kernel/hda_graph.c kernel/hda_graph.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Ikernel tests/hda_graph_test.c kernel/hda_graph.c -o $@

.PHONY: hda-graph-test
hda-graph-test: $(BUILD)/hda-graph-test
	$(BUILD)/hda-graph-test

$(BUILD)/pci-test: tests/pci_test.c kernel/pci.c kernel/pci.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Ikernel tests/pci_test.c kernel/pci.c -o $@

.PHONY: pci-test
pci-test: $(BUILD)/pci-test
	$(BUILD)/pci-test

$(BUILD)/acpi-madt-test: tests/acpi_madt_test.c kernel/acpi_madt.c kernel/acpi_madt.h kernel/apic.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Wall -Wextra -Wpedantic -Werror -Ikernel tests/acpi_madt_test.c kernel/acpi_madt.c -o $@

.PHONY: acpi-madt-test
acpi-madt-test: $(BUILD)/acpi-madt-test
	$(BUILD)/acpi-madt-test

.PHONY: smp-boot
smp-boot: $(IMAGE)
	@set -eu; b=$(abspath $(BUILD)); \
	for machine in pc q35; do \
	log=$$b/smp-boot-$$machine.log; : > $$log; \
	case $$machine in pc) disk="-drive file=$(IMAGE),format=raw,if=ide,snapshot=on";; \
	q35) disk="-drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0";; esac; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine $$machine,accel=tcg -smp 4 -m 256M -vga std -nic none $$disk -boot c \
	    -fw_cfg name=opt/hadeed/power-off-test,string=1 -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "smp-boot: $$machine: QEMU did not power off" >&2; tail -n 20 $$log >&2; exit 1; }; \
	grep -q "^LAPIC_CAL src=pit " $$log || { echo "smp-boot: $$machine: no LAPIC_CAL src=pit" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^APIC_MODE ioapic+lapic_timer pic_masked=1 " $$log || { echo "smp-boot: $$machine: no APIC_MODE pic_masked=1" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^SMP_ONLINE 4/4 " $$log || { echo "smp-boot: $$machine: expected SMP_ONLINE 4/4" >&2; cat $$log >&2; exit 1; }; \
	grep -q "NONUSABLE_MAPPED 0" $$log || { echo "smp-boot: $$machine: nonusable mapped" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^POWER_OFF$$" $$log || { echo "smp-boot: $$machine: no POWER_OFF" >&2; cat $$log >&2; exit 1; }; \
	echo "smp-boot: $$machine -smp 4 passed (ioapic+lapic_timer, pic_masked=1, SMP_ONLINE 4/4)"; done; \
	log=$$b/smp-boot-corrupt-madt.log; : > $$log; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine pc,accel=tcg -m 64M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=ide,snapshot=on -boot c \
	    -fw_cfg name=opt/hadeed/corrupt-madt,string=1 -fw_cfg name=opt/hadeed/power-off-test,string=1 \
	    -display none -serial none -monitor none -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "smp-boot: corrupt-madt: QEMU did not power off" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^APIC_MODE pic_fallback=1$$" $$log || { echo "smp-boot: corrupt-madt: expected APIC_MODE pic_fallback=1" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^POWER_OFF$$" $$log || { echo "smp-boot: corrupt-madt: no POWER_OFF" >&2; cat $$log >&2; exit 1; }; \
	echo "smp-boot: corrupt-madt fallback passed (APIC_MODE pic_fallback=1)"; \
	log=$$b/smp-boot-hpet-cal.log; : > $$log; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine q35,accel=tcg -smp 2 -m 128M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0 -boot c \
	    -fw_cfg name=opt/hadeed/lapic-cal-skip-pit,string=1 -fw_cfg name=opt/hadeed/power-off-test,string=1 \
	    -display none -serial none -monitor none -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "smp-boot: hpet-cal: QEMU did not power off" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^LAPIC_CAL src=hpet " $$log || { echo "smp-boot: hpet-cal: expected LAPIC_CAL src=hpet" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^SMP_ONLINE 2/2 " $$log || { echo "smp-boot: hpet-cal: expected SMP_ONLINE 2/2" >&2; cat $$log >&2; exit 1; }; \
	echo "smp-boot: hpet-cal passed (LAPIC_CAL src=hpet, SMP_ONLINE 2/2)"; \
	log=$$b/smp-boot-x2apic.log; : > $$log; \
	if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then accel=kvm; cpu="host,+x2apic"; else accel=tcg; cpu="max,+x2apic"; fi; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine q35,accel=$$accel -cpu $$cpu -smp 4 -m 256M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0 -boot c \
	    -fw_cfg name=opt/hadeed/force-x2apic,string=1 -fw_cfg name=opt/hadeed/power-off-test,string=1 \
	    -display none -serial none -monitor none -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "smp-boot: x2apic ($$accel): QEMU did not power off" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^APIC_MODE ioapic+lapic_timer pic_masked=1 x2apic=1 " $$log || { echo "smp-boot: x2apic: expected x2apic=1" >&2; cat $$log >&2; exit 1; }; \
	grep -q "^SMP_ONLINE 4/4 " $$log || { echo "smp-boot: x2apic: expected SMP_ONLINE 4/4" >&2; cat $$log >&2; exit 1; }; \
	echo "smp-boot: x2apic ($$accel -cpu $$cpu) -smp 4 passed (x2apic=1, SMP_ONLINE 4/4)"; \
	if grep -h "^SMP_AP_ONLINE " $$b/smp-boot-pc.log $$b/smp-boot-q35.log $$log | grep -qv " pat4=0x01 cr0=0x80000013$$"; then \
	    echo "smp-boot: an AP runs without WC PAT, SSE, or caches" >&2; exit 1; fi; \
	for wlog in $$b/smp-boot-pc.log $$b/smp-boot-q35.log $$log; do \
	    grep -q "^SMP_WORKERS active=4 .* ok=1$$" $$wlog || { echo "smp-boot: $$wlog: expected SMP_WORKERS active=4 ok=1" >&2; cat $$wlog >&2; exit 1; }; \
	done; \
	for case in \
	  "stray-vector:stray-vector:^APIC_MODE ioapic:^SMP_ONLINE 4/4 " \
	  "timer-dead:lapic-timer-dead:^LAPIC_TIMER no interrupt$$:^APIC_MODE pic_fallback=1$$" \
	  "hpet-stuck:lapic-cal-skip-pit hpet-stuck:^LAPIC_CAL hpet timeout$$:^APIC_MODE pic_fallback=1$$" \
	  "bad-cpus:madt-bad-cpus:^SMP_AP_SKIP id=255$$:^SMP_AP_SKIP id=256$$:^SMP_AP_SKIP id=9$$:^SMP_ONLINE 4/4 " \
	  "late-ap:late-ap:^SMP_AP_TIMEOUT id=1 parked$$:^SMP_AP_ONLINE id=2 online=2 :^SMP_ONLINE 3/4 bsp=0 arrived=2$$:^SMP_WORKERS active=3 .* ok=1$$"; do \
	name=$${case%%:*}; rest=$${case#*:}; hooks=$${rest%%:*}; wants=$${rest#*:}; \
	log=$$b/smp-boot-$$name.log; : > $$log; set --; \
	for hook in $$hooks tick-test power-off-test; do set -- "$$@" -fw_cfg name=opt/hadeed/$$hook,string=1; done; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine q35,accel=tcg -smp 4 -m 256M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=none,id=b,snapshot=on -device piix3-ide,id=p -device ide-hd,drive=b,bus=p.0 -boot c \
	    "$$@" -display none -serial none -monitor none -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "smp-boot: $$name: QEMU did not power off" >&2; tail -n 30 $$log >&2; exit 1; }; \
	wants="$$wants:^TICKS_IN_200_MS [1-9]:^POWER_OFF$$"; \
	while [ -n "$$wants" ]; do want=$${wants%%:*}; \
	    grep -q "$$want" $$log || { echo "smp-boot: $$name: no line matches $$want" >&2; cat $$log >&2; exit 1; }; \
	    case $$wants in *:*) wants=$${wants#*:};; *) wants=;; esac; done; \
	echo "smp-boot: $$name passed ($$(grep '^TICKS_IN' $$log))"; done

.PHONY: acpi-power-test
acpi-power-test: $(BUILD)/acpi-power-test
	$(BUILD)/acpi-power-test

.PHONY: hid-mouse-test
hid-mouse-test: $(BUILD)/hid-mouse-test
	$(BUILD)/hid-mouse-test

rtc-test: $(BUILD)/rtc-test
	$(BUILD)/rtc-test

$(BUILD)/wm-test: desktop/wm_test.c desktop/wm.c desktop/wm.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(APP_TEST_CFLAGS) -Idesktop \
	    desktop/wm_test.c desktop/wm.c -o $@

wm-test: $(BUILD)/wm-test $(BUILD)/compositor-test
	$(BUILD)/wm-test
	$(BUILD)/compositor-test

$(BUILD)/compositor-test: desktop/window_manager_test.c desktop/window_manager.c desktop/window_manager.h \
                          desktop/wm.c desktop/wm.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(APP_TEST_CFLAGS) -Idesktop \
	    desktop/window_manager_test.c desktop/window_manager.c desktop/wm.c -o $@

$(BUILD)/win32-input-test: desktop/win32_input_test.c desktop/win32_input.c desktop/win32_input.h desktop/input.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(APP_TEST_CFLAGS) -Idesktop \
	    desktop/win32_input_test.c desktop/win32_input.c -o $@

win32-input-test: $(BUILD)/win32-input-test
	$(BUILD)/win32-input-test

APP_TEST_CFLAGS ?=
$(BUILD)/app-test: desktop/app_test.c desktop/document.c desktop/document.h desktop/media.c \
                   desktop/media.h desktop/saved_settings.h desktop/input_ring.h desktop/input.h desktop/input_decode.c \
                   desktop/input_decode.h desktop/text/utf8.h desktop/box.h desktop/layout.h \
                   desktop/pe_info.c desktop/pe_info.h compat/pe_loader.c compat/pe_loader.h compat/pe_page_permissions.c compat/pe_page_permissions.h \
                   compat/mem_pool.c compat/mem_pool.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(APP_TEST_CFLAGS) -Idesktop -Icompat \
	    desktop/app_test.c desktop/document.c desktop/media.c desktop/input_decode.c \
	    desktop/pe_info.c compat/pe_loader.c compat/pe_page_permissions.c compat/mem_pool.c -o $@

app-test: $(BUILD)/app-test
	$(BUILD)/app-test

$(BUILD)/gen-app-fixture: desktop/gen_app_fixture.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

$(BUILD)/fat32-test: tests/fat32_test.c kernel/fat32.c kernel/fat32.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Ikernel tests/fat32_test.c kernel/fat32.c -o $@

$(BUILD)/gen-fat32-fixture: tests/gen_fat32_fixture.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

MKFS_FAT := $(shell command -v mkfs.fat 2>/dev/null || echo /usr/sbin/mkfs.fat)
FSCK_FAT := $(shell command -v fsck.fat 2>/dev/null || echo /usr/sbin/fsck.fat)

build/compat/test_cli.exe: compat/test_cli.asm compat/pe64_macros.inc
	$(MAKE) -C compat ../build/compat/test_cli.exe

build/compat/test_gui.exe: compat/test_gui.asm compat/pe64_macros.inc
	$(MAKE) -C compat ../build/compat/test_gui.exe

$(BUILD)/fat32-d.img: $(BUILD)/gen-fat32-fixture $(BUILD)/gen-app-fixture build/compat/test_cli.exe build/compat/test_gui.exe desktop/Makefile
	mkdir -p $(dir $@)
	rm -f $@
	$(BUILD)/gen-fat32-fixture $(BUILD)/hello.txt $(BUILD)/multi.bin
	$(BUILD)/gen-app-fixture $(BUILD)/note.txt $(BUILD)/pic.qoi
	dd if=/dev/zero of=$@ bs=512 count=655360 status=none
	$(MKFS_FAT) -F 32 -i 44445555 -n HADEED_D -s 8 $@ >/dev/null
	mmd -i $@ ::/SUB
	mcopy -i $@ $(BUILD)/hello.txt ::/HELLO.TXT
	mcopy -i $@ $(BUILD)/multi.bin ::/SUB/MULTI.BIN
	mcopy -i $@ $(BUILD)/note.txt ::/NOTE.TXT
	mcopy -i $@ $(BUILD)/pic.qoi ::/PIC.QOI
	mcopy -i $@ build/compat/test_cli.exe ::/TEST.EXE
	mcopy -i $@ build/compat/test_gui.exe ::/GUI.EXE
	$(FSCK_FAT) -n $@

fat32-test: $(BUILD)/fat32-test $(BUILD)/fat32-d.img
	$(BUILD)/fat32-test $(BUILD)/fat32-d.img

# The write path on RAM volumes, with injected failures, then fsck.fat on the
# volume it leaves.
$(BUILD)/fat32-write-test: tests/fat32_write_test.c kernel/fat32.c kernel/fat32.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -Ikernel tests/fat32_write_test.c kernel/fat32.c -o $@

.PHONY: fat32-write-test
fat32-write-test: $(BUILD)/fat32-write-test
	$(BUILD)/fat32-write-test $(BUILD)/fat32-write-test.img
	$(FSCK_FAT) -n $(BUILD)/fat32-write-test.img

$(BUILD)/fat32-persist-host: tests/fat32_persist_host.c tests/fat32_persist.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

# Writes to a scratch copy of the D: image in one boot, checks the image on
# the host, then reads it in a second boot. Once for each disk controller.
FAT32_PERSIST_DISKS := ata ahci nvme virtio
.PHONY: fat32-persist-boot
fat32-persist-boot: $(IMAGE) $(BUILD)/fat32-d.img $(BUILD)/fat32-persist-host
	@set -eu; b=$(abspath $(BUILD)); golden=$$(sha256sum < $$b/fat32-d.img); \
	want=$$($$b/fat32-persist-host $$b/fat32-persist.want); echo "host: $$want"; \
	for dev in $(FAT32_PERSIST_DISKS); do \
	img=$$b/fat32-persist-$$dev.img; cp $$b/fat32-d.img $$img; \
	case $$dev in \
	ata) disk="-drive file=$$img,format=raw,if=ide,index=1,media=disk";; \
	ahci) disk="-drive file=$$img,format=raw,if=none,id=d0 -device ich9-ahci,id=ahci -device ide-hd,drive=d0,bus=ahci.0 -fw_cfg name=opt/hadeed/storage-rw,string=1";; \
	nvme) disk="-drive file=$$img,format=raw,if=none,id=d0 -device nvme,drive=d0,serial=d0 -fw_cfg name=opt/hadeed/storage-rw,string=1";; \
	virtio) disk="-drive file=$$img,format=raw,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on -fw_cfg name=opt/hadeed/storage-rw,string=1";; \
	esac; \
	for step in write verify; do \
	log=$$b/fat32-persist-$$dev-$$step.log; : > $$log; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine pc,accel=tcg -m 256M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk,snapshot=on $$disk -boot c \
	    -fw_cfg name=opt/hadeed/fat32-$$step,string=1 -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "fat32-persist-boot: $$dev $$step: QEMU did not exit by itself" >&2; tail -5 $$log >&2; exit 1; }; \
	grep -E '^(FAT32_PERSIST|DESKTOP_(MKDIR|WRITE|APPEND|RM|SYNC|FAIL))' $$log | sed "s/^/$$dev $$step: /"; \
	grep -q "^FAT32_PERSIST_$$step=PASS$$" $$log && grep -qxF "FAT32_PERSIST $$want" $$log || \
	    { echo "fat32-persist-boot: $$dev $$step failed" >&2; exit 1; }; \
	$(FSCK_FAT) -n $$img; \
	rm -f $$b/fat32-persist.got; mcopy -n -i $$img ::/TESTDIR/PERSIST.TXT $$b/fat32-persist.got; \
	cmp $$b/fat32-persist.got $$b/fat32-persist.want; \
	test "$$(mtype -i $$img ::/TESTDIR/SHELL.TXT)" = "$$(printf 'hello\nworld')"; \
	if mdir -b -i $$img ::/ | grep -q TMP.TXT; then echo "TMP.TXT is still there" >&2; exit 1; fi; \
	echo "host after $$dev $$step: fsck.fat clean, PERSIST.TXT matches, TMP.TXT absent"; \
	done; echo "fat32-persist-boot: $$dev passed"; done; \
	test "$$golden" = "$$(sha256sum < $$b/fat32-d.img)"

check: $(IMAGE) text-test ui-test codecs-test llm-test q4-bridge-test g4-engine-test ai-guard-test rtc-test shell-test rtl8168-test memory-test klog-test pci-test hda-graph-test acpi-power-test acpi-madt-test power-boot smp-boot q4-bridge-boot quiet-boot check-storage partition-boot audio-boot virtio-audio-boot wm-test win32-input-test app-test net-stack-test ring3-boot fat32-test fat32-write-test $(BUILD)/desktop-check $(BUILD)/generate-tokens
	$(BUILD)/generate-icons --test desktop/icons.txt
	$(BUILD)/generate-tokens --test desktop/identity/tokens/c11.tokens.json
	$(MAKE) -C compat test
	QEMU="$(QEMU)" $(BUILD)/desktop-check $(IMAGE) --slave $(BUILD)/fat32-d.img

# The desktop in a window, with a network card on QEMU's user network (the host
# is 10.0.2.2) and a D: that keeps what is written to it. D: starts as a copy of
# the test volume, made only when RUN_DISK is not there; delete that file to
# start afresh. No sound, SATA, NVMe or USB device is attached: name them in
# RUN_FLAGS, as in RUN_FLAGS="-device qemu-xhci -device usb-kbd".
RUN_DISK ?= build/run-d.img
RUN_FLAGS ?=
RUN_MACHINE := -machine pc,accel=tcg -m 512M -vga std -boot c \
    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk,snapshot=on \
    -device qemu-xhci -device usb-tablet \
    -display gtk -serial none -monitor none -debugcon stdio \
    -global isa-debugcon.iobase=0xe9
$(RUN_DISK): | $(BUILD)/fat32-d.img
	cp $(BUILD)/fat32-d.img $@

run: $(IMAGE) $(RUN_DISK)
	$(QEMU) $(RUN_MACHINE) -nic user,model=e1000 \
	    -drive file=$(RUN_DISK),format=raw,if=ide,index=1,media=disk \
	    -fw_cfg name=opt/hadeed/storage-rw,string=1 $(RUN_FLAGS)

# Same desktop with real host duplex audio (speaker + microphone).
# Pick backend with AUDIO=pipewire|pa|alsa (auto-detected if unset), and
# device with AUDIO_DEV=hda|virtio (default: hda-duplex).
AUDIO ?= auto
AUDIO_DEV ?= hda
run-audio: $(IMAGE) $(RUN_DISK)
	@set -eu; backend="$(AUDIO)"; \
	if [ "$$backend" = "auto" ]; then \
	    if [ -n "$${PIPEWIRE_REMOTE:-}" ] || [ -S "$${XDG_RUNTIME_DIR:-/run/user/$$(id -u)}/pipewire-0" ]; then backend=pipewire; \
	    elif [ -S "$${XDG_RUNTIME_DIR:-/run/user/$$(id -u)}/pulse/native" ]; then backend=pa; \
	    else backend=alsa; fi; \
	fi; \
	case "$(AUDIO_DEV)" in \
	    virtio) adev="-device virtio-sound-pci,audiodev=snd0" ;; \
	    hda)    adev="-device intel-hda -device hda-duplex,audiodev=snd0" ;; \
	    *) echo "run-audio: AUDIO_DEV must be hda or virtio" >&2; exit 2 ;; \
	esac; \
	echo "run-audio: dev=$(AUDIO_DEV) backend=$$backend"; \
	exec $(QEMU) $(RUN_MACHINE) -nic user,model=e1000 \
	    -drive file=$(RUN_DISK),format=raw,if=ide,index=1,media=disk \
	    -fw_cfg name=opt/hadeed/storage-rw,string=1 \
	    $$adev -audiodev $$backend,id=snd0 $(RUN_FLAGS)

# The boot disk alone: no D:, no network, nothing kept.
run-minimal: $(IMAGE)
	$(QEMU) $(RUN_MACHINE) -nic none -no-reboot $(RUN_FLAGS)

-include $(OBJECTS:.o=.d)

.PHONY: all check run run-audio run-minimal rtc-test app-test test-probes win32-input-test


$(BUILD)/desktop/third_party_wiring.o: CFLAGS += -Wno-pedantic -Wno-unused-parameter -Wno-unused-variable -Wno-missing-field-initializers -Wno-sign-compare -Wno-unused-function -Wno-implicit-function-declaration -Wno-int-conversion -msse2

$(BUILD)/desktop/plutovg_stubs.o: CFLAGS += -msse2 -Wno-unused-parameter

# Remove only generated desktop build artifacts.
clean:
	rm -rf -- build/desktop

.PHONY: clean

.PHONY: check-storage
check-storage: $(IMAGE) $(BUILD)/fat32-d.img
	cp build/desktop/fat32-d.img /tmp/hadeed-ahci-d.img
	cp build/desktop/fat32-d.img /tmp/hadeed-nvme-d.img
	timeout -k 2 12 qemu-system-x86_64 -machine pc,accel=tcg -m 256M -vga std -nic none -snapshot -fw_cfg name=opt/hadeed/self-test,string=1 -drive file=build/desktop/hadeed-desktop.img,format=raw,if=ide,index=0,media=disk -drive file=/tmp/hadeed-ahci-d.img,format=raw,if=none,id=ahcidisk -device ich9-ahci,id=ahci -device ide-hd,drive=ahcidisk,bus=ahci.0 -drive file=/tmp/hadeed-nvme-d.img,format=raw,if=none,id=nvmedisk -device nvme,drive=nvmedisk,serial=nvme0 -boot c -display none -serial none -monitor none -debugcon stdio -global isa-debugcon.iobase=0xe9 -no-reboot </dev/null > /tmp/hadeed-storage.log 2>&1; \
	grep -E 'AHCI_TEST|NVME_TEST|READY' /tmp/hadeed-storage.log; \
	grep -q 'AHCI_TEST=PASS' /tmp/hadeed-storage.log && grep -q 'NVME_TEST=PASS' /tmp/hadeed-storage.log && grep -q 'HADEED_DESKTOP_READY' /tmp/hadeed-storage.log && grep -q '^BLKDEV_FAT32 ahci0=PASS' /tmp/hadeed-storage.log && grep -q '^BLKDEV_FAT32 nvme0=PASS' /tmp/hadeed-storage.log && grep -q '^DISK_FALLBACK ahci0$$' /tmp/hadeed-storage.log && echo STORAGE_CHECK=PASS

# A SATA disk with an MBR and two FAT32 partitions: both get a letter.
.PHONY: partition-boot
partition-boot: $(IMAGE) $(BUILD)/fat32-d.img
	python3 tests/two_partitions.py $(BUILD)/fat32-d.img $(BUILD)/partition.img
	@set -eu; log=$(BUILD)/partition-boot.log; \
	$(QEMU) -machine pc,accel=tcg -m 256M -vga std -nic none -snapshot \
	    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk \
	    -drive file=$(BUILD)/partition.img,format=raw,if=none,id=d \
	    -device ich9-ahci,id=ahci -device ide-hd,drive=d,bus=ahci.0 \
	    -boot c -display none -serial none -monitor none -debugcon file:$$log \
	    -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	sleep 1; n=0; while [ $$n -lt 60 ] && kill -0 $$qpid 2>/dev/null && ! grep -Eaq 'DESKTOP_READY|DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -a '^DISK_' $$log; \
	grep -aq '^DISK_D ahci0 lba ' $$log && grep -aq '^DISK_C ahci0 lba ' $$log || \
	    { echo "partition-boot: a partition got no letter; log $$log" >&2; exit 1; }; \
	echo "partition-boot: passed"

# Runs tests/win32_probes/del.c from a scratch copy of the D: image, so
# DeleteFileA, FlushFileBuffers and CREATE_NEW reach the real FAT32 volume,
# then checks the image on the host.
.PHONY: win32-file-boot
win32-file-boot: $(IMAGE) $(BUILD)/fat32-d.img
	$(MAKE) -C ../tests/win32_probes ../../build/win32_probes/del.exe ../../build/win32_probes/ctl.exe
	@set -eu; b=$(abspath $(BUILD)); img=$$b/win32-file.img; log=$$b/win32-file-boot.log; \
	cp $$b/fat32-d.img $$img; : > $$log; \
	mcopy -i $$img ../build/win32_probes/del.exe ::/DEL.EXE; mcopy -i $$img ../build/win32_probes/ctl.exe ::/CTL.EXE; \
	mcopy -i $$img $$b/hello.txt ::/VICTIM.TXT; mcopy -i $$img $$b/multi.bin ::/GONE.BIN; \
	timeout -k 2 $(BOOT_TEST_TIMEOUT) $(QEMU) -machine pc,accel=tcg -m 512M -vga std -nic none \
	    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk,snapshot=on \
	    -drive file=$$img,format=raw,if=ide,index=1,media=disk -boot c \
	    -fw_cfg name=opt/hadeed/win32-file-test,string=1 -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot || \
	    { echo "win32-file-boot: QEMU did not exit by itself" >&2; tail -5 $$log >&2; exit 1; }; \
	grep -aE '^(DEL |CTL_|DESKTOP_WIN32_(EXIT|TRAP)|DESKTOP_FAIL)' $$log | tail -40; \
	grep -aq '^DEL_PROBE=PASS' $$log || { echo "win32-file-boot: probe failed; log $$log" >&2; exit 1; }; \
	grep -aq '^CTL_PROBE=PASS' $$log || { echo "win32-file-boot: window probe failed; log $$log" >&2; exit 1; }; \
	$(FSCK_FAT) -n $$img; \
	if mdir -b -i $$img ::/ | grep -q GONE.BIN; then echo "GONE.BIN is still there" >&2; exit 1; fi; \
	mdir -b -i $$img ::/ | grep -q VICTIM.TXT; test "$$(mtype -i $$img ::/VICTIM.TXT | wc -c)" -eq 0; \
	mtype -i $$img ::/HELLO.TXT | cmp - $$b/hello.txt; \
	mcopy -n -o -i $$img ::/WROTE.TXT $$b/win32-wrote.out; printf 'one two\n' | cmp - $$b/win32-wrote.out; \
	mcopy -n -o -i $$img ::/SUB/DEEP.TXT $$b/win32-deep.out; \
	head -c 5000 /dev/zero | tr '\0' w | cmp - $$b/win32-deep.out; \
	mcopy -n -o -i $$img ::/CRT.TXT $$b/win32-crt.out; { head -c 3000 /dev/zero | tr '\0' c; echo; } | cmp - $$b/win32-crt.out; \
	mcopy -n -o -i $$img ::/LEFT.TXT $$b/win32-left.out; echo 'at exit' | cmp - $$b/win32-left.out; \
	echo "win32-file-boot: passed, host sees GONE.BIN deleted, VICTIM.TXT new and empty, writes intact"

# Boots with PS/2 off and a USB keyboard and mouse on xHCI, sends input over
# QMP on the emulator's stdio, and requires a HID report from each device.
$(BUILD)/check-usb: tests/check_usb.c $(BUILD)/qmp-json.o
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -I../third_party/yyjson $^ -o $@

.PHONY: check-usb
check-usb: hid-mouse-test $(IMAGE) $(BUILD)/fat32-d.img $(BUILD)/check-usb
	QEMU="$(QEMU)" $(BUILD)/check-usb $(IMAGE) $(BUILD)/fat32-d.img

# Boots the desktop image headless and requires every exclusive harness
# check to print [HARNESS PASS] on the 0xe9 debug console.
HARNESS_EXPECTED := 38
HARNESS_TIMEOUT := 120
.PHONY: harness-boot
# The Win32 probe programs the desktop runs from D:\, checked on the host
# runner first (see tests/win32_probes in the repository root).
test-probes:
	$(MAKE) -C ../tests/win32_probes test

harness-boot: $(IMAGE)
	@set -eu; log=$(BUILD)/harness-boot.log; rm -f $$log; : > $$log; \
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -nic none -snapshot \
	    -fw_cfg name=opt/hadeed/self-test,string=1 \
	    -drive file=$(IMAGE),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(HARNESS_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq 'HADEED EXCLUSIVE HARNESS (OK|FAILED)|DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -E '^\[HARNESS (PASS|FAIL)\]|^HADEED EXCLUSIVE HARNESS|^DESKTOP_FAIL' $$log || true; \
	pass=$$(grep -c '^\[HARNESS PASS\]' $$log || true); \
	fail=$$(grep -c '^\[HARNESS FAIL\]' $$log || true); \
	if [ "$$pass" -ne $(HARNESS_EXPECTED) ] || [ "$$fail" -ne 0 ] || \
	    ! grep -q '^HADEED EXCLUSIVE HARNESS OK$$' $$log; then \
	    echo "harness-boot: $$pass/$(HARNESS_EXPECTED) passed, $$fail failed" >&2; exit 1; fi; \
	echo "harness-boot: $$pass/$(HARNESS_EXPECTED) passed"

# Boots without the self-test flag, as a user does: once with no second disk,
# once with an ordinary FAT32 disk that has none of the test files and once
# with a disk that is not FAT32. Each must reach the desktop, and no self-test
# may have run.
QUIET_BOOT_DISKS := none plain blank
.PHONY: quiet-boot
quiet-boot: $(IMAGE) $(BUILD)/fat32-d.img
	@set -eu; b=$(abspath $(BUILD)); \
	dd if=/dev/zero of=$$b/quiet-blank.img bs=512 count=69632 status=none; \
	dd if=/dev/zero of=$$b/quiet-plain.img bs=512 count=69632 status=none; \
	$(MKFS_FAT) -F 32 -s 1 $$b/quiet-plain.img >/dev/null; \
	mcopy -i $$b/quiet-plain.img $$b/note.txt ::/MINE.TXT; \
	for kind in $(QUIET_BOOT_DISKS); do \
	log=$$b/quiet-boot-$$kind.log; : > $$log; disk=; \
	test $$kind = none || disk="-drive file=$$b/quiet-$$kind.img,format=raw,if=ide,index=1,media=disk"; \
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -nic none -snapshot \
	    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk $$disk -boot c \
	    -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(BOOT_TEST_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq '^DESKTOP_CLOCK|^DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -q '^HADEED_DESKTOP_READY' $$log || \
	    { echo "quiet-boot: $$kind did not reach the desktop" >&2; tail -n 5 $$log >&2; exit 1; }; \
	if grep -E 'HARNESS|_TEST=|_READBACK=|scrub_path' $$log; then \
	    echo "quiet-boot: $$kind ran a self-test" >&2; exit 1; fi; \
	want='^DISK_D none'; test $$kind != plain || want='^DISK_D ide slave$$'; \
	grep -q "$$want" $$log || { echo "quiet-boot: $$kind reports the wrong D:" >&2; exit 1; }; \
	echo "quiet-boot: $$kind reached the desktop in $$(sed '/^HADEED_DESKTOP_READY/q' $$log | wc -l) log lines"; done

# Boots with each emulated network card on a QEMU user network that has
# restrict=on (no route to the host or beyond) and asks the kernel, through
# fw_cfg, to resolve and ping the virtual gateway.
BOOT_TEST_TIMEOUT := 120
NET_BOOT_NICS := e1000 virtio-net-pci
.PHONY: net-boot
net-boot: $(IMAGE)
	@set -eu; for nic in $(NET_BOOT_NICS); do \
	log=$(BUILD)/net-boot-$$nic.log; : > $$log; \
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -snapshot \
	    -netdev user,id=n0,restrict=on -device $$nic,netdev=n0 \
	    -fw_cfg name=opt/hadeed/net-test,string=1 \
	    -drive file=$(IMAGE),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(BOOT_TEST_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq 'NET_SELF_TEST=|DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -E '^(NET_|DESKTOP_FAIL)' $$log || true; \
	grep -q '^NET_SELF_TEST=PASS$$' $$log || { echo "net-boot: $$nic failed" >&2; exit 1; }; \
	echo "net-boot: $$nic passed"; done

# Boots once on QEMU's default CPU and once on -cpu max (NX, SMEP and SMAP),
# runs the ring 3 test programs, and checks that every one ended as expected
# and that the desktop then reached its ready state.
RING3_CPUS := qemu64 max
.PHONY: ring3-boot
ring3-boot: $(IMAGE)
	@set -eu; for cpu in $(RING3_CPUS); do \
	log=$(abspath $(BUILD))/ring3-$$cpu.log; : > $$log; \
	$(QEMU) -machine pc,accel=tcg -cpu $$cpu -m 64M -vga std -snapshot -nic none \
	    -fw_cfg name=opt/hadeed/ring3-test,string=1 \
	    -drive file=$(IMAGE),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(BOOT_TEST_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq 'HADEED_DESKTOP_READY|^DESKTOP_FAIL|^EXC$$' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -E '^(RING3|DESKTOP_FAIL|EXC$$)' $$log || true; \
	grep -q '^RING3_TEST=PASS$$' $$log && grep -q 'HADEED_DESKTOP_READY' $$log || \
	    { echo "ring3-boot: $$cpu failed; log $$log" >&2; exit 1; }; \
	echo "ring3-boot: $$cpu passed"; done

# Host test of DHCP, DNS, TCP and HTTP over two simulated interfaces.
$(BUILD)/net-stack-test: tests/net_stack_test.c kernel/net_stack.c kernel/net_stack.h \
                         kernel/dhcp.c kernel/dhcp.h kernel/tcp.c kernel/tcp.h kernel/dns.c \
                         kernel/dns.h kernel/http.c kernel/http.h kernel/native_object.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(APP_TEST_CFLAGS) -Ikernel \
	    tests/net_stack_test.c kernel/net_stack.c kernel/dhcp.c kernel/tcp.c kernel/dns.c \
	    kernel/http.c kernel/native_object.c -o $@

.PHONY: net-stack-test
net-stack-test: $(BUILD)/net-stack-test
	$(BUILD)/net-stack-test

# Boots with each card on a restrict=on user network. QEMU's own DHCP server
# leases the address; guestfwd hands TCP connections to the test address on
# ports 53 and 80 to net-responder on the host (stdin and stdout, no socket),
# so the kernel resolves a name over TCP and fetches a page without any route
# off the machine. The DHCP server's DNS forwarder is never queried.
NET_STACK_FORWARDER := 10.0.2.100
$(BUILD)/net-responder: tests/net_responder.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE $< -o $@

.PHONY: net-stack-boot
net-stack-boot: $(IMAGE) $(BUILD)/net-responder
	@set -eu; for nic in $(NET_BOOT_NICS); do \
	log=$(abspath $(BUILD))/net-stack-$$nic.log; rlog=$(abspath $(BUILD))/net-stack-$$nic.requests; \
	: > $$log; : > $$rlog; resp=$(abspath $(BUILD))/net-responder; \
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -snapshot \
	    -netdev "user,id=n0,restrict=on,guestfwd=tcp:$(NET_STACK_FORWARDER):53-cmd:$$resp dns $$rlog,guestfwd=tcp:$(NET_STACK_FORWARDER):80-cmd:$$resp http $$rlog" \
	    -device $$nic,netdev=n0 -fw_cfg name=opt/hadeed/net-stack-test,string=1 \
	    -drive file=$(IMAGE),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(BOOT_TEST_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq 'NET_STACK_TEST=|DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -E '^(NET_|DESKTOP_FAIL)' $$log || true; cat $$rlog; \
	grep -q '^NET_STACK_TEST=PASS$$' $$log || { echo "net-stack-boot: $$nic failed" >&2; exit 1; }; \
	grep -qx 'DNS hadeed.lan' $$rlog && grep -qx 'HTTP GET /hello.txt HTTP/1.0 host=hadeed.lan' $$rlog || \
	    { echo "net-stack-boot: $$nic: responder did not see the requests" >&2; exit 1; }; \
	echo "net-stack-boot: $$nic passed"; done

# Boots with an HDA controller and codec whose output QEMU records to a WAV
# file, asks the kernel through fw_cfg for a test tone, then checks the file.
$(BUILD)/check-audio-wav: tests/check_audio_wav.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

.PHONY: audio-boot
audio-boot: $(IMAGE) $(BUILD)/check-audio-wav
	@set -eu; log=$(BUILD)/audio-boot.log; wav=$(BUILD)/audio-boot.wav; : > $$log; rm -f $$wav; \
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -nic none -snapshot \
	    -device intel-hda -device hda-output,audiodev=snd0 -audiodev wav,id=snd0,path=$$wav \
	    -fw_cfg name=opt/hadeed/audio-tone,string=1 \
	    -drive file=$(IMAGE),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(BOOT_TEST_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq 'AUDIO_SELF_TEST=|DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -E '^(AUDIO_|DESKTOP_FAIL)' $$log || true; \
	grep -q '^AUDIO_SELF_TEST=PASS$$' $$log || { echo "audio-boot: self test failed" >&2; exit 1; }; \
	$(BUILD)/check-audio-wav $$wav 441 4000

# Same tone gate as audio-boot, through virtio-sound instead of HDA.
.PHONY: virtio-audio-boot
virtio-audio-boot: $(IMAGE) $(BUILD)/check-audio-wav
	@set -eu; log=$(BUILD)/virtio-audio-boot.log; wav=$(BUILD)/virtio-audio-boot.wav; \
	: > $$log; rm -f $$wav; \
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -nic none -snapshot \
	    -device virtio-sound-pci,audiodev=snd0 -audiodev wav,id=snd0,path=$$wav \
	    -fw_cfg name=opt/hadeed/audio-tone,string=1 \
	    -drive file=$(IMAGE),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(BOOT_TEST_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -Eq 'AUDIO_SELF_TEST=|DESKTOP_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -E '^(AUDIO_|DESKTOP_FAIL)' $$log || true; \
	grep -q '^AUDIO_VIRTIO ' $$log || { echo "virtio-audio-boot: virtio backend not active" >&2; exit 1; }; \
	grep -q '^AUDIO_SELF_TEST=PASS$$' $$log || { echo "virtio-audio-boot: self test failed" >&2; exit 1; }; \
	$(BUILD)/check-audio-wav $$wav 441 4000
