# SPDX-License-Identifier: AGPL-3.0-only
# niyah tokenizer-train (streaming, several files) and prepare --tokenizer-version 2.
foreach(v NIYAH_CLI WORK_DIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "${v} is required")
    endif()
endforeach()
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef _id)
set(D "${WORK_DIR}/tokv2-${_id}")
file(MAKE_DIRECTORY "${D}")
set(_a "")
set(_b "")
foreach(i RANGE 1 40)
    string(APPEND _a "int main(void) { return 0; }\n")
    string(APPEND _b "من يملك البئر لا يستأجر عطشه ٢٠٢٦\n")
endforeach()
file(WRITE "${D}/a.txt" "${_a}")
file(WRITE "${D}/b.txt" "${_b}")

execute_process(COMMAND "${NIYAH_CLI}" tokenizer-train --corpus "${D}/a.txt" --corpus "${D}/b.txt"
        --tokenizer-out "${D}/t.tok" --target-vocab 400 --min-pair-frequency 2
    RESULT_VARIABLE r OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT r EQUAL 0 OR NOT out MATCHES "TOKENIZER_TRAIN=PASS version=2")
    message(FATAL_ERROR "tokenizer-train failed: ${r}\n${out}\n${err}")
endif()

file(GLOB _stage "${D}/*niyah-stage*")
if(_stage)
    message(FATAL_ERROR "tokenizer-train left a staging directory behind: ${_stage}")
endif()

execute_process(COMMAND "${NIYAH_CLI}" shard --tokenizer "${D}/t.tok" --corpus "${D}/b.txt"
        --shard-out "${D}/b.srd" --sequence-length 32
    RESULT_VARIABLE r OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "shard with a v2 tokenizer failed: ${r}\n${out}\n${err}")
endif()

execute_process(COMMAND "${NIYAH_CLI}" tokenizer-train --corpus "${D}/a.txt"
        --tokenizer-out "${D}/t.tok" --target-vocab 400 --min-pair-frequency 2
    RESULT_VARIABLE r OUTPUT_QUIET ERROR_QUIET)
if(NOT r EQUAL 2)
    message(FATAL_ERROR "tokenizer-train must refuse an existing output, got ${r}")
endif()

execute_process(COMMAND "${NIYAH_CLI}" tokenizer-train --corpus "${D}/a.txt"
        --tokenizer-out "${D}/small.tok" --target-vocab 287 --min-pair-frequency 2
    RESULT_VARIABLE r OUTPUT_QUIET ERROR_QUIET)
if(NOT r EQUAL 2)
    message(FATAL_ERROR "tokenizer-train must refuse a vocabulary below 288, got ${r}")
endif()

execute_process(COMMAND "${NIYAH_CLI}" prepare --corpus "${D}/a.txt" --tokenizer-out "${D}/p.tok"
        --shard-out "${D}/p.srd" --target-vocab 400 --min-pair-frequency 2 --sequence-length 32
        --tokenizer-version 2 --space-prefix 0
    RESULT_VARIABLE r OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT r EQUAL 0 OR NOT out MATCHES "P8C_PREPARE=PASS")
    message(FATAL_ERROR "prepare --tokenizer-version 2 failed: ${r}\n${out}\n${err}")
endif()
file(REMOVE_RECURSE "${D}")
