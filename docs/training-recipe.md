# Recovered training checkpoints

The workstation holds six checkpoint files from three saved Kaggle notebook runs. The weights, cursors, tokenizers and run logs are under `checkpoints/`. Each notebook directory contains a verified `SHA256SUMS` covering its retrieved files.

| Run and local directory under `checkpoints/` | Recovered model | Architecture recorded from the files and training code |
|---|---|---|
| `niyah-native-20m-full-200k-c11-cuda-training` | Three NIYAHCKP v2 text checkpoints with optimizer state and cursors | 20,929,024 weights, 6 layers, 8 query heads, 4 KV heads, model width 512, FFN width 1,536, context 1,024, vocabulary 4,000 |
| `niyah-native-c11-training-20261119-8b51d0a6` | Selected and last-trained NIYAHCKP v2 files, byte-identical at update 1,244 | 905,856 weights, 2 layers, 4 query heads, 2 KV heads, width 128, FFN width 384, context 256, vocabulary 4,000 |
| `allam-speech-stage-a-v4-tokenrank` | Stage A speech adapter, four learned tensors | Frozen Whisper large-v3 representations, 1,280 features per frame. Groups of 5 frames form 6,400 inputs to a 2,048-unit linear layer, ReLU and a 4,096-output linear layer for frozen ALLaM-7B. The adapter itself has zero attention heads. |

| Checkpoint file | Update | SHA-256 |
|---|---:|---|
| `cuda-stage-0032.ckpt` | 16,448 | `2dfe1485ddc9dc592e5b3620aaba5dccd8999ec0a92c41863a4d07832adc325b` |
| `cuda-stage-0033.ckpt` | 16,960 | `a11399aa4961a79e8aab03053cd7d5ecad0b3e5b60ccc3b5f76d5a50a3f754c6` |
| `cuda-stage-0034.ckpt` | 17,472 | `efc589cabc3062ee0477fe66fb5e83235930172a9699b45acbe17c08f8b9d94b` |
| `selected.ckpt` and `last-trained.ckpt` | 1,244 | `c3d08b7983c70e0f07f9827d480e0c34bec5c57af56e4c2843af18e5f27a2ebd` |
| `speech_adapter_stage_a.pt` | 200 | `fe0b86c0a3c28de94cd01af900ee07714c975e711b5f65a50082270265a0de3a` |

## Starting points for dialect work

**Native text decoder.** Use `niyah_training_receipts/cuda-stage-0034.ckpt` and the `tok.bin` in the 20M run directory for fine-tuning on dialect transcripts. The notebook receipt records 17,472 of 23,780 planned updates. Its effective batch was 8. The checkpoint records a learning rate of 0.0001 and 64 warm-up steps. All three checkpoint and cursor hashes match that receipt. The C engine accepted all five native files through its checkpoint/tokenizer loader and verified their completion records with the corresponding cursors. Both recovered native tokenizers have file SHA-256 `b21c9264d80ae2b2f941a28a3f9f3d039631f5fadc29803e44d20a58c31e530e`.

For new dialect transcript shards, `niyah-train finetune` loads the selected checkpoint weights and initializes a fresh optimizer and dataset cursor. Exact continuation of the original training job uses `resume`, its original dataset identity and the matching cursor. The original 20M run ended at its wall-time limit.

**Speech adapter.** The Stage A receipt records Najdi SADA2022 speech, 300 training rows, 50 development rows, 200 optimizer updates, gradient accumulation of 8 and a learning rate of 0.00002. It optimized aligned versus shuffled speech conditioning with extra weight on early tokens. The source notebook defines the two projections and discards an incomplete trailing group of five frames. The four stored tensor byte lengths match the weights and biases for these projections. The acoustic front end and decoder for this adapter are the two frozen base models named above. A native 512-wide decoder requires a separately compatible acoustic interface. End-to-end native WER and CER are **UNKNOWN**.
