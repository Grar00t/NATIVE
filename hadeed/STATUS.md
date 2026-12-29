# Hadeed Status

Synced to baseline commit `103c728` (and the Phase 2 Evidence Gate commit on top of it) on `feat/win32-desktop-phase2`.

Evidence is separated strictly across three domains:
1. **Desktop & Kernel QEMU/Host (`fixture` / `staging`)**
2. **Physical Hardware (`device` — Gigabyte H510M-H / UEFI)**
3. **Win32 Compatibility (`547` exported APIs; export count is not a percentage of Windows application compatibility)**

Passing QEMU/host checks does **not** promote any commit to physical-hardware pass.

---

## 1. Desktop & Kernel (QEMU / Host — `fixture` & `staging`)

| Area | Claim | Verification Check |
| --- | --- | --- |
| Desktop shell & compositor | Flat 24 px grid, 1 px window frames, z-order, active tab indicator, launcher, shortcuts, clock panel, power confirmation, and 5 re-baselined golden frames | `make -C hadeed -f desktop/Makefile check` (`HADEED_DESKTOP_CHECK=PASS`, `GOLDEN_FRAMES=PASS`) |
| RTL / LTR & viewports | Bidirectional Arabic (`ar-SA`) and English (`en`) hit-testing, layout mirroring, and `320px` narrow + `1280px` wide viewport clipping/hit-testing | `HIT_TESTS_RTL=PASS`, `HIT_TESTS_LTR=PASS`, `VIEWPORT_320_1280_RTL=PASS`, `VIEWPORT_320_1280_LTR=PASS`, `app-test` (`layout_sizes=5`) |
| GPU & display | VirtIO-GPU 2D (`1af4:1050`: controlq, 2D resource, scanout, transfer, flush) with VBE/GOP fallback, dynamic resolution (`wm_resize`/`res`), paired RB-swap fast blits, MIT `stb_truetype` Arabic/English rasterizer | `codecs-test`, `VIRTIO_GPU up 1280x800` / `DISPLAY_BACKEND=virtio-gpu` in QEMU |
| Storage & FAT32 | 320 MiB `fat32-d.img` (`-s 8`), `fat32_rmdir()`, `fat32_rename()`, streaming `fat32_read_file_at()`, AHCI/NVMe/MBR dual-partition (`C:`/`D:`) mounting, `fsck.fat -n` clean | `fat32-write-test` (`RMDIR_RENAME_STREAM=PASS`), `check-storage`, `partition-boot`, `quiet-boot` |
| Networking & TLS 1.2 | `e1000`, legacy `virtio-net-pci`, modern `virtio-net` (`1af4:1041`), `rtl8168` host model (ERI timeout), DHCP (`server_id`), ARP (`gateway == 0`), TCP, DNS, HTTP, and MIT BearSSL TLS 1.2 (`fetch`/`browse https://...` -> `D:\PAGE.HTM` + Viewer) | `net-stack-test`, `rtl8168-test`, `net-boot`, `net-stack-boot`, `DESKTOP_BROWSE status=200` over local TLS 1.2 server |
| Audio | Intel HDA (multi-codec `STATESTS`, 8-BDL `SD_LPIB` wraparound recovery) and `virtio-sound-pci` playback + capture start/stop queue drain | `audio-boot`, `virtio-audio-boot` (`AUDIO_SELF_TEST=PASS`, `AUDIO_WAV_CHECK=PASS`), `AUDIO_VIRTIO_RX start/stop` x2 |
| APIC, ACPI & Ring 3 | Mapped LAPIC/IOAPIC (`map_mmio_pages_4k`, PIC fallback intact), ACPI v2 extended checksum verification, `>1 GiB` ACPI mapping helper, `-m 64M` compatibility, Ring 3 on `qemu64` and `max` | `acpi-power-test`, `power-boot`, `ring3-boot`, `APIC_MAPPED` |

---

## 2. Win32 Compatibility Layer (`fixture` & `staging`)

- **Export surface**: `KERNEL32_EXTRA_TEST=PASS apis=162 exports=547`, `WIN32_DLLS_TEST=PASS checks=148 failed=0`, `USER32_TEST=PASS`, `COMPAT_PE_TEST=PASS`, `COMPAT_MODULES_TEST=PASS checks=100`, `WIN32_ELF_TEST=PASS exit=33`, `COMPAT_ELF_TEST=PASS exit=33`, `COMPAT_WAT_TEST=PASS`, `WIN32_WAT_TEST=PASS` (host + ASan/UBSan).
- **Important caveat**: `547` implemented Win32/CRT exports is an inventory of supported entrypoints, **not** a percentage of general Windows application compatibility.
- **Lifted limits & capabilities (verified in Hadeed QEMU)**:
  - Unified streaming file I/O across `kernel32` and `msvcrt` via `native_object` + `fat32_read_file_at` (64 KiB static file cap removed; verified with >1 MiB streaming file test `INTEG_FILE_1MB=PASS` and 228 KiB `DALW.EXE verify D:\BIG.DAL`).
  - FAT32-backed Win32 filesystem APIs: `FindFirstFileA/W`, `FindNextFileA/W`, `FindClose`, `CreateDirectoryA/W`, `RemoveDirectoryA/W`, `MoveFileA/W`, `CopyFileA/W`, `DeleteFileA/W`, `GetFullPathNameA/W` (`INTEG_FS_OPS=PASS`).
  - UTF-8 ↔ UTF-16 conversion in `ReadConsoleW`, `GetCommandLineW`, `GetModuleFileNameW`, and wide CRT (`_wfopen`, `_wopen`, `_wremove`, `_fdopen`, `_close`, `_fileno`, `_filelengthi64`, `fgetpos`, `fsetpos`, `memchr`).
  - On-disk `.dll` loading (`LoadLibraryA/W`, `DllMain`, `GetProcAddress`, `FreeLibrary` -> `INTEG.EXE + HELPER.DLL`, `INTEG_DISK_DLL=PASS`).
  - Cooperative kernel threads (`CreateThread`, `ExitThread`, `GetExitCodeThread`, `SwitchToThread`, `WaitForSingleObject`, `WaitForMultipleObjects` -> `INTEG_THREADS=PASS`).
  - Bridged media/network/graphics DLLs: `ws2_32.dll`, `winhttp.dll` (BearSSL TLS 1.2), `winmm.dll` (`waveOut*` + `PlaySoundA/W`), `msimg32.dll`, foundational `opengl32.dll` and `gdiplus.dll` (`INTEG_NET_GFX=PASS`).
  - Real `NATIVE` PE64 tool: `DALW.EXE` (`retrieval/lowlevel/dalw_cli.c`) verified inside Hadeed QEMU (`verify` on `SIDRA.DAL` & 228 KiB `BIG.DAL` + `search`, `DESKTOP_WIN32_EXIT 0`, `fsck.fat -n` clean).
- **Not supported**: 32-bit PE32 apps, `.NET`, preemptive multi-core Win32 scheduling, full DirectX/WDDM, full resource-script dialogs/menus, clipboard, and unimplemented Win32 APIs (which trap cleanly via unresolved-import diagnostics).

---

## 3. Physical Hardware (`device` — Gigabyte H510M-H / UEFI)

Last physically observed on **2026-12-22** at commit **`08d8309`** (Gigabyte H510M-H, Core i5-10400F, RTX 3060, UEFI `BOOTX64.EFI`):
- Kernel booted and desktop ran with keyboard/mouse, CMOS clock (UTC+03:00), FAT32 `D:` mount, RTL8168 driver probe (no cable), and HDA controller detection.

**NOT_RUN for `103c728` and later commits**:
- `physical_H510M_H_boot_post_103c728`
- `physical_RTL8168_network_traffic`
- `physical_HDA_audible_audio`
- `physical_FAT32_restart_persistence`
- `physical_Win32_PE64_execution`

---

## Evidence Artifacts

- Canonical 44-assertion matrix: [`hadeed/tests/assertions.json`](tests/assertions.json)
- Reversible negative control log: [`hadeed/tests/negative_controls.json`](tests/negative_controls.json)
- Post-commit verification receipt: [`hadeed/tests/references_receipt_templates.json`](tests/references_receipt_templates.json)
