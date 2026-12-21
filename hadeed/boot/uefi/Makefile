# Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
#
# BOOTX64.EFI: the desktop kernel with a UEFI loader. Run from hadeed/:
#   make -f boot/uefi/Makefile          build build/uefi/BOOTX64.EFI
#   make -f boot/uefi/Makefile uefi-boot  boot it under OVMF from a GPT disk
#
# uefi-boot builds a GPT disk with one FAT32 EFI System partition holding
# EFI/BOOT/BOOTX64.EFI and HELLO.TXT, boots it with no network, and passes
# when the desktop starts and mounts that partition as D:.

BUILD     := build/uefi
KERNEL    := build/desktop/kernel.bin
EFI       := $(BUILD)/BOOTX64.EFI
DISK      := $(BUILD)/uefi-disk.img
CLANG     ?= clang
LLD_LINK  ?= lld-link
QEMU      ?= qemu-system-x86_64
OVMF_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd
MKFS_FAT  := $(shell command -v mkfs.fat 2>/dev/null || echo /usr/sbin/mkfs.fat)
SGDISK    := $(shell command -v sgdisk 2>/dev/null || echo /usr/sbin/sgdisk)
UEFI_BOOT_TIMEOUT ?= 90

EFI_CFLAGS := -target x86_64-unknown-windows -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
              -ffreestanding -fno-builtin -fno-stack-protector -fno-stack-check \
              -mno-stack-arg-probe -mno-red-zone -mgeneral-regs-only

# The partition starts at 1 MiB. FAT32 with 512-byte clusters needs at least
# 65525 clusters, so 64 MiB leaves room; 34 sectors at the end hold the
# backup GPT.
PART_FIRST   := 2048
PART_SECTORS := 131072
DISK_SECTORS := 135168

.PHONY: all uefi-boot FORCE
all: $(EFI)

$(KERNEL): FORCE
	$(MAKE) -f desktop/Makefile $(KERNEL)

$(BUILD)/loader.obj: boot/uefi/loader.c boot/uefi/uefi.h kernel/boot_info.h
	mkdir -p $(BUILD)
	$(CLANG) $(EFI_CFLAGS) -c boot/uefi/loader.c -o $@

$(BUILD)/handoff.obj: boot/uefi/handoff.S $(KERNEL)
	mkdir -p $(BUILD)
	$(CLANG) -target x86_64-unknown-windows -DKERNEL_BIN='"$(KERNEL)"' -c boot/uefi/handoff.S -o $@

$(EFI): $(BUILD)/loader.obj $(BUILD)/handoff.obj
	$(LLD_LINK) /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib \
	    /out:$@ $(BUILD)/loader.obj $(BUILD)/handoff.obj

$(DISK): $(EFI) boot/uefi/Makefile
	rm -f $@ $(BUILD)/esp.img
	printf 'HADEED FAT32 OK\n' > $(BUILD)/hello.txt
	$(MKFS_FAT) -F 32 -s 1 -n HADEED -C $(BUILD)/esp.img $$(( $(PART_SECTORS) / 2 )) >/dev/null
	mmd -i $(BUILD)/esp.img ::/EFI ::/EFI/BOOT
	mcopy -i $(BUILD)/esp.img $(EFI) ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $(BUILD)/esp.img $(BUILD)/hello.txt ::/HELLO.TXT
	truncate -s $$(( $(DISK_SECTORS) * 512 )) $@
	$(SGDISK) -n 1:$(PART_FIRST):+$(PART_SECTORS) -t 1:ef00 -c 1:HADEED $@ >/dev/null
	$(SGDISK) -p $@ | grep -q "^ *1 *$(PART_FIRST) " || { echo "uefi-disk: no partition 1" >&2; exit 1; }
	dd if=$(BUILD)/esp.img of=$@ bs=512 seek=$(PART_FIRST) conv=notrunc status=none
	rm -f $(BUILD)/esp.img

uefi-boot: $(DISK)
	@set -eu; log=$(abspath $(BUILD))/uefi-boot.log; : > $$log; \
	cp $(OVMF_VARS) $(BUILD)/vars.fd; \
	$(QEMU) -machine q35,accel=tcg -m 512M -nic none -snapshot \
	    -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
	    -drive if=pflash,format=raw,file=$(BUILD)/vars.fd \
	    -drive file=$(DISK),format=raw -display none -serial none -monitor none \
	    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
	n=0; while [ $$n -lt $(UEFI_BOOT_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
	    ! grep -aEq 'HADEED_DESKTOP_READY|^DESKTOP_FAIL|^EXC$$|^HADEED_UEFI_FAIL' $$log; do sleep 1; n=$$((n + 1)); done; \
	kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
	grep -aE '^(HADEED_UEFI|HADEED_DESKTOP_READY|DISK_UEFI|DESKTOP_FAIL|EXC$$)' $$log || true; \
	grep -aq '^HADEED_UEFI_HANDOFF$$' $$log && grep -aq '^DISK_UEFI ahci0 partition ' $$log && \
	    grep -aq 'HADEED_DESKTOP_READY' $$log || { echo "uefi-boot: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-boot: passed"

FORCE:
