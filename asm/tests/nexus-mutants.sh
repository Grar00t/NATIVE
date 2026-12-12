#!/bin/sh
# Mutation check for the nexus verifiers. Each mutant changes exactly one
# source line in a scratch copy; the verifier built from it must exit with a
# status other than 0 or 77 under every compiler driver in NEXUS_MUTANT_CCS
# (default "cc clang"). Exit 0: every mutant caught. 1: a mutant survived or
# could not be applied. 77: the unmutated verifier lacks AVX2 or AMX here,
# so AVX2 and AMX mutants cannot be judged.
set -eu
cd "$(dirname "$0")/.."
ccs=${NEXUS_MUTANT_CCS:-"cc clang"}
flags="-nostdlib -static -no-pie -Wl,--build-id=none,-z,noexecstack"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

sources() {
    case $1 in
        gemm) echo "nexus_verify.s nexus_report.s tile_kernels.s tile_kernels_i8.s" ;;
        qk) echo "nexus_verify_qk.s nexus_report.s tile_kernels.s attn_qk.s" ;;
        softmax) echo "nexus_verify_softmax.s nexus_report.s tile_kernels.s attn_softmax.s" ;;
    esac
}

# build <verifier> <cc> <source dir> <output>
build() {
    b_cc=$2 b_out=$4 b_files=
    for f in $(sources "$1"); do b_files="$b_files $3/$f"; done
    # shellcheck disable=SC2086
    "$b_cc" $flags -o "$b_out" $b_files 2> "$tmp/build.log"
}

for cc in $ccs; do
    for v in gemm qk softmax; do
        build "$v" "$cc" src "$tmp/base"
        rc=0; "$tmp/base" > /dev/null || rc=$?
        if [ "$rc" -eq 77 ]; then echo "nexus-mutants: $v verifier lacks AVX2 or AMX under $cc"; exit 77; fi
        if [ "$rc" -ne 0 ]; then echo "nexus-mutants: unmutated $v verifier fails under $cc (exit $rc)"; exit 1; fi
    done
done

# verifier @ file @ sed program @ description
mutants='gemm@tile_kernels_i8.s@s/movsx r11d,byte ptr \[rsi+r11\]/movzx r11d,byte ptr [rsi+r11]/@scalar GEMM reads B unsigned
gemm@tile_kernels_i8.s@s/movsx r10d,byte ptr \[rsi+rax+16\]/movsx r10d,byte ptr [rsi+rax+32]/@AVX2 GEMM packs the wrong B row
gemm@tile_kernels_i8.s@s/vpaddd ymm1,ymm1,ymm3/vpor ymm1,ymm1,ymm3/@AVX2 GEMM drops accumulation in columns 8-15
gemm@tile_kernels.s@s/lea eax,\[rax+r9\*4\]/lea eax,[rax+r10*4]/@AMX GEMM VNNI packing lane error
gemm@tile_kernels.s@s/tdpbssd tmm0,tmm1,tmm2/tdpbsud tmm0,tmm1,tmm2/@AMX GEMM reads B unsigned
gemm@tile_kernels.s@/tilestored \[rdx+rax\*1\],tmm0/d@AMX GEMM drops its TILESTORED
qk@attn_qk.s@s/shl r8d,6/shl r8d,5/@K-cache store uses row stride 32
qk@attn_qk.s@s/and edx,15/and edx,7/@K-cache store collides key slots
qk@attn_qk.s@s/cmp edx,255/cmp edx,256/@K-cache store accepts key 256
qk@attn_qk.s@s/and ebx,3/and ebx,1/@scalar Q.K reads the wrong lane
qk@attn_qk.s@s/movsx r11d,byte ptr \[rsi+r11\]/movzx r11d,byte ptr [rsi+r11]/@scalar Q.K reads K unsigned
qk@attn_qk.s@/^nx_qk_scalar_i8:/,/push rbx/s/cmp ecx,256/cmp ecx,272/@scalar Q.K accepts T = 272
qk@attn_qk.s@s/vpmovsxbw ymm5,xmmword ptr \[r11+32\]/vpmovsxbw ymm5,xmmword ptr [r11+16]/@AVX2 Q.K reads the wrong key quad
qk@attn_qk.s@s/vpermq ymm2,ymm2,0xd8/vpermq ymm2,ymm2,0xe4/@AVX2 Q.K leaves keys 8-15 out of order
qk@attn_qk.s@s/vpmovsxbw ymm4,xmm4/vpmovzxbw ymm4,xmm4/@AVX2 Q.K reads Q unsigned
qk@attn_qk.s@s/add r10,4/add r10,8/@AVX2 Q.K steps Q by eight bytes
qk@attn_qk.s@/^nx_qk_avx2_i8:/,/^\.Lqka_block:/s/shl r8d,2/shl r8d,3/@AVX2 Q.K uses S row stride 8T
qk@attn_qk.s@/tilestored \[rdx+r8\*1+128\],tmm2/d@AMX Q.K drops one TILESTORED
qk@attn_qk.s@s/tdpbssd tmm3,tmm4,tmm6/tdpbssd tmm3,tmm4,tmm5/@AMX Q.K multiplies the wrong key block
qk@attn_qk.s@/^\.Lqkx_one:/,/^\.Lqkx_done:/s/tdpbssd tmm0,tmm4,tmm5/tdpbsud tmm0,tmm4,tmm5/@AMX Q.K tail reads K unsigned
qk@attn_qk.s@/^\.Lqkx_one:/,/^\.Lqkx_done:/s/add rdx,64/add rdx,128/@AMX Q.K tail skips a block of S
qk@attn_qk.s@s/add rsi,4096/add rsi,3072/@AMX Q.K advances K by three blocks
qk@attn_qk.s@/^nx_qk_amx_i8:/,/^ mov r8d,ecx/s/test ecx,15/test ecx,7/@AMX Q.K accepts T = 8 and 24
softmax@attn_softmax.s@/^ cmova eax,r14d$/d@scalar softmax drops the TCLAMP clamp
softmax@attn_softmax.s@/vpminud ymm1,ymm1,ymm14/d@AVX2 softmax drops the TCLAMP clamp
softmax@attn_softmax.s@s/cmova eax,r14d/cmovg eax,r14d/@scalar softmax clamps m - s as signed
softmax@attn_softmax.s@s/vpsrld ymm1,ymm1,19/vpsrad ymm1,ymm1,19/@AVX2 softmax shifts step 2 arithmetically
softmax@attn_softmax.s@/^\.Lsms_e:/,/ret/{/add eax,0x40000/d}@scalar softmax drops the step 2 rounding
softmax@attn_softmax.s@/vpaddq ymm1,ymm1,ymm7/d@AVX2 softmax drops the p rounding on odd keys
softmax@attn_softmax.s@/^nx_softmax_scalar_p16:/,/^\.Lsms_e:/s/movabs rax,0x1fffe000000000/movabs rax,0x1fffc000000000/@scalar softmax computes R from 65534
softmax@attn_softmax.s@s/^ xor r11d,r11d$/ mov r11d,-1/@scalar softmax computes R from sum - 1
softmax@attn_softmax.s@s/^\.long 4194304,4182963,/.long 4194304,4182964,/@LUT[1] off by one
softmax@attn_softmax.s@s/lea ebx,\[r15+rbp+1\]/lea ebx,[r15+rbp]/@scalar softmax hides the diagonal key
softmax@attn_softmax.s@s/lea r11d,\[r8+rbx+1\]/lea r11d,[r8+rbx+2]/@AVX2 softmax shows one key past the diagonal
softmax@attn_softmax.s@s/sub eax,16/sub eax,15/@softmax accepts q0 = T - 15
softmax@attn_softmax.s@s/jae \.Lsm_bad/ja .Lsm_bad/@softmax accepts M = 2^30
softmax@attn_softmax.s@s/vpgatherdd ymm4,\[r9+ymm1\*4\],ymm3/vpgatherdd ymm4,[r9+ymm1*2],ymm3/@AVX2 softmax gathers with scale 2
softmax@attn_softmax.s@s/vpsrld ymm2,ymm1,8/vpsrld ymm2,ymm1,7/@AVX2 softmax shifts e by v >> 7
softmax@attn_softmax.s@/vpand ymm4,ymm4,ymm3/d@AVX2 softmax keeps e of masked keys
softmax@attn_softmax.s@/vpsllq ymm1,ymm1,32/d@AVX2 softmax drops the odd-key placement
softmax@attn_softmax.s@s/vpackusdw/vpackssdw/@AVX2 softmax packs p with signed saturation
softmax@attn_softmax.s@s/cmovg r8d,eax/cmova r8d,eax/@scalar softmax takes an unsigned maximum
softmax@attn_softmax.s@s/vpmaxsd ymm0,ymm0,ymm1/vpmaxud ymm0,ymm0,ymm1/@AVX2 softmax takes an unsigned maximum
softmax@attn_softmax.s@s/lea rsi,\[rsi+r12\*2\]/lea rsi,[rsi+r12*4]/@scalar softmax uses P row stride 4T
softmax@attn_softmax.s@/^nx_softmax_avx2_p16:/,/^\.Lsma_row:/s/lea eax,\[rax+r11-1\]/lea eax,[rax-1]/@AVX2 softmax rounds TCLAMP down'

caught=0
survived=0
printf '%s\n' "$mutants" > "$tmp/list"
while IFS='@' read -r v file prog desc; do
    rm -rf "$tmp/src"
    mkdir "$tmp/src"
    for f in $(sources "$v"); do cp "src/$f" "$tmp/src/$f"; done
    sed -e "$prog" "src/$file" > "$tmp/src/$file"
    changed=$(diff "src/$file" "$tmp/src/$file" | grep -c '^<' || true)
    if [ "$changed" -ne 1 ]; then
        echo "nexus-mutants: NOT APPLIED to exactly one line ($changed): $desc"
        exit 1
    fi
    for cc in $ccs; do
        if ! build "$v" "$cc" "$tmp/src" "$tmp/mutant"; then
            cat "$tmp/build.log"
            echo "nexus-mutants: does not build under $cc: $desc"
            exit 1
        fi
        rc=0; timeout 60 "$tmp/mutant" > "$tmp/out" 2>&1 || rc=$?
        if [ "$rc" -eq 0 ] || [ "$rc" -eq 77 ]; then
            echo "nexus-mutants: SURVIVED under $cc (exit $rc): $desc"
            survived=$((survived + 1))
        else
            echo "nexus-mutants: caught under $cc (exit $rc): $desc"
            caught=$((caught + 1))
        fi
    done
done < "$tmp/list"
echo "nexus-mutants: caught $caught, survived $survived"
test "$survived" -eq 0
