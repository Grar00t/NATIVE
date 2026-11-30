# Plan: running Win32 programs on Hadeed

Hadeed cannot run a Win32 program, or any other program, today. It has no user
mode, no program loader and no file system. Section 1 describes code in this
tree. Everything after it is a plan. Line counts marked **GUESS** are estimates
with no measurement behind them.

## 1. What Hadeed has today

| Capability | State | Where to check |
|---|---|---|
| CPU mode | 64-bit long mode, ring 0 only | The GDT in `hadeed/boot/stage1.asm` and `hadeed/desktop/stage1.asm` has ring 0 descriptors only. No TSS is defined or loaded |
| Interrupts | 256 gates, privilege 0, no interrupt stack table | `hadeed/kernel/idt.c`. A CPU exception prints `EXC` and halts the machine |
| Paging | One address space | Boot code identity maps the low 2 MiB with one large page. `hadeed/kernel/memory.c` sets only the present and writable bits: no user bit and no no-execute bit. `CR3` is written once, at boot. The boot code sets neither `EFER.NXE` nor `CR0.WP` |
| Physical memory | Buddy allocator for usable pages between 2 MiB and 256 MiB | `HADEED_MAX_PHYS_PAGES` in `memory.h`. Page tables come from a fixed pool of 24 |
| Heap | Kernel heap only | `hadeed/kernel/heap.c` |
| System calls | None | No `syscall` setup and no software interrupt gate for calls |
| Processes and threads | None | The timer at 100 Hz increments a counter |
| Floating point and vector state | Not enabled or saved | The kernel builds with `-mgeneral-regs-only`; nothing sets `CR4.OSFXSR` or saves vector registers |
| Storage and file system | None in the kernel | The boot stage reads the kernel through BIOS `int 0x13` before leaving real mode |
| Program loader (ELF or PE) | None | The kernel is a flat binary copied to 1 MiB |
| Display and input | Desktop image only: 1024x768x32 framebuffer, polled PS/2 keyboard and mouse | `hadeed/desktop/main.c` draws one fixed window and a launcher. There is no window system interface |
| Size limits | Text kernel at most 32768 bytes, desktop kernel at most 229376 bytes, all reserved memory below 2 MiB | `hadeed/Makefile`, `hadeed/desktop/Makefile`, both `linker.ld` files |

On the host side, [`tools/pe`](../tools/pe/pe.h) reads PE/COFF headers, sections,
import tables and base relocations, and `peinfo` prints them. It does not load
or run anything. It does not read export, resource, exception, thread-local
storage or delay import data.

## 2. Gaps, in dependency order

Each item needs the ones above it, except where noted. "Done when" is the test
that would have to exist.

| # | Item | Done when | Lines (GUESS) |
|---|---|---|---|
| 0 | Room to grow: load a kernel past the current size limits and map more than the low 2 MiB at boot | A boot test starts a kernel larger than 229376 bytes | 200 to 500 |
| 1 | Protection: user segments, TSS with a ring 0 stack and a separate double fault stack, `CR0.WP`, no-execute, full trap frame, exceptions that report their cause | A ring 3 stub that executes `hlt` is stopped and the kernel continues | 500 to 800 |
| 2 | Per-process address spaces: one top-level table per process, shared kernel half, user and no-execute bits, a page table allocator without the fixed pool, checked copies from user memory | One process cannot read another's page or any kernel page | 800 to 1500 |
| 3 | Tasks: context switch, timer preemption, kernel stacks, vector state save and restore, per-thread `GS` base | Two user loops using vector registers both progress with intact registers | 600 to 1200 |
| 4 | System call interface: `syscall` and `sysret`, a numbered table, argument checks, a first set (exit, write, read, map, unmap, time, wait). Return through `iretq` when the saved address is not canonical | Each call has a test with valid and hostile arguments | 500 to 900 |
| 5 | ELF loader for native test programs, so items 1 to 4 are proven with the existing toolchain | A user ELF program prints through a system call and exits | 300 to 500 |
| 6 | Block driver, then a read-only file system, later writes. The QEMU commands here attach an IDE disk, so programmed IO on that controller is the first driver | A user program reads a file placed on the image by the build | driver 300 to 500, read-only 800 to 1500, writes 800 to 1500 more |
| 7 | PE/COFF loader, running in user mode: map headers and sections, apply `DIR64` relocations, set page protections, build the minimal thread and process blocks, handle thread-local storage, call the entry point. Exception directory support comes later | Target 1 below exits with its expected status | 600 to 1000 |
| 8 | Import resolution: library name to a native module, name or ordinal to an address, export tables including forwarders, and a load failure that names the missing symbol | A program with one unknown import is refused with that name | 300 to 600 |
| 9 | Window system: windows owned by processes, shared drawing surfaces, composition, input routing, one message queue per thread. Needed only by targets 4 and 5 | Two processes each own a window and receive only their own input | 1500 to 3000 |
| 10 | The Win32 subset in section 3, as user mode libraries | The five targets pass | see section 3 |

Items 0 to 8 sum to 4900 to 9000 lines without file system writes, and
item 9 adds 1500 to 3000. Both figures are the guesses above added up.

The Arabic shaping and bidirectional layout code in `hadeed/desktop/text` is
linked into the desktop kernel. A user mode `gdi32` would need the same code in
user space.

## 3. Five target programs and the subset they need

The targets would be written in this repository, so their licence is known and
no outside binary is needed. They would link no C runtime, which keeps each
import list explicit. Each adds one layer, so a failure points at that layer.

| Target | Adds | `kernel32` | `user32` | `gdi32` | Subset lines (GUESS) |
|---|---|---|---|---|---|
| 1. `hello` | Loading, imports, relocation, one write | `GetStdHandle`, `WriteFile`, `ExitProcess` | | | 100 to 200 |
| 2. `copy` | Files, handles, error codes, command line | `GetCommandLineW`, `CreateFileW`, `ReadFile`, `GetFileSizeEx`, `CloseHandle`, `GetLastError` | | | 400 to 800 |
| 3. `memtime` | Memory protection and timers | `VirtualAlloc`, `VirtualProtect`, `VirtualFree`, `GetProcessHeap`, `HeapAlloc`, `HeapFree`, `QueryPerformanceCounter`, `QueryPerformanceFrequency`, `Sleep` | | | 400 to 700 |
| 4. `window` | A window, a message loop, calls from the system into the program | `GetModuleHandleW` | `RegisterClassExW`, `CreateWindowExW`, `ShowWindow`, `GetMessageW`, `TranslateMessage`, `DispatchMessageW`, `DefWindowProcW`, `BeginPaint`, `EndPaint`, `FillRect`, `PostQuitMessage` | `CreateSolidBrush`, `DeleteObject`, `TextOutW` | 1500 to 3000 |
| 5. `paint` | Mouse drawing and off-screen buffers | | `GetClientRect`, `InvalidateRect`, `SetCapture`, `ReleaseCapture`, `SetTimer` | `CreateCompatibleDC`, `CreateCompatibleBitmap`, `SelectObject`, `BitBlt`, `MoveToEx`, `LineTo`, `DeleteDC` | 800 to 1500 |

Each row lists only what it adds to the rows above. The union is 19 `kernel32`,
16 `user32` and 10 `gdi32` functions. The names and their library assignments
were written from knowledge of the interface and were not checked against a
reference or against a built program.

Not covered by these targets: threads and synchronization, structured exception
handling, a C or C++ runtime, resources and dialogs, the registry, component
objects, networking, audio, 32-bit programs, and drivers.

No PE cross compiler is installed on this host (`which x86_64-w64-mingw32-gcc`
finds none). The `tools/pe` cross-check shows the GNU linker producing PE images
from assembly. Building the C targets that way has not been tried.

## 4. Native subset or an existing compatibility layer

Licences were read from each upstream repository at the revision shown. Only the
top-level licence files and readme were read. Directory and bundled third-party
licences were not audited.

| Candidate, upstream repository and revision read | Licence there | What its readme says it needs or covers | Can it ship here? |
|---|---|---|---|
| `gitlab.winehq.org/wine/wine` at `6a4bd25bb98d` | LGPL-2.1-or-later (`LICENSE`) | A listed Unix-like host with kernel threads; X11 headers to build | No under the import rule |
| `github.com/reactos/reactos` at `462307282ba4` | GPL-2.0 (`README.md`, `COPYING`; `COPYING.LIB` and version 3 texts are also present) | A whole operating system | No under the import rule |
| `github.com/decompals/wibo` at `74517de90dc9` | MIT (`LICENSE`) | Command line programs, mainly 32-bit (64-bit builds called experimental), on a Unix-like host. Optional embedded libraries from an LGPL project | The MIT part could, after an audit, with the embedded libraries switched off |
| `github.com/taviso/loadlibrary` at `f8336c23df62` | GPL-2.0 (`LICENSE`) | Loads Win32 libraries inside programs of a Unix-like host | No under the import rule |

The import rule of this repository allows only permissive licences in anything
shipped. That is stricter than keeping copyleft code out of the kernel image:
running a copyleft layer as a separate user process would keep it out of the
kernel but would still ship it. Changing that is an owner decision. Copyleft
code must not enter the kernel image in any case.

**Native subset.** The work is items 0 to 10. Its size follows the list of
functions the chosen programs import, and every part carries this repository's
licence. It covers only what is written. Behaviour that programs rely on but
documentation does not state has to be found by testing, and this host has no
reference system to compare against.

**Existing layer as a separate process.** It covers far more of the interface,
but it sits on a host with threads, memory mapping, signals, files and a display
protocol. Providing that on Hadeed is items 0 to 6 and 9 plus a POSIX-like
personality that the native route does not need (GUESS: tens of thousands of
lines). The MIT candidate is much smaller but its readme limits it to command
line programs, so it does not reach targets 4 and 5.

**Proposed order.** Build items 0 to 5 first, since every route needs them. Then
write the native subset for targets 1 to 3. Decide about an existing layer after
that, with measured sizes in place of these guesses.

## 5. Risks

- Programs built with an ordinary compiler import a C runtime, which pulls in far
  more functions than the five targets. Run `peinfo` on each real program of
  interest and count its imports before promising it.
- The x86-64 calling convention of these programs differs from the one this
  repository uses. Libraries need the other convention (`ms_abi` in GCC), shadow
  space, stack alignment, and care when the system calls back into the program.
- Programs read thread and process blocks through `GS`, and expect vector
  registers to be available. Errors here fail far from their cause.
- The loader parses untrusted files. Keep it in user mode, keep bounds checks in
  one place, and fuzz it.
- Reading copyleft source while writing the subset risks copying it. Write from
  interface documentation and tests.
- All boot evidence so far comes from QEMU. Real firmware, disks and displays are
  untested.
- A native subset has no network functions as listed. A program's imports show
  which libraries it asks for; they do not limit what a later system call
  interface permits. See [privacy.md](privacy.md).
