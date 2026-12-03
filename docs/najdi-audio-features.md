<!-- SPDX-License-Identifier: MIT -->

# Najdi Stage A audio feature format

Stage A trained an adapter on the last hidden states of a frozen Whisper large-v3 encoder. The input to that encoder is a 128-channel log-mel spectrogram. The adapter receives five consecutive 1,280-wide encoder states per step.

## Evidence from the recovered checkpoint

The local file `speech_adapter_stage_a.pt` is 86,010,611 bytes. Its SHA-256 is `fe0b86c0a3c28de94cd01af900ee07714c975e711b5f65a50082270265a0de3a`. The first four bytes are `50 4b 03 04`. Inspection of the ZIP directory and the pickle opcodes found four FP32 tensors, little-endian storage and module-version metadata. All archive CRCs passed. The pickle contains no fields for sampling rate, window, hop, mel filters or normalization.

| Tensor | Stored shape |
|---|---|
| `linear1.weight` | 2,048 × 6,400 |
| `linear1.bias` | 2,048 |
| `linear2.weight` | 4,096 × 2,048 |
| `linear2.bias` | 4,096 |

The recovered training script pins `transformers==4.56.2`. It loads `WhisperFeatureExtractor.from_pretrained("openai/whisper-large-v3")`, passes the waveform at 16 kHz with default feature settings, and casts the result to FP16 for the frozen encoder. Its final save writes `adapter.state_dict()`. The script SHA-256 is `193917c3b108bf07d3c270618a24d1852ab33ef14b078a498cc3a9353a8fccf0`. The companion `STAGE_A_RECEIPT.json` SHA-256 is `d8a4a20e9cae1dfecd3408e6078aa57b38185f1bb41909d4bcbc4cc42e57fb5e`.

## Input contract for the C front end

| Parameter | Value and behavior |
|---|---|
| Waveform | Mono float32 at 16,000 Hz. The notebook averages channels for multichannel input. For a source at a different rate it linearly interpolates to `round(input_samples × 16000 / input_rate)` samples with `align_corners=False`. |
| Chunk | Right-pad the waveform with zeros or truncate to 480,000 samples (30 seconds). |
| Window | Periodic Hann, 400 samples (25 ms). The centered STFT uses 200 samples of reflection padding on each side of the prepared waveform. |
| Hop | 160 samples (10 ms, 100 feature frames per second). |
| Spectrum | Unnormalized 400-point real DFT. Use squared magnitudes of all 201 nonnegative-frequency bins, 40 Hz apart. Discard the last STFT time column. |
| Mel filters | 128 triangular filters, 0–8,000 Hz, Slaney frequency scale and Slaney area normalization. |
| Compression and scaling | For mel power `M`, compute `L = log10(max(M, 1e-10))`. Over the whole spectrogram of each individual clip, compute `P = max(L)`. Output `(max(L, P - 8) + 4) / 4`. Dither is zero and waveform z-scoring is disabled. The mel output uses this fixed scaling without per-utterance CMVN. |
| Encoder input | Float32 features in batch × mel × time order. One padded clip gives `[1, 128, 3000]`. The notebook casts these features to FP16 immediately before encoder inference. |

These settings come from the model-specific preprocessing file and the tagged extractor. The publishing history identifies `8a2a8a3` as the change that introduced the preprocessing file. The exact Hub snapshot resolved on the training machine is **UNKNOWN** because the notebook omitted a model revision and the recovered run log does not record one. [Model preprocessing file](https://huggingface.co/openai/whisper-large-v3/blob/8a2a8a3419314d1d44b89aec06271ca4394778f7/preprocessor_config.json) · [Preprocessing file history](https://huggingface.co/openai/whisper-large-v3/commits/main/preprocessor_config.json) · [Transformers 4.56.2 extractor](https://github.com/huggingface/transformers/blob/cd74917ffc3e8f84e4a886052c5ab32b7ac623cc/src/transformers/models/whisper/feature_extraction_whisper.py) · [STFT defaults](https://docs.pytorch.org/docs/stable/generated/torch.stft.html) · [Hann window defaults](https://docs.pytorch.org/docs/stable/generated/torch.hann_window.html)

## Boundary with the adapter

The notebook takes the encoder's last hidden state, trims it to `min(available_states, max(5, ceil(duration_seconds × 50)))`, and caches it in FP16. The adapter drops an incomplete trailing group, concatenates each five states into 6,400 values, then applies the two linear layers with ReLU between them. Each full group yields 4,096 values for ALLaM. The 20M native text checkpoint has a 512-wide decoder. Direct compatibility between the recovered adapter and that decoder would require another learned interface.

## Decision before implementation

For checkpoint compatibility, preserve the 400-point frequency grid, Slaney filters and Whisper log scaling. A direct 512-point FFT changes the grid to 31.25 Hz. A radix-2 implementation can compute the exact 400-point DFT via Bluestein convolution with 1,024 points internally. A mixed-radix 400-point FFT is another option. HTK filters and per-utterance z-scoring can be exposed as independent DSP operations. Under the training formula an all-zero clip produces a constant of approximately `-1.5`, which provides an analytical check for the compatible mode.
