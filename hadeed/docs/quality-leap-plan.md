# Hadeed Quality Leap Plan

Baseline commit: `2ee7983` on `feat/win32-desktop-phase2`
Date: `2026-12-28`

## 1. Observed Target Hardware (Gigabyte H510M-H, Ubuntu 26.04)

Observed directly on host via `lspci -nn`, `lsusb`, `/proc/asound/card*/codec#*`, `free -m`, `lscpu`, `lsblk`, and `efibootmgr -v`:

- **CPU**: Intel Core i5-10400F @ 2.90 GHz, 6 cores / 12 threads (`8086:9b53` Comet Lake-S host bridge).
- **RAM**: `15852 MiB` visible to Ubuntu.
- **GPU**: NVIDIA GA106 GeForce RTX 3060 LHR (`10de:2504`, rev a1). UEFI GOP framebuffer only; no NVIDIA driver in scope.
- **Wired NIC**: Realtek RTL8111/8168 (`10ec:8168`, rev 16) at PCI `03:00.0`.
- **Wi-Fi**: Realtek 802.11ax USB adapter (`0bda:b851`, Bus 001 Dev 002). No PCI Wi-Fi adapter present. Linux uses `rtw89_8851bu` + `rtw89_8851b` (`Dual BSD/GPL`), which requires closed firmware `rtw89/rtw8851b_fw.bin` (`219 KiB` compressed on host).
- **Bluetooth**: None detected on PCI or USB (`0bda:b851` presents no separate BT USB device in `lsusb`).
- **Audio Controller (onboard)**: Intel 500-series HD Audio (`8086:f0c8`, rev 11) at PCI `00:1f.3`.
- **Audio Codec (onboard)**: Realtek ALC897 (`Vendor 0x10ec0897`, `Subsystem 0x1458a194`, `Rev 0x100500`, AFG `0x01`, rates `32k/44.1k/48k/88.2k/96k/192k`, 16/20/24-bit PCM).
  - Rear Line Out pin: `0x14` (`Pin Default 0x01014010`, EAPD, Detect).
  - Front HP Out pin: `0x1b` (`Pin Default 0x02214020`, EAPD, HP, Detect, Unsol).
  - Rear Mic pin: `0x18` (`Pin Default 0x01a19030`, VREF_80, Detect, Unsol).
  - Front Mic pin: `0x19` (`Pin Default 0x02a19040`, VREF_80, Detect, Unsol).
  - Rear Line In pin: `0x1a` (`Pin Default 0x0181303f`, Detect, Unsol).
- **Audio Controller (GPU HDMI/DP)**: NVIDIA GA106 HDA (`10de:228e`, rev a1) at PCI `01:00.1`, codec `0x10de009f`.
- **USB Controller**: Intel Tiger Lake-H xHCI (`8086:43ed`, rev 11) at PCI `00:14.0`.
  - Mouse: `10c4:0005` (Silicon Labs USB Optical Mouse).
  - Keyboard: `2a7a:9597` (CASUE USB KB).
  - USB Flash: `0781:5567` (SanDisk Cruzer Blade, `14.3 GiB` vfat `sdb1`).
- **Storage**:
  - NVMe: Lexar NM620 (`1d97:1d97`, rev 01, `238.5 GiB` `nvme0n1`): `p1` 200M ESP (`/boot/efi`), `p2` 124.8G ext4 (`/workspace`), `p5` 239M vfat, `p6` 18.6G vfat (`HADEED`), `p7` 94.6G ext4 (`/`).
  - SATA AHCI: Intel 500-series (`8086:43d2`, rev 11) with WDC WD10EZEX (`931.5 GiB` NTFS `sda1`).
- **Existing UEFI Boot Entries**: `Boot0002* Ubuntu`, `Boot0000* Hadeed` (`\EFI\hadeed\BOOTX64.EFI`, last written 2026-12-22 at `08d8309`), `Boot0001/0003* UEFI: SanDisk, Partition 1`.

## 2. Phase Order and Rationale

1. **Phase 0: Physical Baseline (`physical-baseline`)**
   - Build UEFI `BOOTX64.EFI` and `native.iso` at HEAD (`2ee7983`), verify in OVMF QEMU first, then boot on the H510M-H (with owner approval before touching any USB or ESP file).
   - Why first: establishes a real hardware receipt post-`103c728` and reveals actual HDA/RTL8168/NVMe/xHCI behavior on silicon before refactoring memory or interrupts.
2. **Phase 1: Memory Size (`memory-size`)**
   - Remove the `65536`-page (`256 MiB`) cap in `kernel/memory.h` and `kernel/memory.c`. Size `page_usable_bitmap` and buddy metadata dynamically from the UEFI/E820 map and expand page-table pools to map up to 64 GiB.
   - Why second: SMP stacks, audio DMA buffers, TLS 1.3 contexts, ext4 caches, and Niyah GGUF models need >256 MiB RAM.
3. **Phase 2: Interrupts and Cores (`interrupts-and-cores`)**
   - Parse ACPI MADT (including ISOs), route IRQs through IOAPIC, add MSI/MSI-X (`kernel/pci.c` + xHCI/HDA/NVMe/NIC), bring up APs via INIT-SIPI-SIPI with per-CPU data and preemptive kernel task scheduler, and parallelize `desktop/llm.c` matmul across worker cores.
   - Why third: real hardware IRQ sharing on H510M-H is fragile on legacy PIC, and 12 threads cut `ai` latency.
4. **Phase 3: Sound (`sound`)**
   - Gate `audio-boot` and `virtio-audio-boot` in `make check`; fix the `virtio-sound` 58% underrun (<1% target); implement full HDA widget-graph traversal, rear/front pin selection (`0x14`/`0x1b` on ALC897) and unsolicited jack switching; add automated capture loopback frequency/level test; disable desktop mic button cleanly when no capture device exists.
   - Why fourth: depends on reliable IRQ/MSI delivery and dynamic memory.
5. **Phase 4: Network and Wi-Fi (`network-and-wifi`)**
   - Verify wired RTL8168 (`10ec:8168`) DHCP/DNS/HTTPS on H510M-H; add MIT/BSD-licensed TLS 1.3 and an offline-updatable CA bundle; get owner sign-off on Wi-Fi strategy before writing any Wi-Fi code.
   - Why fifth: wired RTL8168 already has a driver and gets the machine online with zero closed firmware; `0bda:b851` requires a firmware decision first.
6. **Phase 5: Files and Safety (`files-and-safety`)**
   - Read-only ext4 driver (open Ubuntu home files without writing), FAT32 dirty-flag handling + boot check, USB hub + USB mass storage, native journaled FS design.
   - Why sixth: safe dual-boot file access requires stable memory, interrupts, and NVMe/xHCI.
7. **Phase 6: Daily Driver (`daily-driver`)**
   - Update/maintain dual-boot UEFI entry with owner approval, GOP resolution picker, split `desktop/main.c` (~6100 lines) into app modules without behavior changes, persistent crash log on `D:`.

## 3. Key Risks

- **BIOS stage1 ceiling (`2 MiB` current `KERNEL_MAX_BYTES`, `8 MiB` safe / `16 MiB` hard ceiling)**: Adding TLS 1.3, ext4, and SMP must not break `desktop/Makefile` BIOS test targets; keep kernel size monitored or move large features behind clean modular footprints while making UEFI primary.
- **Physical boot debugging visibility**: H510M-H has no `0xe9` QEMU debugcon; physical boot logs must be captured to a file on `D:` (or on-screen log viewer) so every physical marker is provable without a serial cable.
- **Realtek ALC897 multi-hop graph & jack sense**: `0x14` (rear line-out) and `0x1b` (front HP) route through mixers (`0x0c`..`0x0f`, `0x22`, `0x23`) and require EAPD + amp unmute at every hop plus unsolicited response handling for jack switching.
- **USB Wi-Fi (`0bda:b851` RTL8851BU) firmware & complexity**: Requires closed firmware (`rtw8851b_fw.bin`), USB bulk/interrupt transfers, full 802.11 management, and WPA2-PSK/WPA3-SAE. Alternatives (USB tethering or wired RTL8168) avoid closed firmware and orders-of-magnitude driver scope.
- **Dual-boot safety**: Never modify `nvme0n1` partitions, `/boot/efi/EFI/UBUNTU`, or `nvme0n1p7` (`/`). Any write to `/boot/efi/EFI/hadeed/BOOTX64.EFI`, `sdb1`, or UEFI NVRAM requires explicit owner approval first.
- **License boundary**: Keep `hadeed/` strictly MIT/BSD/ISC. Never copy AGPL-3.0 code from `engine/` into `hadeed/`.

## 4. What Is Needed from the Owner

1. **Phase 0 physical boot choice**: Approve copying the freshly built `hadeed/build/uefi/BOOTX64.EFI` to either:
   - Option A: the existing UEFI entry `/boot/efi/EFI/hadeed/BOOTX64.EFI` (backing up the current 2026-12-22 binary first), OR
   - Option B: the SanDisk USB stick (`sdb1` / `Boot0001`).
2. **Phase 0 physical test execution**: Reboot into Hadeed from the firmware boot menu with an Ethernet cable plugged into RTL8168 (if available), test keyboard/mouse/audio/D: persistence across a restart, and share the boot log from `D:` (or photo of the boot/diagnostics screen).
3. **Phase 3 physical audio check**: Confirm audible 440 Hz tone on rear green jack (`0x14`) and front headphone jack (`0x1b`), and mic loopback recording.
4. **Phase 4 Wi-Fi decision (before any Wi-Fi code)**: Because the only Wi-Fi device is USB Realtek `0bda:b851` (needs closed `rtw8851b_fw.bin`), choose between:
   - (a) acquiring a chipset that runs without closed firmware,
   - (b) accepting the closed `rtw8851b_fw.bin` blob (high driver effort: USB bulk + rtw89 + 802.11 + WPA2),
   - (c) using wired RTL8168 or USB Ethernet/tethering.

## 5. Checkpoint (2026-12-28)

### Completed Commits on `feat/win32-desktop-phase2`
- `50153d5` `feat(desktop): wrap terminal lines by UTF-8 characters and draw missing glyphs`
- `4359590` `feat(kernel): add boot klog dump to HADEED partition and log HDA codec vid`
- `65ee0f7` `feat(kernel): size memory bitmaps dynamically, safely map BIOS ACPI, and enforce DMA32/64 limits`
- `c13802e` `docs(hadeed): add quality-leap plan and ignore unsloth cache`
- `91d582c` `feat(kernel): MADT, IOAPIC + LAPIC timer, x2APIC, AP bring-up with PIC fallback` (includes fixes #1-#7, #9, #10; `desktop/Makefile check` and `uefi-boot` green)

### Preserved Local EFI Artifacts (`hadeed/build/uefi/`)
- `BOOTX64.EFI.bak-2026-12-22`: `sha256 4c60ecd3a20e938f1d42b1015e0e7497a325410070a8cbea23e599cae431e3a9` (original installed 2026-12-22 EFI)
- `BOOTX64-phase0-klog.EFI`: `sha256 f68c776bb461f20364eb8ebc4ac0efbbcdbf28b7ae2383526a6ec79885352305` (Phase 0 baseline build with `klog` -> `D:\BOOTLOG.TXT` on `HADEED` p6)
- Current `BOOTX64.EFI`: rebuild with `make -C hadeed -f boot/uefi/Makefile` after `91d582c` before any Phase 1/2 physical boot.

### Current Status & Next Steps After Reboot
1. **Physical Hardware Baseline (Phase 0)**: Still `NOT_RUN` on H510M-H; ESP (`/boot/efi/EFI/hadeed/BOOTX64.EFI`) has not been modified yet. Install `BOOTX64-phase0-klog.EFI` first (backing up `/boot/efi/EFI/hadeed/BOOTX64.EFI`), record `D:\BOOTLOG.TXT` into `hadeed/tests/`, and update `hadeed/STATUS.md` section 3.
2. **Phase 2 Follow-ups & Part 2**:
   - Follow-ups from `91d582c` review: `#8` (give APs the same PAT setup as BSP before real work), `#11` (select owning IOAPIC by GSI range instead of assuming IOAPIC 0).
   - Remaining Phase 2 work: MSI/MSI-X (`pci.c` + xHCI/HDA/NVMe/NIC), per-CPU data, preemptive kernel worker scheduler, and parallelizing `desktop/llm.c` matmul across APs.
3. **Uncommitted Owner Work**: `retrieval/websearch/*` (25 files) remains staged in the git index untouched; do not include in Hadeed commits.
