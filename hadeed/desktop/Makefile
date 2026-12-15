CC      ?= gcc
AS      ?= as
LD      ?= ld
OBJCOPY ?= objcopy
QEMU    ?= qemu-system-x86_64

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

BUILD := build/desktop
IMAGE := $(BUILD)/hadeed-desktop.img
STAGE1_BYTES := 4096
KERNEL_LBA := 9
IMAGE_SECTORS := 2880

CFLAGS := -std=c11 -Os -Wall -Wextra -Wpedantic -Werror \
          -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
          -fno-pic -fno-pie -mno-red-zone -m64 -mgeneral-regs-only \
          -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables \
          -fno-unwind-tables -Ikernel -Idesktop -I$(BUILD) -MMD -MP $(EXTRA_CFLAGS)

C_SOURCES := kernel/idt.c kernel/pic.c kernel/pit.c kernel/memory.c \
             kernel/heap.c desktop/main.c desktop/input.c
ASM_SOURCES := kernel/entry.asm kernel/isr.asm
OBJECTS := $(addprefix $(BUILD)/,$(C_SOURCES:.c=.o) $(ASM_SOURCES:.asm=.o))

all: $(IMAGE)

$(BUILD)/%.o: %.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.asm
	mkdir -p $(dir $@)
	$(AS) --64 $< -o $@

include desktop/text/text.mk

TEXT_OBJS := $(BUILD)/desktop/text/text.o $(TEXT_GEN)/sheenbidi.o

$(BUILD)/desktop/main.o: CFLAGS += -Idesktop/text -I$(TEXT_GEN)
$(BUILD)/desktop/main.o: desktop/input.h desktop/theme.h desktop/third_party/olive.c \
                         desktop/text/text.h $(TEXT_GEN)/atlas.h $(BUILD)/icons.h

$(BUILD)/generate-icons: desktop/generate_icons.c
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $< -o $@

$(BUILD)/icons.h: desktop/icons.txt $(BUILD)/generate-icons
	$(BUILD)/generate-icons $< $@

$(BUILD)/desktop/input.o: desktop/input.h

$(BUILD)/kernel.elf: $(OBJECTS) $(TEXT_OBJS) desktop/linker.ld
	$(LD) -m elf_x86_64 -nostdlib --build-id=none -z noexecstack \
	    -T desktop/linker.ld -o $@ $(OBJECTS) $(TEXT_OBJS)
	@undefined=$$(nm -u $@); test -z "$$undefined" || \
	    { echo "undefined kernel symbols: $$undefined" >&2; exit 1; }

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@
	@test $$(wc -c < $@) -gt 0
	@test $$(wc -c < $@) -le 229376

$(BUILD)/stage1.o: desktop/stage1.asm desktop/vbe.inc $(BUILD)/kernel.bin
	@set -eu; bytes=$$(wc -c < $(BUILD)/kernel.bin); \
	sectors=$$(( (bytes + 511) / 512 )); \
	test $$sectors -gt 0; test $$sectors -le 448; \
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

$(BUILD)/desktop-check: desktop/check.cpp $(BUILD)/qmp-json.o
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -I../third_party/yyjson $^ -o $@

$(BUILD)/rtc-test: desktop/rtc_test.c desktop/rtc.h
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Idesktop $< -o $@

rtc-test: $(BUILD)/rtc-test
	$(BUILD)/rtc-test

check: $(IMAGE) text-test rtc-test $(BUILD)/desktop-check
	$(BUILD)/generate-icons --test desktop/icons.txt
	QEMU="$(QEMU)" $(BUILD)/desktop-check $(IMAGE)

run: $(IMAGE)
	$(QEMU) -machine pc,accel=tcg -m 64M -vga std -nic none -snapshot \
	    -drive file=$(IMAGE),format=raw,if=ide,index=0,media=disk -boot c \
	    -display gtk -serial none -monitor none -debugcon stdio \
	    -global isa-debugcon.iobase=0xe9 -no-reboot

-include $(OBJECTS:.o=.d)

.PHONY: all check run rtc-test
