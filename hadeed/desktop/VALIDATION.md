# Validation

Base: Grar00t/NATIVE `5cb68ba99b2559c70ff1d25afb21c31a8e7445d1`.

- Desktop kernel built with GCC 14.2.0 and GNU binutils, freestanding, without libc.
- Kernel payload: 24,896 bytes; no undefined ELF symbols; no emitted FP/SIMD instructions.
- QEMU 10.0.13, TCG, 64 MiB RAM, standard VGA: booted 1024×768×32.
- Actual QMP-injected PS/2 input verified M/Esc, mouse taskbar toggle, X close,
  and title-bar dragging by (+48, +32). PPM captures verify changed window pixels
  and restoration of the desktop, not only debug log messages.
- Original Hadeed static, memory, M2/M3/M4 trace, and runtime tests passed;
  original runtime cases used 16, 64, and 320 MiB and exited with code 33.
- Full `make -j2 check` passed engine 54/54 and search 4/4, then stopped at the
  existing `lang/tests/native_result_probe` because this execution environment
  denies own-child ptrace (`Operation not permitted`). No test was disabled or
  changed; the complete repository check is therefore not reported as passed.

Run the desktop acceptance test locally:

```sh
make -C hadeed -f desktop/Makefile check
```

At that revision the Arabic labels were pre-rendered bitmap masks; current text
layout is described in [Desktop text](../../docs/desktop-text.md). The graphics
target contains no Windows compatibility layer or NVIDIA/CUDA driver.
