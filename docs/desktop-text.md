# Desktop text

The desktop and its host test lay out text with the same code, `hadeed/desktop/text/text.c`:
UTF-8 decoding, the bidirectional algorithm (SheenBidi v3.0.0), Arabic joining over
presentation forms, then glyph placement from an atlas that `text/atlas.c` rasterizes with
FreeType during the build.

```bash
make -C hadeed -f desktop/Makefile text-test    # strings, visual order, golden images
make -C hadeed -f desktop/Makefile text-images  # write images for review
make -C hadeed -f desktop/Makefile check        # text test, then the QEMU desktop check
```

The build host needs FreeType headers and library, and C11/C++17 compilers.

## Coverage

A code point is in the atlas only when the listed font maps it within the listed range.
Fonts are SIL Open Font License 1.1; license texts are in
`hadeed/desktop/third_party/fonts/`.

| Block | Font | Face (px) | Ranges requested | Glyphs |
|---|---|---|---|---|
| Arabic | NotoSansArabic-Regular.ttf | ui (18) | U+060C, U+061B, U+061F, U+0640, U+0660..066D, U+06F0..06F9 | 28 |
| Arabic presentation forms A | NotoSansArabic-Regular.ttf | ui (18) | U+FB50..FB51, U+FB56..FB59, U+FB7A..FB7D, U+FB8A..FB95, U+FBE8..FBE9, U+FBFC..FBFF | 28 |
| Arabic presentation forms B | NotoSansArabic-Regular.ttf | ui (18) | U+FE70..FEFC | 140 |
| Basic Latin | NotoSans-Regular.ttf | ui (18) | U+0020..007E | 95 |
| Latin-1 | NotoSans-Regular.ttf | ui (18) | U+00A0..00FF | 96 |
| Greek and Coptic | NotoSans-Regular.ttf | ui (18) | U+0370..03FF | 121 |
| Cyrillic | NotoSans-Regular.ttf | ui (18) | U+0400..045F | 96 |
| General punctuation | NotoSans-Regular.ttf | ui (18) | U+2010..2027 | 24 |
| Replacement | NotoSans-Regular.ttf | ui (18) | U+FFFD | 1 |
| Hebrew | NotoSansHebrew-Regular.ttf | ui (18) | U+05BE, U+05D0..05EA, U+05F3..05F4 | 30 |
| Arabic | NotoSansArabic-Bold.ttf | title (22) | U+060C, U+061B, U+061F, U+0640, U+0660..066D | 18 |
| Arabic presentation forms A | NotoSansArabic-Bold.ttf | title (22) | U+FB56..FB59, U+FB7A..FB7D, U+FB8A..FB95, U+FBE8..FBE9, U+FBFC..FBFF | 26 |
| Arabic presentation forms B | NotoSansArabic-Bold.ttf | title (22) | U+FE70..FEFC | 140 |
| Basic Latin | NotoSans-Bold.ttf | title (22) | U+0020..007E | 95 |
| Latin-1 | NotoSans-Bold.ttf | title (22) | U+00AB, U+00BB | 2 |
| General punctuation | NotoSans-Bold.ttf | title (22) | U+2013..2014 | 2 |
| Replacement | NotoSans-Bold.ttf | title (22) | U+FFFD | 1 |
| Arabic presentation forms B | NotoSansArabic-Bold.ttf | headline (32) | U+FE70..FEFC | 140 |
| Basic Latin | NotoSans-Bold.ttf | headline (32) | U+0020, U+003F | 2 |

## Not supported

- Arabic vowel marks and other combining marks are skipped, not positioned. Text with
  harakat is drawn without them. Latin, Greek, Cyrillic and Hebrew combining marks have no
  positioning either.
- No kashida justification.
- No OpenType GSUB or GPOS: no font ligatures other than the four lam-alef forms, no
  kerning, no mark attachment.
- Arabic script letters joined: U+0621..U+063A, U+0641..U+064A, U+0671 and the Persian
  U+067E, U+0686, U+0698, U+06A9, U+06AF, U+06CC. Letters of Urdu, Pashto, Sindhi, Kurdish,
  Uyghur and other languages outside that list are not in the atlas and break joining.
- Scripts that need complex shaping, such as Indic scripts, Thai positioning, Khmer or
  Myanmar, and CJK are absent.
- `text.c` lays out one line of at most 128 code points. The document window breaks
  paragraphs into lines at spaces (`document.c`) and resolves the bidirectional algorithm for
  each line by itself, so an embedding or isolate does not continue on the next line.
- The terminal accepts ASCII. The document window also accepts the Arabic (101) layout,
  without its vowel mark keys.
- Advances are rounded to whole pixels. Glyphs are rendered without hinting.

## Measurements

Taken on 2026-12-01 with GCC 15.2.0 and FreeType 2.14.2. SheenBidi sizes are the sum of
the `.text`, `.rodata`, `.data` and `.bss` sections reported by `size -A`.

| Item | Bytes |
|---|---|
| SheenBidi compiled with the kernel flags, all source objects, loaded sections | 75,844 |
| SheenBidi after keeping only the entry points used (`ld -r --gc-sections`) | 27,551 |
| Glyph bitmaps, three faces (1,085 glyph records) | 112,363 |
| Layout arena: fixed size / largest use over the host test | 32,768 / 7,440 |
| Desktop `kernel.bin` before this text engine | 33,732 |
| Desktop `kernel.bin` with it | 180,756 |
| Loader limit | 229,376 |

SheenBidi references only `malloc`, `realloc` and `free`. The build renames those three to
the arena in `text.c`, which is reset for every line. The kernel link fails if any symbol is
undefined. Local changes to the vendored files are listed in
`hadeed/desktop/third_party/NOTICE.md`; `text/libc/` holds the declarations the
freestanding build needs.

## Font choice

Glyphs mapped and 4-bit bitmap bytes at 18 px, measured with `text/atlas.c`:

| Font | File bytes | U+0600..06FF | Forms B (U+FE70..FEFF) | Persian forms (24) |
|---|---|---|---|---|
| Noto Sans Arabic | 234,892 | 256 / 18,201 | 141 / 10,418 | 24 / 2,056 |
| Noto Naskh Arabic | 247,336 | 256 / 13,917 | 141 / 7,996 | 24 / 1,561 |
| Amiri | 612,940 | 255 / 18,355 | 140 / 9,743 | 24 / 2,279 |
| Vazirmatn | 122,752 | 142 / 8,862 | 141 / 9,769 | 24 / 1,935 |
| Cairo (variable file) | 599,548 | 102 / 5,865 | 89 / 7,305 | 17 / 1,361 |

Noto Sans Arabic was chosen: it maps the whole of Forms B and the Persian forms, and is the
family the earlier desktop labels used. One further candidate was not evaluated because its
name carries a company name.

## Numbers with units

European digits that follow Arabic letters are Arabic numbers to the bidirectional
algorithm, so `المحجوز: 4 MiB` draws with the unit and the number swapped. The desktop wraps
a number and its unit in U+2066 (LRI) and U+2069 (PDI). The host test has both lines:
`mixed-reserved` without the isolate and `mixed-reserved-isolated` with it. The terminal and
the clock are laid out with `TEXT_LTR`.

## Golden images

`text/golden/` holds one image per test line. `text/golden/PROVENANCE.md` records how they
were produced and reviewed.
