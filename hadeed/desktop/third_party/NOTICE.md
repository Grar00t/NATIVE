# Third-party source notices

## Olive.c

- Upstream: <https://github.com/tsoding/olive.c>.
- Pinned revision: `e2a3edb585ea643717f4f0d7f927ee83c9ec472c`.
- Upstream file: `olive.c`.
- Local file: `hadeed/desktop/third_party/olive.c`.
- SHA-256: `14887c5f712082ad02d173c45a01f55a5a7813dab1894cea37083f7712517b3d`.
- Copyright 2022 Alexey Kutepov <reximkut@gmail.com>.
- License: MIT. The complete copyright and permission notice is retained at
  the beginning of `olive.c`.

The imported file is byte-identical to the pinned upstream file. Hadeed calls
its integer drawing and color-blending paths. Input devices, framebuffer
mapping, Arabic label masks and the event loop are supplied by Hadeed.

## Arabic label source fonts

The desktop contains pre-rendered labels produced with Noto Sans Arabic.
The source fonts use SIL Open Font License 1.1. Their exact hashes, notices,
and the complete license text are retained in
[../assets-NOTICE.md](../assets-NOTICE.md). No TTF file is included in the kernel.

The Hadeed code license does not replace the licenses or notices of these
third-party sources.
