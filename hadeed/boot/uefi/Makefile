# Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
#
# BOOTX64.EFI: the desktop kernel with a UEFI loader. Run from hadeed/:
#   make -f boot/uefi/Makefile          build build/uefi/BOOTX64.EFI
#   make -f boot/uefi/Makefile uefi-boot  boot it under OVMF from a GPT disk
#   make -f boot/uefi/Makefile uefi-test  boot the two failure-path test builds
#
# uefi-boot builds a GPT disk with a FAT32 EFI System partition holding
# EFI/BOOT/BOOTX64.EFI and a FAT32 data partition holding HELLO.TXT, boots it
# with no network, and passes when the desktop starts, skips the first
# partition and mounts the second as D:.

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

EFI_CFLAGS := -I$(BUILD) -target x86_64-unknown-windows -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
              -ffreestanding -fno-builtin -fno-stack-protector -fno-stack-check \
              -mno-stack-arg-probe -mno-red-zone -mgeneral-regs-only

# The partition starts at 1 MiB. FAT32 with 512-byte clusters needs at least
# 65525 clusters, so 64 MiB leaves room; 34 sectors at the end hold the
# backup GPT.
PART_FIRST   := 2048
PART_SECTORS := 131072
DATA_FIRST   := 133120
DISK_SECTORS := 266240

.PHONY: all uefi-boot uefi-test uefi-test-stale-key uefi-test-small-map uefi-test-diag uefi-test-bad-kernel uefi-test-mode-1280 FORCE
all: $(EFI)

$(KERNEL): FORCE
	$(MAKE) -f desktop/Makefile $(KERNEL)

# The size and hash of the kernel the loader carries. The file is rewritten
# only when they change, so an unchanged kernel does not rebuild the loader.
$(BUILD)/kernel_hash.h: $(KERNEL) boot/uefi/kernel_hash.py
	mkdir -p $(BUILD)
	python3 boot/uefi/kernel_hash.py $(KERNEL) > $@.tmp
	if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

$(BUILD)/loader.obj: boot/uefi/loader.c boot/uefi/uefi.h kernel/boot_info.h $(BUILD)/kernel_hash.h
	mkdir -p $(BUILD)
	$(CLANG) $(EFI_CFLAGS) -c boot/uefi/loader.c -o $@

$(BUILD)/handoff.obj: boot/uefi/handoff.S $(KERNEL)
	mkdir -p $(BUILD)
	$(CLANG) -target x86_64-unknown-windows -DKERNEL_BIN='"$(KERNEL)"' -c boot/uefi/handoff.S -o $@

$(EFI): $(BUILD)/loader.obj $(BUILD)/handoff.obj
	$(LLD_LINK) /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib \
	    /out:$@ $(BUILD)/loader.obj $(BUILD)/handoff.obj

# $(call esp_disk,efi,disk,esp,hello): a GPT disk whose FAT32 EFI System
# partition holds the EFI file as EFI/BOOT/BOOTX64.EFI and whose second, a
# FAT32 data partition, holds HELLO.TXT.
define esp_disk
rm -f $(2) $(3)
printf 'HADEED FAT32 OK\n' > $(4)
$(MKFS_FAT) -F 32 -s 1 -n HADEED -C $(3) $$(( $(PART_SECTORS) / 2 )) >/dev/null
mmd -i $(3) ::/EFI ::/EFI/BOOT
mcopy -i $(3) $(1) ::/EFI/BOOT/BOOTX64.EFI
truncate -s $$(( $(DISK_SECTORS) * 512 )) $(2)
$(SGDISK) -n 1:$(PART_FIRST):+$(PART_SECTORS) -t 1:ef00 -c 1:HADEED \
    -n 2:$(DATA_FIRST):+$(PART_SECTORS) -t 2:0700 -c 2:DATA $(2) >/dev/null
$(SGDISK) -p $(2) | grep -q "^ *1 *$(PART_FIRST) " || { echo "uefi-disk: no partition 1" >&2; exit 1; }
$(SGDISK) -p $(2) | grep -q "^ *2 *$(DATA_FIRST) " || { echo "uefi-disk: no partition 2" >&2; exit 1; }
dd if=$(3) of=$(2) bs=512 seek=$(PART_FIRST) conv=notrunc status=none
rm -f $(3)
$(MKFS_FAT) -F 32 -s 1 -n DATA -C $(3) $$(( $(PART_SECTORS) / 2 )) >/dev/null
mcopy -i $(3) $(4) ::/HELLO.TXT
dd if=$(3) of=$(2) bs=512 seek=$(DATA_FIRST) conv=notrunc status=none
rm -f $(3)
endef

$(DISK): $(EFI) boot/uefi/Makefile
	$(call esp_disk,$(EFI),$@,$(BUILD)/esp.img,$(BUILD)/hello.txt)

# The log shows the EFI System partition skipped, partition 2 as D:, and no
# later mount of a partition as C: or D:.
esp_skipped = grep -aqx 'DISK_UEFI skip ESP' $$log && grep -aqE '^DISK_UEFI ahci0 partition 2$$' $$log && \
    ! grep -aqE '^DISK_[CD] ' $$log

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
	grep -aE '^(HADEED_UEFI|HADEED_DESKTOP_READY|DISK_|DESKTOP_FAIL|EXC$$)' $$log || true; \
	grep -aq '^HADEED_UEFI_HANDOFF$$' $$log && $(esp_skipped) && \
	    grep -aq 'HADEED_DESKTOP_READY' $$log || { echo "uefi-boot: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-boot: passed"

# Test builds. Each variant has its own loader object, EFI file, disk, ESP
# image, OVMF variable store and debugcon log, so the files of all and
# uefi-boot are never rebuilt or overwritten by them.
#   stale-key: every ExitBootServices call gets a wrong map key, so the
#     loader must report the refusal and halt. The log proves the refusal
#     path; the red squares on screen are not checked.
#   small-map: the static memory-map buffer is 64 bytes, smaller than any
#     OVMF map, so the desktop starts only if the AllocatePool growth works.
#   diag: the boot menu is bypassed with a scripted "D" key and the
#     diagnostics screen runs without waiting for a key, so the log proves the
#     diagnostics code and that the boot still completes after it. A real
#     key press is not exercised by this test.
#   bad-kernel: the expected kernel hash is wrong, so the loader must refuse
#     to jump to the kernel and halt on its error screen.
#   mode-1280: a scripted menu choice of 1280x800, so the desktop must start
#     at that size and report it. A real key press is not exercised.
VARIANTS := stale-key small-map diag bad-kernel mode-1280
$(BUILD)/loader-mode-1280.obj: VARIANT_DEFS := -DHADEED_TEST_MODE_W=1280U -DHADEED_TEST_MODE_H=800U
$(BUILD)/loader-bad-kernel.obj: VARIANT_DEFS := -DHADEED_TEST_BAD_KERNEL
$(BUILD)/loader-diag.obj: VARIANT_DEFS := -DHADEED_TEST_DIAG
$(BUILD)/loader-stale-key.obj: VARIANT_DEFS := -DHADEED_TEST_STALE_KEY
$(BUILD)/loader-small-map.obj: VARIANT_DEFS := -DMAP_BYTES=64U

$(BUILD)/loader-%.obj: boot/uefi/loader.c boot/uefi/uefi.h kernel/boot_info.h boot/uefi/Makefile $(BUILD)/kernel_hash.h
	mkdir -p $(BUILD)
	$(CLANG) $(EFI_CFLAGS) $(VARIANT_DEFS) -c boot/uefi/loader.c -o $@

$(BUILD)/BOOTX64-%.EFI: $(BUILD)/loader-%.obj $(BUILD)/handoff.obj
	$(LLD_LINK) /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib \
	    /out:$@ $(BUILD)/loader-$*.obj $(BUILD)/handoff.obj

$(BUILD)/uefi-disk-%.img: $(BUILD)/BOOTX64-%.EFI boot/uefi/Makefile
	$(call esp_disk,$<,$@,$(BUILD)/esp-$*.img,$(BUILD)/hello-$*.txt)

.PRECIOUS: $(foreach v,$(VARIANTS),$(BUILD)/loader-$(v).obj $(BUILD)/BOOTX64-$(v).EFI $(BUILD)/uefi-disk-$(v).img)

# $(call ovmf_run,variant,stop-regex): boots the variant's disk with no
# network and a throwaway disk overlay, logging debugcon to uefi-variant.log,
# until the log matches stop-regex, QEMU exits, or UEFI_BOOT_TIMEOUT seconds
# pass; then stops QEMU and prints the log's result lines.
define ovmf_run
log=$(abspath $(BUILD))/uefi-$(1).log; : > $$log; \
cp $(OVMF_VARS) $(BUILD)/vars-$(1).fd; \
$(QEMU) -machine q35,accel=tcg -m 512M -nic none -snapshot \
    -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
    -drive if=pflash,format=raw,file=$(BUILD)/vars-$(1).fd \
    -drive file=$(BUILD)/uefi-disk-$(1).img,format=raw -display none -serial none -monitor none \
    -debugcon file:$$log -global isa-debugcon.iobase=0xe9 -no-reboot & qpid=$$!; \
n=0; while [ $$n -lt $(UEFI_BOOT_TIMEOUT) ] && kill -0 $$qpid 2>/dev/null && \
    ! grep -aEq '$(2)' $$log; do sleep 1; n=$$((n + 1)); done; \
kill $$qpid 2>/dev/null || true; wait $$qpid 2>/dev/null || true; \
grep -aE '^(HADEED_UEFI|HADEED_DESKTOP_READY|DISK_|DESKTOP_FAIL|EXC$$)' $$log || true
endef

uefi-test-stale-key: $(BUILD)/uefi-disk-stale-key.img
	@set -eu; $(call ovmf_run,stale-key,^HADEED_UEFI_FAIL ExitBootServices refused$$|^HADEED_UEFI_HANDOFF$$|HADEED_DESKTOP_READY); \
	grep -aqx 'HADEED_UEFI_FAIL ExitBootServices refused' $$log && \
	    ! grep -aq 'HADEED_UEFI_HANDOFF' $$log && ! grep -aq 'HADEED_DESKTOP_READY' $$log || \
	    { echo "uefi-test-stale-key: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-test-stale-key: passed"

uefi-test-small-map: $(BUILD)/uefi-disk-small-map.img
	@set -eu; $(call ovmf_run,small-map,HADEED_DESKTOP_READY|^DESKTOP_FAIL|^EXC$$|^HADEED_UEFI_FAIL); \
	grep -aqx 'HADEED_UEFI_HANDOFF' $$log && $(esp_skipped) && \
	    grep -aq 'HADEED_DESKTOP_READY' $$log && ! grep -aq '^HADEED_UEFI_FAIL' $$log && \
	    ! grep -aq '^DESKTOP_FAIL' $$log && ! grep -aqx 'EXC' $$log || \
	    { echo "uefi-test-small-map: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-test-small-map: passed"

uefi-test-diag: $(BUILD)/uefi-disk-diag.img
	@set -eu; $(call ovmf_run,diag,HADEED_DESKTOP_READY|^DESKTOP_FAIL|^EXC$$|^HADEED_UEFI_FAIL); \
	grep -aq '^HADEED_UEFI_DIAG memory descriptors 0x' $$log && \
	    ! grep -aq '^HADEED_UEFI_DIAG memory descriptors 0x0000000000000000$$' $$log && \
	    grep -aq '^HADEED_UEFI_DIAG gop modes 0x' $$log && \
	    grep -aq '^HADEED_UEFI_DIAG acpi ' $$log && \
	    grep -aq '^HADEED_UEFI_DIAG kernel bytes 0x' $$log && \
	    ! grep -aq '^HADEED_UEFI_DIAG kernel bytes 0x0000000000000000$$' $$log && \
	    grep -aqx 'HADEED_UEFI_HANDOFF' $$log && grep -aq 'HADEED_DESKTOP_READY' $$log && \
	    ! grep -aq '^HADEED_UEFI_FAIL' $$log && ! grep -aq '^DESKTOP_FAIL' $$log || \
	    { echo "uefi-test-diag: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-test-diag: passed"

uefi-test-bad-kernel: $(BUILD)/uefi-disk-bad-kernel.img
	@set -eu; $(call ovmf_run,bad-kernel,^HADEED_UEFI_FAIL kernel integrity|^HADEED_UEFI_HANDOFF$$|HADEED_DESKTOP_READY); \
	grep -aq '^HADEED_UEFI_FAIL kernel integrity check failed' $$log && \
	    ! grep -aq 'HADEED_UEFI_HANDOFF' $$log && ! grep -aq 'HADEED_DESKTOP_READY' $$log || \
	    { echo "uefi-test-bad-kernel: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-test-bad-kernel: passed"

uefi-test-mode-1280: $(BUILD)/uefi-disk-mode-1280.img
	@set -eu; $(call ovmf_run,mode-1280,HADEED_DESKTOP_READY|^DESKTOP_FAIL|^EXC$$|^HADEED_UEFI_FAIL); \
	grep -aq '^HADEED_UEFI_READY 1280x800;' $$log && \
	    grep -aqx 'HADEED_UEFI_HANDOFF' $$log && grep -aq '^HADEED_DESKTOP_READY 1280x800 ' $$log && \
	    ! grep -aq '^HADEED_UEFI_FAIL' $$log && ! grep -aq '^DESKTOP_FAIL' $$log && ! grep -aqx 'EXC' $$log || \
	    { echo "uefi-test-mode-1280: failed; log $$log" >&2; exit 1; }; \
	echo "uefi-test-mode-1280: passed"

# One after the other, even under make -j: all build the same kernel and
# each boots a QEMU.
uefi-test:
	$(MAKE) -f boot/uefi/Makefile uefi-test-stale-key
	$(MAKE) -f boot/uefi/Makefile uefi-test-small-map
	$(MAKE) -f boot/uefi/Makefile uefi-test-diag
	$(MAKE) -f boot/uefi/Makefile uefi-test-bad-kernel
	$(MAKE) -f boot/uefi/Makefile uefi-test-mode-1280

FORCE:
