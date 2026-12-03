# CUDA text generation benchmark

The original benchmark at `e571c1b` requested 32 new tokens from a randomly initialized model using greedy decoding. On the RTX 3060 it emitted 22 and exited at the fixed-count assertion. The CPU and CUDA generators produced the same sequence. Positions 15 through 22 were all ID 1447, which triggered `SINGLE_TOKEN_LOOP` on the eighth occurrence.

| Diagnostic on the original greedy run | Observation |
|---|---|
| Raw vocabulary entropy, before sampling | 8.300590–8.301010 nats across 22 steps and 4,096 logits per step. The guard floor is 0.05 nats. |
| Largest token probability | 0.0459%–0.0528%. The winning logit repeatedly belonged to the same ID while probability mass remained spread across the vocabulary. |
| Shifted-exponential sums in attention | All 1,392 were finite and positive, spanning 1.00000–28.64102. The probe covered 29 decoder positions × 6 layers × 8 heads. |
| CPU/CUDA agreement | All 90,112 pairs of logits were finite. The largest absolute difference in the traces was approximately 5.96 × 10⁻⁷. The stop reason and all emitted IDs matched. |

The harness now times greedy and seeded categorical generation separately through `niyah_cuda_generate_ex`. Greedy measures the original workload through its natural stop. Categorical sampling at temperature 1 and seed 1 supplies a reproducible 32-token workload and includes the host-side sampling cost. Raising the loop threshold would change how applications handle repeated output. The correction is confined to the benchmark and its test registration.

Both workloads use the same eight-token prompt and the original model seed 987654321. An untimed warm-up establishes the expected sequence. Each of five measured repetitions starts from an empty cache and must reproduce the warm-up IDs, count, cache position and stop reason. The categorical workload must reach its token budget with at least 16 distinct IDs. The executable prints the IDs for comparison across launches. Timing covers prefill, per-token device-to-host completion and sampling. Reported generation throughput divides actual emitted tokens by elapsed wall time. Decoder throughput counts positions actually processed in the KV cache.

## RTX 3060 results

Three separate launches of the uninstrumented Release executable on 3 December 2026 produced identical IDs. Rates below are in tokens per second. The decode row measures tokens processed. The generation rows measure new tokens emitted.

| Workload | Emitted per run | Distinct IDs | Decoder steps per run | Stop | Run 1 | Run 2 | Run 3 | Median |
|---|---:|---:|---:|---|---:|---:|---:|---:|
| Fixed token decode | — | — | 64 | Fixed input | 1,733.89 | 1,760.36 | 1,791.07 | 1,760.36 |
| Greedy generation | 22 | 6 | 29 | SINGLE_TOKEN_LOOP | 1,521.01 | 1,521.36 | 1,599.98 | 1,521.36 |
| Categorical generation | 32 | 32 | 40 | TOKEN_BUDGET | 1,487.91 | 1,489.51 | 1,477.45 | 1,487.91 |

The last greedy token trips the guard before it is fed back into the decoder. The cache therefore contains eight prompt positions and 21 generated positions. An additional run under `RestrictAddressFamilies=AF_UNIX` reproduced both token sequences. These timings describe the benchmark's initialized text model. Speech throughput and transcription accuracy are **UNKNOWN**.

## Reproduction

From the repository root on the configured workstation, run

```sh
cmake --build build/phase1-gpu --parallel 2
env -u NIYAH_SAMPLER_TRACE build/phase1-gpu/niyah-cuda-generation-bench
sh tests/check-engine.sh build/phase1-gpu model/build
```

The suite passed all 69 tests from the Phase 1 log and the new `niyah_cuda_generation_benchmark` test. Workstation logs, diagnostic traces and the temporary instrumentation are under `build/phase2-evidence/generation-20261203/`.
