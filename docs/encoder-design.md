<!-- SPDX-License-Identifier: MIT -->
# Acoustic conditioning for the 512-wide native decoder

**Decision.** Use a learned affine projection from the recovered Najdi adapter into the native decoder's input embedding space. Feed each projected row into causal self-attention at its own position. The `audio-smoke` diagnostic exercises this interface with zero rows. Speech recognition is available through `niyah transcribe`, which feeds native log-mel features to a local Whisper encoder and speech decoder. A trained native projection is still required for direct conditioning of the NIYAH text decoder.

## Tensor and timing contract

| Boundary | Type and layout for one utterance |
|---|---|
| Audio front end | Contiguous FP32 mel-major [128, 3000]. Carry the unpadded 16 kHz sample count separately. |
| Frozen Whisper large-v3 | Cast the features to FP16 [1, 128, 3000]. The time stride gives 1,500 hidden states of width 1,280. Retain T = min(1500, max(5, ceil(samples / 320))). |
| Najdi adapter | Group floor(T / 5) runs of five consecutive FP16 states. Cast the flattened 6,400 elements to FP32 for Linear(6400, 2048), ReLU, Linear(2048, 4096). Drop the trailing incomplete group. |
| Native projection | For each FP32 adapter row a, compute y = W a + b with W[512, 4096] and b[512]. The projected prefix is contiguous FP32 [steps, 512]. |
| Native decoder | BOS, chronological projected rows, then generated text tokens. Every prefix position consumes one KV slot and participates in the normal attention and RoPE computation. Text logits are sampled after the last acoustic row. |

The input accepts up to 480,000 samples. One second yields ten acoustic positions. At thirty seconds the text checkpoint's 1,024-position window fits one BOS, 300 rows and up to 723 generated tokens. Duration comes from the sample count even for silence. The ABI takes capacities in floats and uses caller-owned host buffers. The stub uses the same shapes for both device settings.

The recovered training code used a textual ALLaM prefix before speech, followed by target embeddings. The native BOS is the prefix chosen for this interface. Future projection training must use this ordering and the native tokenizer. The learned conditioning is a continuous prefix. It requires neither a CTC blank nor cross-attention weights in the text checkpoint. [Recovered preprocessing and adapter evidence](najdi-audio-features.md) · [Encoder ABI](../engine/include/niyah/encoder.h)

## Projection alternatives

| Option | Expected effect | Cost and implementation |
|---|---|---|
| **A. Learned affine map, selected** | All 4,096 input coordinates can contribute to every native coordinate. Paired Najdi audio and transcripts supply supervision in the decoder's own representation. Held-out WER and CER are **UNKNOWN**. | Train 2,097,664 parameters. Inference is one dense matrix-vector product plus bias per acoustic step. |
| B. Fixed random projection | Random embeddings can approximately preserve pairwise distances on a finite set under the dimensionality and distortion conditions of Johnson–Lindenstrauss. That property provides no alignment with the native decoder's learned axes or token probabilities. | No fitting. A dense implementation still stores or reproducibly constructs the matrix and multiplies every row. Useful as an evaluation control. |
| C. First 512 coordinates | Retains one eighth of the coordinates. The recovered checkpoint supplies no ranking that gives these coordinates special meaning. | Requires a slice or copy and no trainable parameters. Useful as a low-cost ablation. |

The geometry result concerns distances. A frozen causal LM can attend to learned continuous prefixes, which motivates testing supervised conditioning here. Neither reference measures this model's speech accuracy. [Dasgupta and Gupta](https://cseweb.ucsd.edu/~dasgupta/papers/jl.pdf) · [Li and Liang](https://aclanthology.org/2021.acl-long.353/)

## Training on the 12 GiB RTX 3060

Cache the frozen adapter's 4,096-wide outputs offline and train the projection with the 20,929,024-parameter text decoder frozen. Teacher-force the reference transcript and score only its target positions. Keep the gradient path through the decoder to the acoustic prefix. A full-length cached FP32 adapter output is 4.69 MiB per utterance. The decoder's FP32 weights occupy 79.84 MiB. Projection parameters, gradients and both FP32 Adam moments occupy 32.01 MiB combined. These figures exclude activations, framework workspace and allocator overhead. This makes a small-batch projection run feasible by parameter storage. Actual peak VRAM, training speed and recognition quality are **UNKNOWN** until measured. Split by speaker and compare held-out WER/CER and aligned versus shuffled audio with a fixed text normalization rule.

## Weight identity and lifecycle

The recovered file `speech_adapter_stage_a.pt` has SHA-256 `fe0b86c0a3c28de94cd01af900ee07714c975e711b5f65a50082270265a0de3a`. Its four FP32 tensors are the weights and biases of the two adapter matrices. The standalone Whisper encoder and the native projection require separate weights. The CLI can check that the requested local adapter file is readable. The stub performs no tensor loading, and its text output demonstrates execution only.

For a future weighted backend, store the projection as a versioned local binary containing a magic value, format version, little-endian FP32 dtype, declared tensor dimensions and payload length, followed by row-major W and b. Bind it to the SHA-256 identities of the Whisper, adapter and native text checkpoints and tokenizer. Reject a binding, shape or length mismatch before inference. The existing native checkpoint loader already verifies the tokenizer binding. A CTC label vocabulary and blank ID are inapplicable to this continuous-prefix contract.

## Offline transcription

Build the engine with an installed whisper.cpp CMake package. The workstation used v1.9.6 at `96ec4d9823e9d0211944172da35f9f29134af990`. For a private Linux shared-library prefix, configure whisper.cpp with `-DCMAKE_INSTALL_RPATH='$ORIGIN'` so its sibling libraries resolve when the shell has no library path override. Pass the installation prefix to the native build. The build performs no model downloads.

```sh
cmake -S engine -B build/asr -DNIYAH_AUDIO_ENABLED=ON -DNIYAH_ENABLE_WHISPER=ON \
  -DCMAKE_PREFIX_PATH="$WHISPER_PREFIX" -DCMAKE_BUILD_TYPE=Release
cmake --build build/asr --target niyah_cli --parallel 2
build/asr/niyah transcribe --audio speech.wav --model "$WHISPER_GGML_MODEL" --language ar
```

The input is mono PCM16 WAVE. The C11 reader resamples to 16 kHz, computes one continuous log-mel spectrogram across the whole recording and supplies its true duration to the decoder. A final window of right padding supports seeks near the end of the file. Audio stays on the machine. The model determines whether 80 or 128 mel bands are needed. Use `--language auto` for language detection, `--device cpu` to require CPU inference and `--format srt` for timed captions. The default device policy allows the installed backend to use a GPU. The writer drops timestamps that cover only exact digital silence and trims fully silent frames from the ends of a caption. Background sound, singing and foreign technical terms still require review. For a compressed or stereo source, convert it locally with `ffmpeg -i input.mp3 -ac 1 -ar 16000 -c:a pcm_s16le speech.wav`.

To use recognized speech as the prompt for the native text decoder, save the transcript and pass its exact bytes through the existing tokenizer and context checks. An empty transcript stops the command chain. Long transcripts can reach the selected text model's context limit even when audio recognition succeeds.

For a model trained on a different feature grid, the C11 API exposes left-aligned frames with selectable window length, hop and end padding through `niyah_audio_frame_count` and `niyah_audio_frame_extract`. Use `niyah_audio_cmvn` on mel-major features for models trained with per-utterance mean and variance normalization. Pass the real frame count to exclude padding and the training-set band statistics for short or nearly constant inputs. Whisper transcription uses its own trained grid and log scaling.

```sh
build/asr/niyah transcribe --audio speech.wav --model "$WHISPER_GGML_MODEL" > speech.txt &&
  build/asr/niyah run --prompt-file speech.txt --tokenizer "$NIYAH_TOKENIZER" \
    --checkpoint "$NIYAH_CHECKPOINT" --max-new-tokens 8
```

To run the weighted recognition test, configure `NIYAH_ASR_TEST_MODEL` to a local GGML model that supports English and `NIYAH_ASR_TEST_WAV` to the upstream `samples/jfk.wav`. The test checks words in the decoded recording and empty output on exact digital silence. The default engine test suite runs without downloading either file. [whisper.cpp](https://github.com/ggml-org/whisper.cpp)

## Native continuous-prefix diagnostic

```sh
root=checkpoints/niyah-native-20m-full-200k-c11-cuda-training
adapter=checkpoints/allam-speech-stage-a-v4-tokenrank/allam-speech-stage-a/speech_adapter_stage_a.pt
build/phase1-gpu/niyah audio-smoke --audio engine/tests/fixtures/audio/sine_440hz.wav \
  --checkpoint "$root/niyah_training_receipts/cuda-stage-0034.ckpt" --adapter "$adapter"
```

The diagnostic's default text backend is CPU with a four-token greedy budget. `--backend cuda` runs the text decoder on the GPU. The acoustic stub produces host FP32 zeros in either case. Use `--max-new-tokens`, `--temperature` and `--seed` to control generation. The CLI first looks for `tok.bin` beside the checkpoint and then in its parent directory. `--tokenizer FILE` selects a specific local tokenizer. Stdout carries the decoded text bytes. Stderr identifies the stub, loaded weights, number of acoustic and cached prefix positions, generated token count and stop reason.

## Workstation verification

The one-second 440 Hz fixture and the recovered `cuda-stage-0034.ckpt` produced ten acoustic rows, eleven prefilled positions and four generated tokens with the default budget. The CPU and CUDA text decoders both reached the token budget. A 30-second silent WAV on CUDA produced 300 acoustic rows and 301 prefilled positions. On CPU, one-second silence and tone yielded identical text bytes, as required by the zero stub. These runs exercise the real tokenizer and text weights.

The decode tests also pass learned token embeddings as external rows and compare logits with the ordinary token path. They then replace a row and check that a later token's logits change. This exercises conditioning independently of the zero stub.
