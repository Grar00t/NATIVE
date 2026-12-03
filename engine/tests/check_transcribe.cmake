# SPDX-License-Identifier: MIT
function(expect_error stage)
    execute_process(COMMAND "${NIYAH_CLI}" transcribe ${ARGN}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(rc EQUAL 0 OR NOT out STREQUAL "" OR NOT err MATCHES "${stage}")
        message(FATAL_ERROR "Expected ${stage} with empty stdout, received ${rc}: ${err}")
    endif()
endfunction()

if(NOT DEFINED MODEL)
    expect_error("Usage" --audio "${WAV_DIR}/silence.wav" --model nowhere --language invalid-xyz)
    expect_error("wave_read" --audio "${WAV_DIR}/truncated.wav" --model nowhere)
    expect_error("speech_model_load" --audio "${WAV_DIR}/silence.wav" --model "${WAV_DIR}/missing.bin")
    return()
endif()
execute_process(COMMAND "${NIYAH_CLI}" transcribe --audio "${WAV}" --model "${MODEL}"
    --language en --format srt RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
string(TOLOWER "${out}" lower)
if(NOT rc EQUAL 0 OR NOT lower MATCHES "00:00:[0-9][0-9],[0-9]+ --> 00:" OR
   NOT lower MATCHES "country can do for you" OR NOT lower MATCHES "you can do for your country")
    message(FATAL_ERROR "Reference speech mismatch: ${out}\n${err}")
endif()
execute_process(COMMAND "${NIYAH_CLI}" transcribe --audio "${WAV_DIR}/silence.wav" --model "${MODEL}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0 OR NOT out STREQUAL "" OR NOT err MATCHES "exact_silence=1 segments=0")
    message(FATAL_ERROR "Digital silence produced text or failed: ${err}")
endif()
