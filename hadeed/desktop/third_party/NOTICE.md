# Third-party source notices

## Olive.c

- Upstream: <https://github.com/tsoding/olive.c>.
- Pinned revision: `e2a3edb585ea643717f4f0d7f927ee83c9ec472c`.
- Upstream file: `olive.c`.
- Local file: `hadeed/desktop/third_party/olive.c`.
- Upstream SHA-256: `14887c5f712082ad02d173c45a01f55a5a7813dab1894cea37083f7712517b3d`.
- Local SHA-256: `f5f9d83c4b516a42f9e006608ab79772d851b0982b84a8e18087daff38c4835d`.
- Copyright 2022 Alexey Kutepov <reximkut@gmail.com>.
- License: MIT. The complete copyright and permission notice is retained at
  the beginning of `olive.c`.

The local file differs from upstream in two places, noted at its head: the
built-in bitmap font is removed, and `olivec_triangle3z` stores depth through
a union instead of a pointer cast. Both remove compiler warnings. Hadeed calls
its integer drawing and color-blending paths. Input devices, framebuffer
mapping, text layout and the event loop are supplied by Hadeed.

## SheenBidi

- Upstream: <https://github.com/Tehreer/SheenBidi>, release v3.0.0.
- Pinned revision: `cfe430e7375a7845b679adae9d51dac6deaa8858`.
- Local directory: `sheenbidi/` (`LICENSE`, `Headers/`, `Source/`). Five source
  files carry a change notice; upstream and local hashes are in
  `docs/imports.tsv`:
  `API/SBAllocator.c` marks the unused callback context; `API/SBParagraph.c`
  drops a variable read only by an assertion; `Core/List.c` sorts the range
  its arguments name instead of the whole list; `Core/Object.c` discards an
  unused result explicitly; `UBA/IsolatingRun.c` marks an intended fall through.
- License: Apache-2.0, in `sheenbidi/LICENSE`.

The build compiles each source file under the project warning rules, with
`malloc`, `realloc` and `free` renamed to the text arena on the compiler
command line.

## Fonts

`fonts/` holds release builds from
<https://github.com/notofonts/notofonts.github.io> at
`7a35fe3411ec512a8a0ed9f9e7ace74a24ea3444`, and the SIL Open Font License 1.1
texts from the source repositories `notofonts/arabic`
(`f1ba474be91d6a5d2cfcc4374bb03cc5f1011088`),
`notofonts/latin-greek-cyrillic`
(`ffaec0a756877220dbf718ce08b8479a0be82479`) and `notofonts/hebrew`
(`3d639736161377dd9acf51441dd17e44daea0da4`). The build repository's own
Apache-2.0 license file covers its tooling; each font's name table states the
Open Font License. No font file is included in the kernel; the kernel contains
glyph bitmaps rasterized from them, which remain under that license.

`fonts/NotoSansMono-Regular.ttf` (the terminal face) comes from the Ubuntu
package `fonts-noto-mono` 20201225-2build1, SHA-256
`6b692c4b6d15ccf59f1c1fe8d11cb8a92f51960f3e9f1f523781755a3af7e29f`. It is
part of the Noto project under the SIL Open Font License 1.1, the same text as
`fonts/OFL-NotoSans.txt`; its name table states that license.

The Hadeed code license does not replace the licenses or notices of these
third-party sources.
