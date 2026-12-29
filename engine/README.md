# Niyah engine

A C11 transformer engine: it trains a byte-level BPE tokenizer, trains a model
on the CPU (CUDA and OpenMP are optional), and generates text. It needs no
cloud, account or outside library beyond the C library.

## Build

From the repository root:

```sh
make engine            # or: cmake -S engine -B build/engine -DCMAKE_BUILD_TYPE=Release && cmake --build build/engine -j
ctest --test-dir build/engine
```

The tools are in `build/engine`: `niyah`, `niyah-train`, `niyah-listen`, `niyah_probe`.

## From text to answers

1. **Tokenizer and data.** `corpus.txt` is your UTF-8 text.

   ```sh
   niyah prepare --corpus corpus.txt --tokenizer-out tok.bin --shard-out shard.bin \
     --target-vocab 8000 --min-pair-frequency 2 --sequence-length 256
   ```

   For question/answer records, separate them by blank lines and add
   `--record-mode blank-line --response-delimiter "Assistant:"`. More text for the
   same tokenizer: `niyah shard`.

   **Tokenizer v2** (Arabic + code, special tokens for tool calls and files,
   multi-GB corpora): train it first with
   `niyah tokenizer-train --corpus a.txt --corpus b.txt --tokenizer-out tok.bin --target-vocab 32768 --min-pair-frequency 2`,
   then `niyah shard --tokenizer tok.bin ...`, or add `--tokenizer-version 2`
   to `prepare`. Rules and format: [docs/TOKENIZER_V2.md](docs/TOKENIZER_V2.md).

2. **Train.** Every value is required; there are no hidden defaults.

   ```sh
   niyah-train new --tokenizer tok.bin --shard shard.bin --checkpoint-out m.ckpt --cursor-out m.cursor \
     --updates 2000 --batch-size 8 --accumulation-steps 1 --model-seed 1 --data-seed 1 \
     --context-length 256 --embedding-dim 256 --layers 4 --heads 8 --kv-heads 8 --ffn-hidden-dim 1024 \
     --rms-norm-eps 1e-5 --tie-word-embeddings 1 --learning-rate 3e-4 --beta1 0.9 --beta2 0.95 \
     --epsilon 1e-8 --weight-decay 0.1 --max-grad-norm 1 --warmup-steps 100
   ```

   Continue the same run with `niyah-train resume`; start new training from a
   checkpoint with `niyah-train finetune`. Output file names must be new.

3. **Check it on text it did not train on.**

   ```sh
   niyah eval --tokenizer tok.bin --checkpoint m.ckpt --heldout heldout.txt
   ```

   The training loss alone says how well it memorised, not how well it writes.

4. **Generate.**

   ```sh
   niyah run --tokenizer tok.bin --checkpoint m.ckpt --prompt "من يملك" --max-new-tokens 64 --temperature 0
   ```

5. **Serve it on this machine.**

   ```sh
   niyah-listen --tokenizer tok.bin --checkpoint m.ckpt --port 7777
   printf 'من يملك\n' | nc 127.0.0.1 7777
   ```

   One line in, one line out, per connection (`--udp`: one datagram each
   way). It accepts only this computer unless started with `--allow-remote`,
   which also requires a token:

   ```sh
   export NIYAH_LISTEN_TOKEN=$(head -c 32 /dev/urandom | base64)
   niyah-listen --tokenizer tok.bin --checkpoint m.ckpt --bind 0.0.0.0 --allow-remote
   printf 'AUTH %s\nمن يملك\n' "$NIYAH_LISTEN_TOKEN" | nc HOST 7777
   ```

   Traffic is not encrypted, so use WireGuard, an SSH tunnel or a TLS proxy
   across a network. At most 60 answers a minute by default
   (`--max-per-minute`); text lines of 4096 bytes or more are refused.

Full option lists: [docs/CLI.md](docs/CLI.md). Checkpoint files:
[docs/PERSISTENCE_PROTOCOL.md](docs/PERSISTENCE_PROTOCOL.md). Read-only weight
files for inference: `niyah/model_mmap.h`.

## Layout

| Folder | Holds |
| --- | --- |
| `include/niyah/` | the public API, one header per part |
| `src/` | the library: tokenizer, model, training, decoding, checkpoints |
| `tools/` | the command-line programs |
| `tests/` | unit tests and end-to-end CLI checks run by `ctest` |
| `docs/` | command and file-format references |

## License

Copyright (C) 2026 Sulaiman Alshammari. Free under the
[GNU AGPL-3.0](LICENSE): use, change and share it; if you ship a changed
version or run one as a network service, publish your source under the same
license. A commercial license for closed products is available; see
[COMMERCIAL.md](../COMMERCIAL.md). The Niyah name is not part of the license.
