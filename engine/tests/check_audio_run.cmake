# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)
foreach(arg NIYAH_CLI TRAIN FIXTURE WAV_DIR WORK_DIR BACKEND)
    if(NOT DEFINED ${arg})
        message(FATAL_ERROR "missing ${arg}")
    endif()
endforeach()
string(RANDOM LENGTH 14 ALPHABET 0123456789abcdef nonce)
set(dir "${WORK_DIR}/audio-cli-${nonce}")
file(MAKE_DIRECTORY "${dir}/weights")
set(tok "${dir}/tok.bin")
set(ckpt "${dir}/weights/model.ckpt")
set(adapter "${dir}/adapter.stub-fixture")
file(WRITE "${adapter}" "Readable local file for the zero encoder.\n")
execute_process(COMMAND "${FIXTURE}" "${tok}" "${dir}/a.srd" "${dir}/b.srd" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "tokenizer fixture failed")
endif()

function(make_model path width)
    execute_process(COMMAND "${TRAIN}" new --tokenizer "${tok}" --shard "${dir}/a.srd"
        --checkpoint-out "${path}" --cursor-out "${path}.cursor" --updates 1 --batch-size 1
        --accumulation-steps 1 --model-seed 42 --data-seed 7 --context-length 16
        --embedding-dim "${width}" --layers 1 --heads 4 --kv-heads 2 --ffn-hidden-dim 64
        --rms-norm-eps 0.00001 --tie-word-embeddings 1 --learning-rate 0.001 --beta1 0.9
        --beta2 0.999 --epsilon 0.00000001 --weight-decay 0.0 --max-grad-norm 1.0
        RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "train fixture failed ${rc} ${err}")
    endif()
endfunction()

function(expect_failure stage)
    execute_process(COMMAND "${NIYAH_CLI}" audio-smoke ${ARGN}
        RESULT_VARIABLE rc OUTPUT_FILE "${dir}/failed.bin" ERROR_VARIABLE err)
    file(SIZE "${dir}/failed.bin" written)
    if(rc EQUAL 0 OR NOT err MATCHES "${stage}" OR written GREATER 0)
        message(FATAL_ERROR "expected ${stage}, got ${rc} ${err}")
    endif()
endfunction()

make_model("${ckpt}" 512)
set(opts --checkpoint "${ckpt}" --adapter "${adapter}" --backend "${BACKEND}")
execute_process(COMMAND "${NIYAH_CLI}" run --audio "${WAV_DIR}/sine_440hz.wav" ${opts}
    RESULT_VARIABLE rc OUTPUT_VARIABLE rejected ERROR_VARIABLE err)
if(rc EQUAL 0 OR NOT rejected STREQUAL "" OR NOT err MATCHES "native_speech_projection_unavailable")
    message(FATAL_ERROR "untrained native projection yielded output or concealed the error")
endif()
foreach(signal sine_440hz silence)
    set(override)
    if(signal STREQUAL "silence")
        set(override --tokenizer "${tok}")
    endif()
    execute_process(COMMAND "${NIYAH_CLI}" audio-smoke ${opts} --audio "${WAV_DIR}/${signal}.wav" ${override}
        RESULT_VARIABLE rc ERROR_VARIABLE err OUTPUT_FILE "${dir}/${signal}.bin")
    if(NOT rc EQUAL 0 OR NOT err MATCHES "encoder=zero_stub" OR
       NOT err MATCHES "adapter_weights_loaded=0" OR NOT err MATCHES "transcription=unavailable" OR
       NOT err MATCHES "backend=${BACKEND} acoustic_steps=10 prefix_positions=11 generated_tokens=[1-4]")
        message(FATAL_ERROR "audio run failed ${rc} ${err}")
    endif()
    file(SHA256 "${dir}/${signal}.bin" hash_${signal})
endforeach()
if(NOT hash_sine_440hz STREQUAL hash_silence)
    message(FATAL_ERROR "equal-duration zero prefixes must give identical seeded output")
endif()
set(wave --audio "${WAV_DIR}/silence.wav")
expect_failure("context_capacity" ${wave} ${opts} --max-new-tokens 6)
expect_failure("wave_encoder.*NIYAH_ERR_INVALID_CONFIG" --audio "${WAV_DIR}/stereo_44k.wav" ${opts})
expect_failure("wave_encoder.*NIYAH_ERR_CORRUPT_DATA" --audio "${WAV_DIR}/truncated.wav" ${opts})
expect_failure("adapter_path" ${wave} --checkpoint "${ckpt}" --adapter "${dir}/missing.pt")
expect_failure("tokenizer_load" ${wave} ${opts} --tokenizer "${dir}/missing.tok")
expect_failure("checkpoint_load" ${wave} --tokenizer "${tok}" --adapter "${adapter}" --checkpoint "${dir}/missing.ckpt")
expect_failure("Usage" ${wave} --checkpoint "${ckpt}")
make_model("${dir}/weights/narrow.ckpt" 8)
expect_failure("decoder_width" ${wave} --checkpoint "${dir}/weights/narrow.ckpt" --adapter "${adapter}")
file(RENAME "${tok}" "${dir}/weights/tok.bin")
execute_process(COMMAND "${NIYAH_CLI}" audio-smoke ${wave} ${opts} --max-new-tokens 1
    RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
if(NOT rc EQUAL 0 OR NOT err MATCHES "generated_tokens=1")
    message(FATAL_ERROR "adjacent tokenizer discovery failed ${rc} ${err}")
endif()
file(REMOVE_RECURSE "${dir}")
