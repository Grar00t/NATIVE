# Nexus Phase 1a: INT8 attention kernels (spec v0.2)

Status: the section 11 decisions were accepted on 2026-12-07. Milestone 1
(K2) is implemented in `asm/src/attn_qk.s` and verified by
`asm/src/nexus_verify_qk.s`. Milestone 2 (K3) is implemented in
`asm/src/attn_softmax.s` and verified by `asm/src/nexus_verify_softmax.s`.
`make verify-nexus-mutants` covers both. K1, K4 and K5 are not implemented
yet.

Revision 0.2 (milestone 2) corrects K3. In v0.1 the exponential had 15
fractional bits. Each `e` truncates to an integer, so up to 255 keys just below
the cutoff each lost almost one unit. On such a row the error reached 0.0077
per element, above the 0.001 that section 7 requires (section 9). v0.2 keeps
22 bits; the output format, the contract and every closed-form value are
unchanged. Every number in section 9 was measured on
2026-12-07 on an AMX-INT8 host, with scratch prototypes unless the row names
a repository verifier; section 10 is an estimate to be replaced by
measurement.

## 1. Decisions

1. Attention runs on an integer pipeline: INT8 Q, K and V, INT32 scores,
   integer softmax, 16-bit probabilities. Integer sums do not depend on
   reduction order, so scalar, AVX2 and AMX results can be compared bit for bit.
2. AMX computes only the three matrix products: projections, Q·Kᵀ and P·V.
   AMX has no exponential or division. Softmax runs on vector units and is
   verified by scalar/AVX2 equality, exact properties and an x87 accuracy
   oracle.
3. Probabilities are 16 bits (P16), split into high and low bytes for two
   TDPBUSD passes. u8 probabilities are rejected: up to 3.1% attention-output
   error at T=256 (section 9).
4. The cache layouts are written by the projection epilogue. K is stored as a
   dword transpose per 16-key block and V in VNNI layout, so Q·Kᵀ and P·V load
   tiles without repacking.
5. Phase 1a limits: head dimension 64; T a multiple of 16, at most 256; one
   head per call; causal mask optional.
6. LayerNorm is a separate spec (1b). It needs an integer square root and has
   its own verification cases.

## 2. Current repository state

| Item | Location | Relevance |
|---|---|---|
| AMX INT8 GEMM 16×64·64×16, verified against scalar and AVX2 | `asm/src/tile_kernels.s`, `tile_kernels_i8.s`, `nexus_verify.s` | Pattern and harness this spec extends |
| CPUID/XCR0 decoding and dispatch policy | `asm/src/tensor_dispatch.s` | Reuse unchanged |
| AMX tile-register allocation by interval colouring | `asm/src/tile_allocator.s` | Compiler path (Phase 3), not used here |
| VNNI packing `P[g,4j+l] = B[4g+l,j]` | `asm/src/tensor_runtime.s` | Same layout as V and W below |
| FP32 one-head attention with x87 `F2XM1`/`FSCALE` softmax | `asm/src/attention_lm.s` | Precedent for the x87 oracle; FP32, not bit-exact |
| Direct ELF64 output for scalar programs | `lang/src/codegen.c` | Phase 3 starts here; `niyahc-tile` still emits assembler text |
| XML ISA specification | none | Phase 3 must define it first |

## 3. Where the blueprint cannot hold as written

| Blueprint item | Finding | This spec |
|---|---|---|
| Scalar → AVX2 → AMX for every kernel | AMX instructions configure, load, store and zero tiles and compute dot products; none computes exp or division | Three paths for the GEMMs, two paths plus oracle for softmax |
| Bit-perfect matching | FP32 sums change with reduction order and FMA contraction | Integer pipeline |
| Identical binaries under gcc/as and clang | False today: GNU as gives `.text` alignment 1, LLVM gives 4, and the linked padding differs (2,144 vs 2,149 bytes for `nexus_verify`). Instruction bytes per object are identical | Rule T1 in section 7 makes the ELF byte-identical (measured) |
| 64-byte alignment for tiled data | Required for performance; TILELOADD and VMOVDQU do not fault on misalignment | Kept as a rule; the verifier allocates every buffer at 64 bytes |
| Telemetry in the auditor (Phase 4) | `make check-no-telemetry` rejects network code without a reviewed entry (`docs/privacy.md`) | Phase 4 must write local records only |

## 4. Data contracts

All matrices are row-major and every buffer starts on a 64-byte boundary.

| Name | Type | Shape | Layout |
|---|---|---|---|
| X | int8 | 16 × D, D a multiple of 64 | row-major |
| Wq, Wk, Wv | int8 | D × 64 | VNNI: `Wp[k/4][4n + k%4] = W[k][n]`, 16·(D/64) rows of 256 bytes |
| Q | int8 | 16 × 64 | row-major, one tile |
| K cache | int8 | T × 64 | per 16-key block b: `Kt[b][g][4n + l] = K[16b + n][4g + l]` (dword transpose, 1 KiB tile) |
| V cache | int8 | T × 64 | VNNI: `Vp[j/4][4d + j%4] = V[j][d]`, T/4 rows of 256 bytes |
| S | int32 | 16 × T | row-major |
| P16 | uint16 | 16 × T | row-major; split `P_hi = p >> 8`, `P_lo = p & 255` as two uint8 16 × T planes |
| O | int32 | 16 × 64 | row-major, plus per-row `Σp16` (uint32) |

Value ranges: |S| ≤ 64·128·128 = 1,048,576, so S ∈ [−1,040,384, 1,048,576]
and `t = max − s` ≤ 2,088,960 < 2²¹. |O| ≤ (65535 + 129)·128 = 8,404,992.

Requantization, int32 to int8, used by the projection epilogue:
`q = clamp((acc·M + 2^(sh−1)) >> sh, −127, 127)`. The product is 64 bits and
the shift arithmetic, so ties round toward +∞. AVX2 uses `vpmuldq`; scalar
uses `imul r64`.

Softmax layer constant: `β = α·log2(e)·256`, where α is the real-logit scale
of one score unit. It is encoded as `M = round(β·2¹⁹)`, and `M` must lie in
[2¹⁴, 2³⁰). A call with `M` outside that range exits 64. (In v0.1 the lower
bound kept the error below 0.0014; with 22 bits the error measured at M = 194
is 0.000016, so the bound is now only the accepted contract.)
`TCLAMP = ceil(5888·2¹⁹ / M)`: the smallest t whose v reaches 5888 = 23·256,
where e becomes 0.

## 5. Kernels

Each kernel has a scalar, an AVX2 and (where marked) an AMX entry point with
the same signature and SysV registers. Every output byte is written on every
call.

### K1: projection `nx_proj_i8` (scalar, AVX2, AMX)

Computes `acc = X·W` and requantizes. Q is written row-major, K into the
K-cache block layout and V into the VNNI layout. AVX2 uses `vpmovsxbw` +
`vpmaddwd`.

### K2: scores `nx_qk_i8` (scalar, AVX2, AMX)

`S[i][n] = Σ_d Q[i][d]·K[n][d]`. AMX: one TDPBSSD per 16-key block, because
head dimension 64 is exactly one K step.

### K3: softmax `nx_softmax_{scalar,avx2}_p16` (scalar, AVX2)

Registers: RDI = S (16 × T int32), RSI = P (16 × T uint16, output), EDX = T,
ECX = M, R8D = position q0 of query row 0 when causal, or 0xFFFFFFFF for no
mask. Row i sees keys j ≤ q0 + i, so a causal call needs q0 + 16 ≤ T. EAX
returns 0, or 64 without writing when T, M or q0 is outside the contract. K3
writes P16 only; splitting it into `P_hi` and `P_lo` belongs to K4.

Per row, over unmasked keys:

1. `m = max s[j]` (exact).
2. `t = min(m − s[j], TCLAMP)`; `v = (t·M + 2¹⁸) >> 19`. Over every M in
   the contract, `t·M + 2¹⁸` ≤ 4,116,272,468 < 2³², and at t = TCLAMP it is
   at least 3,087,269,888 > 2³¹. Every path therefore uses unsigned 32-bit
   arithmetic and a logical shift (`shr`, `vpsrld`).
3. `q = v >> 8`, `r = v & 255`; `e = LUT[r] >> q`. v ≤ 7,936, so q ≤ 30 and
   the scalar `shr` count never wraps. A clamped element has q ≥ 23, so e = 0.
   Masked: `e = 0`.
4. `sum = Σ e`. Here 2²² ≤ sum ≤ 2³⁰.
5. `R = floor((65535·2³⁷) / sum)`, one 64-bit `div` per row. R < 2³¹.
6. `p = (e·R + 2³⁶) >> 37`. The product is below 2⁵³ (`vpmuludq` on AVX2),
   and p ≤ 65535 without clamping because e ≤ sum.

`LUT[r] = floor(2²²·2^(−r/256) + 1/2)` for r = 0…255: 256 constant dwords
in the assembly source, with LUT[0] = 4,194,304 and LUT[255] = 2,102,838.
AVX2 reads it with `vpgatherdd`.

### K4: output `nx_pv_p16` (scalar, AVX2, AMX)

`O[i][d] = Σ_j p[i][j]·V[j][d]`. The scalar path computes this sum directly.
AVX2 and AMX compute `256·(P_hi·V) + P_lo·V`; on AMX that is TDPBUSD (u8 × s8)
twice. AVX2 widens with `vpmovzxbw` + `vpmaddwd`. `vpmaddubsw` is forbidden:
it saturates at 2·255·127 > 32767.

### K5: head `nx_attn_head` (composite)

K1 → K2 → K3 → K4 for one 16-query block. It is verified bit-exact across
paths and against the x87 reference.

### Cross-path traps the verifier must cover

| Trap | Consequence |
|---|---|
| Scalar `shr r32, cl` masks the count to 5 bits; `vpsrlvd` returns 0 for counts ≥ 32 | Unreachable while TCLAMP holds (q ≤ 30) |
| Step 2 sum above 2³¹ (v ≥ 4,096) | `vpsrad` sign-extends it, so q ≥ 32 and `vpsrlvd` returns e = 0 where an unclamped v in 4,096…5,887 has e up to 64. On the scalar path `sar` is equivalent: it subtracts 2¹³ from v, which leaves r and the 5-bit `shr` count unchanged |
| `vpmaddubsw` saturation | Forbidden in K4 (above) |
| Arithmetic vs logical shift in requantization | Tie cases at negative accumulators |

## 6. AMX tile mapping

LDTILECFG uses palette 1, with all eight tiles at 16 rows × 64 bytes. One
64-byte configuration serves K1, K2 and K4.

| Kernel | tmm0–tmm3 | tmm4 | tmm5 | tmm6 | tmm7 | Per step |
|---|---|---|---|---|---|---|
| K1 (N = 64) | C[0:16, 16c:16c+16], c = 0…3 | A = X[:, 64k:64k+64] | B (Wp, stride 256) | B | — | 4 TDPBSSD per 64 of D |
| K2 | C = S for key blocks 4b…4b+3 | A = Q (loaded once) | B = Kt block | B = Kt block | — | 4 TDPBSSD per 64 keys |
| K4, dims 32h…32h+31 | C_hi[0:16], C_hi[16:32], C_lo[0:16], C_lo[16:32] | A = P_hi[:, 64k:64k+64] | A = P_lo | B = Vp cols 128h…+63 | B = Vp cols 128h+64…+127 | 4 TDPBUSD per 64 keys, 2 halves |

The K4 epilogue computes `(C_hi << 8) + C_lo` with AVX2 after TILESTORED to
a 64-byte-aligned scratch buffer. Every kernel ends with TILERELEASE.
`nx_amx_enable` (ARCH_REQ_XCOMP_PERM) runs once per process before the first
tile instruction.

## 7. Verification plan (`make verify-nexus`)

Common rules, as in `nexus_verify.s`:
- Raw syscalls and a fixed-seed xorshift64 generator.
- Every output buffer is poisoned with 0xA5 before each call.
- Exit 0 means every path matched. Exit 1 means a mismatch, and the message
  names the case, the output index and the path. Exit 64 means a contract
  violation, 74 a write failure, 77 a missing ISA.
- `NEXUS_REQUIRE_AMX=1` makes exit 77 fail.

| Kernel | Closed-form cases (expected value from the formula, not a kernel) | Property cases | Random |
|---|---|---|---|
| K2 | Q = K = −128 → 1,048,576; Q = 127, K = −128 → −1,040,384; Q = K = 127 → 1,032,256; Q = 0 → 0. Probe: `Q[i][d] = [d = i]` gives `S[i][n] = K[n][i]`, which exposes any K-layout or lane error | — | 4,096, half restricted to {−128, 127} |
| K3 | Uniform row: p = 4096, 1024, 256 for T = 16, 64, 256 (Σ = 65536). Two-way tie at max: 32768 each. Three-way tie: 21845 each. One-hot (t = 2,088,960 ≥ TCLAMP): p₀ = 65535, rest 0. Causal query 0: p₀ = 65535. Exponent grid at M = 2¹⁹, where v = t: two-key rows for every v in 0…5,888 (every r for q = 0…22, then the first clamped v) check `e = LUT[r] >> q` against p computed by the verifier from steps 4–6 | Shift invariance (s + c) and row reversal are exact; s_j ≥ s_k ⇒ p_j ≥ p_k; \|Σp − 65535\| ≤ T/2 + 1; masked p = 0 | 4,096 per T in {16, 64, 256}, at M = 2¹⁴, 2²², 2³⁰−1 |
| K3 oracle | `LUT[r]` against x87 `F2XM1`: \|LUT − 2²²·2^(−r/256)\| ≤ 0.5 | \|p/65535 − softmax_f64\| ≤ 0.001 per element | Same rows |
| K4 | One-hot p = 65535 on key 0 with V row 0 = −128 → O = −8,388,480 (hi = lo = 255). Probe: one-hot p per query gives `O[i] = 65535·V[j]` | — | 4,096 |
| K1 | X = W = −128, D = 64 → acc = 1,048,576 before requantization; saturation to ±127, never −128; tie cases `(±1·1 + 1) >> 1` = 1 and 0; probe: X unit rows reproduce W columns | — | 4,096 |
| K5 | — | Output against an x87 f64 reference on dequantized inputs: error ≤ 0.0015 of the V range | 1,024 heads at T = 16, 64, 256 |

The thresholds are about twice the measured maxima in section 9.

Required mutants: each must make `verify-nexus` fail, under both assemblers.
- K-cache lane swap.
- V VNNI row or column swap.
- `P_hi` and `P_lo` exchanged.
- A dropped TILESTORED in each kernel.
- TDPBUSD replaced with TDPBSSD.
- `vpmaddubsw` substituted in K4.
- TCLAMP clamp removed in step 2.
- Step 2 shift changed to arithmetic on AVX2. On the scalar path the change
  is equivalent (section 5 traps), so no input can expose it.
- Causal mask off by one.
- Requantization shift changed to logical.
- R computed from `sum − 1`.
- `LUT[k]` off by one for some k.
- Rounding constant removed in step 2 or step 6.

Toolchain rule T1 (`make verify-nexus-toolchains`): every section in every
verifier source starts with `.balign 64`, and branches inside a file target
local `.L` labels (LLVM keeps a rel32 branch to a global symbol that GNU as
relaxes to rel8). Commutative two-byte-VEX instructions name ymm8–ymm15 as
the first source, because LLVM swaps the sources to reach the shorter VEX
prefix and GNU as does not. The verifiers avoid `repe cmpsw`, whose two
prefixes the assemblers emit in different orders. Objects come from
`$(CC) -c` and are linked by one `ld -static -nostdlib --build-id=none
-z noexecstack` command, not the compiler driver. The target builds with GNU as and with clang and compares the ELF
files with `cmp`. `tile_kernels.s` carries this as a recorded local change;
its upstream hash is kept in `docs/imports.tsv`.

## 8. Milestones

Each milestone ships green on `make check-host`, under gcc/as and clang, with
its mutants caught.

1. K2 with the K-cache layout. This is the smallest piece and fixes the layout
   contract.
2. K3, with the LUT, the x87 oracle and the contract check on M.
3. K4 with the hi/lo split.
4. K1 with layout-writing epilogues.
5. K5, plus per-stage cycle counts (`rdtsc` around each stage, 1,000 runs, median).

## 9. Measured evidence

Scratch prototypes in hosted C (f64 reference via libm), not repository
code, except the rows that name a repository verifier or mutant.

| Check | Result |
|---|---|
| Q·Kᵀ with dword-transposed K via TDPBSSD; P·V with VNNI V via TDPBUSD, 1,000 random rounds against a scalar loop | 0 mismatches |
| Softmax step 2 at t = TCLAMP, exhaustive over all 1,073,725,440 values of M | t·M + 2¹⁸ from 3,087,269,888 to 4,116,272,468; q from 23 to 30 |
| Softmax steps 4–5, from the formulas | sum ≤ 256·2²² = 2³⁰; R ≤ 65535·2³⁷/2²² = 2,147,450,880 < 2³¹ |
| Shift invariance (s − 1000), 360,000 rows | exact |
| Per-element error, one key at the max and 255 at v = 3,841, M = 2¹⁹: v0.1 / v0.2 | 0.0077 / 0.000041 |
| Per-element error, 400,000 random and adversarial rows, T 16–256, M over the contract: v0.1 / v0.2 | max 0.0077 / 0.00036 |
| Per-element error, v0.2, 20,000 random rows at T = 256 for M = 194 (outside the contract), 2¹⁴, 2²², 2³⁰−1 | max 0.000016, 0.00036, 0.000009, 0.000008 |
| `nexus_verify_softmax`: 12,288 random cases of 16 rows at T = 16, 64, 256 and M = 2¹⁴, 2²², 2³⁰−1, a quarter causal, against an x87 softmax | max 0.000412 per element |
| Scalar step 2 `shr` replaced by `sar` (mutant) | survives under both assemblers; equivalent, as shown in section 5 |
| v0.1 only: \|Σp16 − 65535\|, worst observed | 72 at T = 256 (bound 129) |
| v0.1 only: reciprocal step against exact rounded division | differs on 48 of 20,160,000 elements; the step is the definition |
| Attention output error / 128, α = 10⁻⁴: P8 ÷ 255 | max 0.0315, mean 0.0024 at T = 256 |
| Same, P8 ÷ Σp | max 0.0333, mean 0.0026 at T = 256 |
| Same, P16 ÷ Σp (v0.1 numerics) | max 0.00067, mean 0.00005 at T = 256 |
| gcc/as against clang `.text` per object | identical bytes |
| Linked ELF, current rules / rule T1 | differs / identical |

## 10. Cost estimate (to be replaced by milestone 5 measurements)

One 16-query block at T = 256 and head dimension 64 is 262,144 MACs for Q·Kᵀ
and 524,288 for P·V (two passes). At Intel's published peak of 2,048 INT8
operations per cycle per core, that is about 768 cycles. Softmax over 4,096
elements with a gather per 8 lanes is expected to take several times longer.
If measurement confirms this, softmax rather than the GEMMs is the stage to
optimize: an AVX-512 path with `vpermi2w` lookups, or a fused online softmax.

## 11. Decisions (accepted 2026-12-07)

1. Accept integer attention (section 1) as the Phase 1 numeric model. The
   FP32 engine remains the reference model and is compared by tolerance only.
2. Allow the recorded local edit to `asm/src/tile_kernels.s` needed for rule T1.
3. Confirm the Phase 1a limits: head dimension 64 and T ≤ 256.
