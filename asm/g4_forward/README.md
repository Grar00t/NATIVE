# g4_forward

Gemma 4 31B (google/gemma-4-31B-it) forward pass in x86-64 assembly: AVX2/FMA,
x87 for exp/sin/cos, raw Linux syscalls, no libc. BF16 weights are read in
place from the two safetensors shards; activations are FP32.

    make
    python3 gen_table.py SHARD1 SHARD2 > g4_table.s   # only if the shards change
    ./g4_forward SHARD1 SHARD2 60 < tokens.u32 > logits.f32
    python3 reference.py SHARD1 SHARD2 60 tokens.u32 ref.f64
    python3 compare_logits.py logits.f32 ref.f64

Result on "The capital of Saudi Arabia is" (7 tokens with BOS):

    logits relative error: 8.96e-07
    asm       top 5: 145339:26.9019  5213:24.8898  1390:21.2890  630:19.0397  108:18.1596
    reference top 5: 145339:26.9019  5213:24.8898  1390:21.2890  630:19.0397  108:18.1596

Token 145339 is " Riyadh". The first 6 layers alone match at 2.80e-07.

Time is disk-bound: about 8.5 s per layer from a USB drive at ~120 MB/s,
against about 0.4 s of computation. Reading the next layer ahead with
madvise(MADV_WILLNEED) was measured and gave no gain, so it is not used.

Limits: up to 32 tokens, causal attention only (the 1024-token sliding
window never applies at that length), one prompt pass, no KV cache.
