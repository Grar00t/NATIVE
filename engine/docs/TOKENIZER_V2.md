# Tokenizer v2

Version 2 of the Niyah tokenizer. Version 1 files and models keep working
unchanged; a v2 tokenizer needs a model trained with it.

What changes from v1:

- Text is cut into **chunks** by the rules below before any merge is learned,
  and a merge never crosses a chunk edge. A word never fuses with the space,
  line break or symbol after it.
- Training counts **unique chunks** (with how often each occurs) instead of
  walking the raw corpus, and reads the corpus as a stream. Memory follows the
  number of different chunks, not the size of the corpus.
- Ids **256–287** are special tokens.
- Encoding can use several threads and gives the same tokens for any thread
  count.

Everything here is implemented in `src/niyah_tokenizer_v2.c` and checked
against a separate reference in `tests/test_tokenizer_v2.c`.

## Chunk rules (rules number 1)

Input is read as UTF-8, one character at a time. A byte sequence that is not
valid UTF-8 (a bad lead byte, a missing or wrong continuation byte, an overlong
form, a surrogate, or a value above U+10FFFF) is read as **one invalid byte**,
and the next character starts at the following byte.

Each character has one class:

| Class | Characters |
| --- | --- |
| Letter | `A`–`Z`, `a`–`z`, `_`; U+200C and U+200D (joiners); every character not listed in another class (Arabic letters, Arabic diacritics and tatweel, letters and marks of all other scripts, emoji) |
| Digit | `0`–`9`, U+0660–U+0669 (Arabic-Indic), U+06F0–U+06F9 (Persian), U+FF10–U+FF19 |
| Space | U+0020, U+0009, U+000B, U+000C, U+00A0, U+2000–U+200B, U+205F, U+3000 |
| Newline | U+000A, U+000D, U+2028, U+2029 |
| Punctuation | the other printable ASCII characters; U+00A1–U+00BF, U+00D7, U+00F7; Arabic U+060C, U+060D, U+061B, U+061E, U+061F, U+066A–U+066D, U+06D4; U+2010–U+2027, U+202F–U+205E; U+3001–U+3003; U+FF01–U+FF0F, U+FF1A–U+FF20, U+FF3B–U+FF40, U+FF5B–U+FF65 |
| Single | an invalid byte; control characters U+0000–U+0008, U+000E–U+001F, U+007F–U+009F; bidirectional and invisible controls U+200E, U+200F, U+202A–U+202E, U+2060–U+206F; U+FEFF |

Chunks, scanning left to right:

1. A **Single** character is a chunk of its own.
2. **Digits** form chunks of at most 3 characters: `12345` → `123` `45`.
3. **Letters**, **spaces**, **newlines** and **punctuation** each form a run
   of the same class: `->`, `();`, `\r\n\n`, four spaces of indentation.
4. A chunk is at most **128 bytes**. A longer run is cut into 128-byte pieces,
   never inside a character.
5. With the **space prefix** flag (on by default): a single U+0020 directly
   before a letter joins that letter's run (`int x` → `int` ` x`). In a longer
   run of spaces before a letter, the last space goes to the letter and the
   rest stay a space chunk (`a  b` → `a` ` ` ` b`). Without the flag, spaces
   are always their own chunks.

Examples (space prefix on):

| Text | Chunks |
| --- | --- |
| `int x = 10;` | `int` · ` x` · ` ` · `=` · ` ` · `10` · `;` |
| `for (i += 2) {⏎    ->` | `for` · ` ` · `(` · `i` · ` ` · `+=` · ` ` · `2` · `)` · ` ` · `{` · `⏎` · `    ` · `->` |
| `مَرْحَبًا بِكُمْ` | `مَرْحَبًا` · ` بِكُمْ` (diacritics stay in the word) |
| `٢٠٢٦` | `٢٠٢` · `٦` |
| `a، b` | `a` · `،` · ` b` |

Why some choices:

- Bidirectional controls are kept apart so a hidden direction change in code
  or text is always visible as its own token, never merged into a word.
- Digit groups of 3 make numbers tokenize the same way wherever they appear.
- The space prefix roughly halves the number of space tokens in prose and
  code. It is a flag so it can be measured: see the benchmark below.

## Training

1. Feed the corpus to a chunk counter in pieces of any size
   (`niyah_chunk_counter_feed`). Call `niyah_chunk_counter_end_document`
   between files so a chunk never joins two files. The result does not depend
   on how the corpus was cut into pieces.
2. `niyah_tokenizer_train_v2` learns merges inside chunks. Each step picks the
   pair with the highest total count (each occurrence weighted by how often its
   chunk occurs), ties going to the smallest `left << 32 | right`, and applies
   it inside every chunk left to right, skipping an occurrence that overlaps
   one just merged. It stops at the target vocabulary, when no pair is left, or
   when the best count is below `min_pair_frequency`.

Command line: `niyah tokenizer-train --corpus FILE [--corpus FILE ...]
--tokenizer-out TOK --target-vocab N --min-pair-frequency N [--space-prefix 0|1]`
streams the files 16 MiB at a time. `niyah prepare --tokenizer-version 2`
trains v2 inside the usual prepare step (the corpus is then read whole, as
prepare always did).

## Special tokens

| Id | Name |
| --- | --- |
| 256 | BOS (as in v1) |
| 257 | EOS (as in v1) |
| 258 | PAD |
| 259 / 260 | TOOL_CALL_BEGIN / END |
| 261 / 262 | TOOL_RESULT_BEGIN / END |
| 263 / 264 | FILE_BEGIN / END |
| 265 / 266 | PATH_BEGIN / END |
| 267 / 268 | SYSTEM_BEGIN / END |
| 269 / 270 | USER_BEGIN / END |
| 271 / 272 | ASSISTANT_BEGIN / END |
| 273–287 | reserved |

Encoding text **never** produces a special token, whatever the text says. A
program inserts them by id. Text from a file, a web page or a tool result
therefore cannot forge a tool call or a file marker. Special tokens decode to
no bytes, and no merge may use one.

## Encoding

Each chunk is encoded on its own by applying the lowest-ranked merge first,
leftmost on a tie, which gives the same tokens as applying every merge in
order. `niyah_tokenizer_encode_alloc(tok, input, size, threads, ...)` cuts
the input into parts at positions right after a line break that is not
followed by another line break character (a chunk always ends there) and
encodes the parts in parallel. The output is identical for every thread count.

## File format

Same layout as v1 (32-byte header, 12 bytes per merge, CRC-32 footer) with:
version `2`; flags (bit 0 = space prefix, other bits must be 0); base
vocabulary `288`; the header field that v1 keeps at 0 holds the rules number
`1`. Loading refuses unknown flags, another rules number, another base, a merge
that uses a special id, and a file whose size does not match its merge count
(checked before any memory is allocated).

## Benchmark (2026-12-22)

Machine: 12 logical CPUs, 15 GB RAM, RTX 3060 12 GB. Corpus: 37.6 MB for
training (21 MB of Arabic web pages from a local crawl + 21 MB of C/C++/Python
source from this repository and llama.cpp, mixed by document), 10% of the
documents held out (4.5 MB). Tool: `build/tokbench/tokbench` (not shipped).

| | v1 | v2 (space prefix) | v2 (no space prefix) |
| --- | --- | --- | --- |
| Train 37.6 MB → 32,768 vocab | 62.3 s, 1,559 MB peak | 3.4 s, 186 MB peak | 2.7 s, 163 MB peak |
| Train 2.07 GB (stream) → 32,768 | not run | 23.8 s, 190 MB peak | — |
| Code, tokens per KB (held out) | **181.5** | 339.0 | 380.6 |
| Arabic, tokens per KB (held out) | 153.4 | 168.2 | 235.8 |
| Encode speed, 1 thread | 3.1 MB/s | 55 MB/s | 58 MB/s |
| Encode speed, 12 threads | — (single-threaded) | 333 MB/s (6.1×) | — |

v2 at 65,536 vocab: Arabic 153.8 tokens/KB (same as v1 at 32k), code 328.8.

Small-model check (2 layers, width 64, 600 updates of 8 × 128 tokens, both
tokenizers at 8,192 vocab, trained on the same 12 MB), bits per byte on held
out text, lower is better: code v1 2.232 / v2 2.281; Arabic v1 2.061 / v2 2.086.

What this shows, and what it does not:

- v2 trains about 18× faster with about 8× less memory, and its memory stays
  flat as the corpus grows *when the number of different chunks stays flat*.
  The 2.07 GB run repeated the same 37.6 MB, so it shows streaming and speed,
  not how many unique chunks a real multi-GB corpus has.
- **v1 packs code into about half as many tokens.** Its merges cross spaces
  and line breaks, so whole repeated phrases (`    return 0;\n}`) become one
  token. The held-out code comes from the same repositories as the training
  code, which favours that kind of merge. Fewer tokens means more code fits in
  a context window.
- The small models are too small and too short to say which tokenizer gives
  a better model: the differences (2% on code, 1% on Arabic, both in v1's
  favour) are within what a 600-update run can show, and v1's model saw more
  bytes because each of its tokens holds more text.
