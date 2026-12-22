# License notices

| Source | Included notice |
| --- | --- |
| C11 engine (Niyah) | [AGPL-3.0-only](engine/LICENSE), or a paid commercial license ([COMMERCIAL.md](COMMERCIAL.md)). Copies of the engine up to commit 2f974ee were released under 0BSD and keep it, except `engine/src/niyah_tarab.c` and `engine/include/niyah/niyah_tarab.h`, which were released under MIT (not 0BSD) and keep MIT for those copies. |
| Language implementation | [MIT](lang/LICENSE) |
| Morphology sources imported into the assembly tools | [MIT](asm/src/morph_tokenizer/upstream/LICENSE) |
| BIOS kernel | [MIT](hadeed/LICENSE) |
| Hadeed desktop and its C++ interface (`hadeed/ui`) | [MIT](hadeed/desktop/LICENSE) |
| Boot display bitmap font | [Public domain notice](hadeed/kernel/fonts/font8x8_basic.h) |
| Desktop drawing library (Olive.c) | [MIT, at the head of the file](hadeed/desktop/third_party/olive.c) |
| Bidirectional text algorithm (SheenBidi) | [Apache-2.0](hadeed/desktop/third_party/sheenbidi/LICENSE) |
| Noto Sans Arabic font files and the glyphs built from them | [SIL OFL 1.1](hadeed/desktop/third_party/fonts/OFL-NotoSansArabic.txt) |
| Noto Sans font files and the glyphs built from them | [SIL OFL 1.1](hadeed/desktop/third_party/fonts/OFL-NotoSans.txt) |
| Noto Sans Hebrew font file and the glyphs built from it | [SIL OFL 1.1](hadeed/desktop/third_party/fonts/OFL-NotoSansHebrew.txt) |
| Ribat object and capability sources | [MIT](ribat/LICENSE) |
| Packages the terminal app downloads when it is built (Avalonia, Iciclecreek.Avalonia.Terminal, XTerm.NET, Porta.Pty) and the PowerShell its setup installs | MIT; none of their files are in this repository |
| yyjson 0.13.0 JSON reader, copyright 2020 YaoYuan | [MIT](third_party/yyjson/LICENSE) |

The other assembly, model, and retrieval sources carry their individual source notices. The root [MIRROR LICENSE v1.0](LICENSE) applies only to original NATIVE material whose rights are held by Sulaiman Alshammari and that does not carry separate license terms. It does not replace or add conditions to any component license, source notice, or previously granted rights. Source revisions and file digests are recorded in [the source manifest](components.lock.json) and [the import table](docs/imports.tsv).

## Names

The Hadeed and Niyah names and logos are not granted by the code licenses
above. Factual references to the project are fine. Do not present a modified
or separately sold product as Hadeed or Niyah without written permission.
