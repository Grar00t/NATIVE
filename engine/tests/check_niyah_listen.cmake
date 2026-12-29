# SPDX-License-Identifier: AGPL-3.0-only
# Trains a tiny model, then runs test_listen against niyah-listen and niyah run.
foreach(v NIYAH_CLI NIYAH_TRAIN NIYAH_LISTEN NIYAH_LISTEN_TEST WORK_DIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "${v} is required")
    endif()
endforeach()
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef _id)
set(DIR "${WORK_DIR}/listen-${_id}")
file(MAKE_DIRECTORY "${DIR}")
set(_line "من يملك البئر لا يستأجر عطشه\nنية محرك محلي سيادي\n")
set(_corpus "")
foreach(i RANGE 1 30)
    string(APPEND _corpus "${_line}")
endforeach()
file(WRITE "${DIR}/corpus.txt" "${_corpus}")

execute_process(COMMAND "${NIYAH_CLI}" prepare --corpus "${DIR}/corpus.txt" --tokenizer-out "${DIR}/t.tok"
        --shard-out "${DIR}/t.srd" --target-vocab 290 --min-pair-frequency 2 --sequence-length 32
    RESULT_VARIABLE r ERROR_VARIABLE e)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "prepare failed: ${r} ${e}")
endif()
execute_process(COMMAND "${NIYAH_TRAIN}" new --tokenizer "${DIR}/t.tok" --shard "${DIR}/t.srd"
        --checkpoint-out "${DIR}/m.ckpt" --cursor-out "${DIR}/m.cursor" --updates 20 --batch-size 4
        --accumulation-steps 1 --model-seed 1 --data-seed 1 --context-length 64 --embedding-dim 32 --layers 1
        --heads 2 --kv-heads 2 --ffn-hidden-dim 64 --rms-norm-eps 1e-5 --tie-word-embeddings 1
        --learning-rate 3e-3 --beta1 0.9 --beta2 0.95 --epsilon 1e-8 --weight-decay 0 --max-grad-norm 1
    RESULT_VARIABLE r ERROR_VARIABLE e)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "train failed: ${r} ${e}")
endif()
execute_process(COMMAND "${NIYAH_LISTEN_TEST}" "${NIYAH_LISTEN}" "${NIYAH_CLI}" "${DIR}/t.tok" "${DIR}/m.ckpt"
    RESULT_VARIABLE r OUTPUT_VARIABLE out ERROR_VARIABLE e TIMEOUT 120)
message(STATUS "${out}")
if(NOT r EQUAL 0)
    message(FATAL_ERROR "test_listen failed: ${r}\n${out}\n${e}")
endif()
file(REMOVE_RECURSE "${DIR}")
