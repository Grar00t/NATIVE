#!/bin/sh
# Part 1: Gemma 4 31B layer 0 in assembly, checked against a float64 reference.
# Part 2: an adapter learning outside frozen weights (asm/build/continual_lora).
#   G4_SHARD_DIR=<dir with model-00001-of-00002.safetensors>
#   G4_L0_DIR=<dir with the extracted l0_*.bf16 files>
#   G4_TOKENIZER_GGUF=<any Gemma 4 GGUF, used only for its tokenizer>
#   ./demo.sh ["text"]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
shard=${G4_SHARD_DIR:?set G4_SHARD_DIR}/model-00001-of-00002.safetensors
gguf=${G4_TOKENIZER_GGUF:?set G4_TOKENIZER_GGUF}
text=${1:-"The capital of Saudi Arabia is Riyadh"}
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
make -s -C "$here" g4_layer0
make -s -C "$root/asm" build/continual_lora

echo "PART 1: Gemma 4 31B, layer 0, x86-64 assembly"
echo "input:  $text"
ids=$(llama-tokenize -m "$gguf" -p "$text" --ids --log-disable 2>/dev/null | tail -1)
echo "tokens: $ids"
python3 -c "import json,struct,sys;i=json.loads(sys.argv[1]);sys.stdout.buffer.write(struct.pack(f'<{len(i)}I',*i))" "$ids" > "$work/t"
echo "binary: $(wc -c < "$here/g4_layer0") bytes, static, no libc"
echo
start=$(date +%s%N)
"$here/g4_layer0" "$shard" < "$work/t" > "$work/asm.f32"
echo "time: $(( ($(date +%s%N) - start) / 1000000 )) ms"
echo
echo "reference: numpy float64, from transformers modeling_gemma4.py"
python3 "$here/reference.py" "$shard" "${G4_L0_DIR:?set G4_L0_DIR}" "$work/t" "$work/ref.f64"
python3 "$here/compare.py" "$work/asm.f32" "$work/ref.f64"
echo
echo "PART 2: learning outside frozen weights (continual_lora, rank 2)"
python3 "$here/learn_demo.py" "$root" "$work"
