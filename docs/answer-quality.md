# Whisper-text answer quality

The native text decoder answered 0 of the original 6 questions correctly. Three additional questions were fixed before the expanded run. The combined score was 0/9. Both runs used the same two recordings. These measurements cover the Whisper-text fallback and this question set.

| Corpus | Original questions | Expanded questions | Correct |
|---|---:|---:|---:|
| JFK sample, English | 3 | 6 | 0 |
| Push to Main, Arabic and English | 3 | 3 | 0 |

## How the score was calculated

1. Transcribe the local JFK PCM with Whisper large-v3-turbo Q5_0 and English selected. For the second recording, read the frozen private SRT. The receipt records the SHA-256 of both inputs to the question stage.
2. For each JFK question, use the full decoded passage. For an SRT question, use the specified inclusive cue range and join cue text with one space. Form the UTF-8 prompt as the passage, two LF characters, the question and one LF character.
3. Run the native 20M text checkpoint with the recorded tokenizer on CPU. Use greedy decoding at temperature 0, seed 1 and a limit of 12 new tokens.
4. Apply Unicode NFC and casefold to the emitted answer and each accepted answer. Fold أ, إ and آ to ا and ى to ي. Remove tatweel and Arabic combining marks. Replace all remaining non-alphanumeric characters with word boundaries. Compare the complete token sequences. Invalid UTF-8 counts as incorrect.
5. Score every question, including guarded generations. The first six records reproduce the original score. In this run, two of the first six and four of the nine returned exit 20. All four reported `ENTROPY_FLOOR`. Three generations reached `TOKEN_BUDGET` and two reached `EOS`.

The corpus includes the questions, accepted answers, cue intervals by number and per-question results. Each record includes byte counts and hashes for replay with the local audio and model files. [Machine-readable corpus and results](../tests/data/whisper-text-answers.v2.json)
