# Status

State of the Hadeed desktop shell on 2026-12-30. Each line of the table names the check that
backs it; those checks run on the build host and in QEMU. What was seen on a physical machine
is listed apart, under it.

| Claim | Check |
| --- | --- |
| Gemma 4 31B G4Q1 (17.27 GB) streams all 60 layers inside Hadeed from a read-only `virtio-blk` disk (`512 MiB` guest RAM, `12/12` SMP, `AVX2`): `"عاصمة السعودية هي"` → `"الرياض."` (`tok0=68890` `63,922 ms`, `tok1=236761` `50,095 ms`), then powers off | `g4-full-boot` (`G4_FULL_BOOT ok=1 layers=60 tok0=68890 tok1=236761`, `POWER_OFF`, log `sha256=d2bc46418018795f0e1d22eee7214980d06c40c616d3fd79b7bc5a0b1d37ac64`) |
| Ring 3 isolates YMM state via `XSAVE64/XRSTOR64` when `CR4.OSXSAVE` and AVX `XCR0[2:0]` are active (`FXSAVE64` fallback otherwise); entry YMM zeroed and per-process pattern survives yields | `ring3-boot` (`qemu64`: `xsave=0`, `ymm-a`/`ymm-b` skip; `-cpu max`: `xsave=1`, `ymm-a`/`ymm-b` pass) |
| Multi-hop HDA codec graph (Realtek ALC897 `0x10ec0897`, EAPD before sense, jack debounce) and audio playback with `0` real underrun frames | `hda-graph-test`, `audio-boot`, `virtio-audio-boot` |
| Flat background with a 24 px grid | `FLAT_BACKGROUND_AND_GRID` |
| 1 px window frame, 3 px accent strip when active, nothing drawn outside the frame | `FLAT_WINDOW_FRAME_NO_SHADOW` |
| Inactive windows have a panel titlebar; the focused window is on top | `INACTIVE_TITLEBAR`, `WINDOW_Z_ORDER` |
| The active taskbar tab has a 2 px indicator | `ACTIVE_TAB_INDICATOR` |
| Closed windows leave only background pixels | `KEYBOARD_M_ESCAPE_AND_CLOSED_PIXELS`, `PS2_WINDOW_CLOSE_AND_CLOSED_PIXELS` |
| The launcher is opaque and closes on an outside click | `LAUNCHER_OPAQUE`, `LAUNCHER_OUTSIDE_CLICK` |
| Icons, launcher rows, tabs, and tray toggles act in both directions | `HIT_TESTS_RTL`, `HIT_TESTS_LTR` |
| An icon under a window does not receive clicks | `ICON_HIT_TEST_RESPECTS_Z_ORDER` |
| Theme and language change from the tray and from the terminal | `TRAY_THEME_TOGGLE`, `TERMINAL_THEME_COMMAND`, `TERMINAL_LANG_COMMAND` |
| A dragged window is mirrored when the language changes | `LANGUAGE_MIRRORS_DRAGGED_WINDOW` |
| Alt-Tab toggles windows; Ctrl-Alt-T opens the terminal | `ALT_TAB_TOGGLE`, `CTRL_ALT_T_OPENS_TERMINAL` |
| PS/2 taskbar click, window close, window drag, and interrupts work | `PS2_TASKBAR_CLICK`, `PS2_WINDOW_CLOSE_AND_CLOSED_PIXELS`, `PS2_WINDOW_DRAG`, `PS2_INTERRUPTS` |
| A terminal command runs | `TERMINAL_COMMAND_RUNS` |
| The document window opens and types Arabic right-to-left and Latin left-to-right | `DOCUMENT_WINDOW`, `DOCUMENT_TYPES_ARABIC_RTL`, `DOCUMENT_TYPES_LATIN_LTR` |
| Document caret placement by click and arrow keys works | `DOCUMENT_CARET_CLICK_AND_ARROWS` |
| The document window opens text from the FAT32 disk and decodes a QOI picture | `DOCUMENT_OPENS_TEXT_FROM_FAT32`, `DOCUMENT_DECODES_QOI_PICTURE` |
| Documents are edited, saved to the FAT32 disk and saved again | `DOCUMENT_EDITING_KEYS` |
| Files written to a FAT32 volume are there after a restart, and `fsck.fat` finds no fault, on IDE, AHCI and NVMe | `fat32-persist-boot`, `fat32-write-test` |
| The terminal passes text through pipes, writes files, completes and recalls lines | `TERMINAL_PIPES_AND_REDIRECTION`, `TERMINAL_LINE_EDITING` |
| Calculator, Sheet, Devices, Files, Settings and Memory are windows of Hadeed, in C++20 with XML layouts, over a hardware abstraction layer (`hadeed/ui`) | `ui-test`, `CALCULATOR`, `SHEET_SAVES_CSV_ON_FAT32`, `DEVICES_FROM_THE_DRIVERS` |
| Restart and Power off ask first. The question starts on Cancel, takes no "yes" in the first 0.6 s, and holds every other key and click | `ui-test`, `POWER_ASKS_FIRST` |
| Text or cells that were not saved are not dropped without asking: by restart, power off, a new or another document or sheet | `OPEN_ASKS_BEFORE_LOSING_CHANGES`, `DOCUMENT_EDITING_KEYS`, `ui-test` |
| In Files one click selects and a second opens; a program asks before it runs from there | `HIT_TESTS_RTL`, `HIT_TESTS_LTR`, `FILES_ASKS_BEFORE_RUNNING` |
| Damaged XML and CSV are refused without reading outside their buffers | `ui-test`, with the address and undefined behaviour sanitizers |
| The theme, language, time zone, volume and mute are kept on `D:\HADEED.CFG` | `app-test`; restart checked by hand on 2026-12-25 |
| Self-tests run at boot only with the `opt/hadeed/self-test` flag; a blank disk or none does not stop the boot | `quiet-boot`, `harness-boot` |
| FAT32 on SATA and NVMe disks, and each partition of an MBR disk, is mounted | `check-storage`, `partition-boot` |
| Files a Win32 program writes with `CreateFileA` or C streams are on `D:` after it ends | `win32-file-boot` |
| The network stack leases an address, resolves a name and fetches a page | `net-stack-boot` |
| The RTL8168 driver follows a model of the chip; QEMU does not have one | `rtl8168-test` |
| A missing document file is handled without hanging the desktop | `DOCUMENT_MISSING_FILE` |
| The bundled Win32 command-line test program runs | `DESKTOP_WIN32_CLI` |
| The bundled Win32 GUI test program starts and exits | `DESKTOP_WIN32_GUI_EXIT` |
| Reviewed frames are unchanged, clock area excluded | `GOLDEN_FRAMES` |
| `4 MiB` keeps its order inside Arabic text | `text-test` case `mixed-reserved-isolated`, `GOLDEN_FRAMES` |
| 50 foreground/background pairs meet their contrast minimum | `generate-tokens --test` |

Run them with `make -C hadeed -f desktop/Makefile check`. A passing run ends with
`HADEED_DESKTOP_CHECK=PASS`.

## Physical hardware

Seen in photographs of one machine on 2026-12-22: Gigabyte H510M H, Core i5-10400F, RTX 3060,
started by UEFI from `BOOTX64.EFI`, commit `08d8309`.

- The kernel starts and the desktop runs. The language, the theme and the Terminal and
  Settings windows work with the machine's keyboard and mouse.
- The clock is read from the CMOS and shown as UTC+03:00.
- The FAT32 volume D: is mounted.
- The RTL8168 network driver starts and reads the link; no cable was plugged in.
- The HD Audio controller is found.

Not verified on it: network traffic, audible sound, files kept over a restart, Win32 programs,
and everything added after that commit, the C++ applications included.

## Not covered

There is no driver for Wi-Fi, Bluetooth, the GPU or USB storage, no browser and no playback of
audio or video files. Settings are not kept without a `D:` that is mounted for writing. A Win32
program's file holds at most 64 KiB; the call that goes past it fails.
Pipes pass text, not PowerShell objects. Sheet cells take Latin typing only; Arabic is shown
when a file holds it. The Terminal and Document windows, the Start menu and the clock panel are
written in C and do not use the C++ toolkit. There are no user accounts, passwords or screen
lock. `rm`, `write` and `>` in the terminal act without asking.

Win32 support covers 64-bit programs built against `msvcrt.dll` (MinGW, for example): console
programs, and windows with buttons, edit fields, lists, static text, message boxes, timers and GDI
drawing. Every imported function must be among the registered compat exports (`557` kernel32 exports counted by `kernel32_extra_test`; `679` names across all DLL tables, `619` implemented or delegating); a program that calls
another one stops there. Not implemented: menus, dialogs and icons from resources, combo boxes,
scroll bars, the clipboard functions, threads, listing directories, the newer Microsoft C runtime,
.NET and 32-bit programs. One program runs at a time, over the whole desktop and with the kernel's
rights, so a program that hangs or misbehaves can stop the machine.

Terminal frames are checked by pixel assertions only, because the caret blinks.
