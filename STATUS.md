# Status

State of the Hadeed desktop shell on 2026-12-16. Each line names the check that backs it.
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
| Six icons, four launcher rows, both tabs and both tray toggles act, in both directions | `HIT_TESTS_RTL`, `HIT_TESTS_LTR` |
| An icon under a window does not receive clicks | `ICON_HIT_TEST_RESPECTS_Z_ORDER` |
| Theme and language change from the tray and from the terminal | `TRAY_THEME_TOGGLE`, `TERMINAL_THEME_COMMAND`, `TERMINAL_LANG_COMMAND` |
| A dragged window is mirrored when the language changes | `LANGUAGE_MIRRORS_DRAGGED_WINDOW` |
| Four reviewed frames are unchanged, clock area excluded | `GOLDEN_FRAMES` |
| `4 MiB` keeps its order inside Arabic text | `text-test` case `mixed-reserved-isolated`, `GOLDEN_FRAMES` |
| 50 foreground/background pairs meet their contrast minimum | `generate-tokens --test` |

Run them with `make -C hadeed -f desktop/Makefile check`.

Not covered: theme and language are not saved across a reboot; terminal frames are checked
by pixel assertions only, because the caret blinks.
