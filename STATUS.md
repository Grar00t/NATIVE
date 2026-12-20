# Status

State of the Hadeed desktop shell on 2026-12-20. Each line names the check that backs it.
All checks run on the build host and in QEMU with `-nic none`; nothing here has been tried
on physical hardware.

| Claim | Check |
| --- | --- |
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
| The document window opens text from the read-only FAT32 disk and decodes a QOI picture | `DOCUMENT_OPENS_TEXT_FROM_FAT32`, `DOCUMENT_DECODES_QOI_PICTURE` |
| A missing document file is handled without hanging the desktop | `DOCUMENT_MISSING_FILE` |
| The bundled Win32 command-line test program runs | `DESKTOP_WIN32_CLI` |
| The bundled Win32 GUI test program starts and exits | `DESKTOP_WIN32_GUI_EXIT` |
| Reviewed frames are unchanged, clock area excluded | `GOLDEN_FRAMES` |
| `4 MiB` keeps its order inside Arabic text | `text-test` case `mixed-reserved-isolated`, `GOLDEN_FRAMES` |
| 50 foreground/background pairs meet their contrast minimum | `generate-tokens --test` |

Run them with `make -C hadeed -f desktop/Makefile check`. A passing run ends with
`HADEED_DESKTOP_CHECK=PASS`.

Not covered: physical hardware; theme, language, and document edits are not saved across
a reboot; the FAT32 disk is read-only; Win32 support is limited to the bundled test
programs and is not general Windows application compatibility; terminal frames are
checked by pixel assertions only, because the caret blinks.
