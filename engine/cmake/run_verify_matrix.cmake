file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

set(EV_FILE "${WORK_DIR}/build.log")
file(WRITE "${EV_FILE}" "build ok\n")
file(SHA256 "${EV_FILE}" EV_HASH)

set(CAND_HASH "893c572d932733ad7dcfa8efd6188f444a97f300ac945dbe5c5f4bbba24e0ea6")
set(CANON "{\"candidate\":{\"manifest\":\"source-tree-v1\",\"sha256\":\"${CAND_HASH}\"},\"claims\":[{\"evidence\":[\"ev-1\"],\"name\":\"source_identity\",\"result\":\"PASS\"},{\"evidence\":[\"ev-1\"],\"name\":\"c11_compile\",\"result\":\"PASS\"},{\"evidence\":[\"ev-1\"],\"name\":\"sandbox_exec\",\"result\":\"PASS\"},{\"evidence\":[\"ev-1\"],\"name\":\"test_result\",\"result\":\"PASS\"},{\"evidence\":[\"ev-1\"],\"name\":\"receipt_integrity\",\"result\":\"PASS\"}],\"evidence\":[{\"id\":\"ev-1\",\"kind\":\"build-log\",\"path\":\"build.log\",\"sha256\":\"${EV_HASH}\"}],\"protocol\":\"NATIVE-RECURSIVE-HOSTING-1\",\"rejected\":false,\"violated\":false}")

file(WRITE "${WORK_DIR}/canon.tmp" "${CANON}")
string(SHA256 PROOF_HASH "${CANON}")
file(REMOVE "${WORK_DIR}/canon.tmp")

set(PROOF_LOG "${WORK_DIR}/proof.jsonl")
set(VALID_RCPT "${WORK_DIR}/valid.json")
file(WRITE "${VALID_RCPT}" "{\"protocol\":\"NATIVE-RECURSIVE-HOSTING-1\",\"candidate\":{\"sha256\":\"${CAND_HASH}\",\"manifest\":\"source-tree-v1\"},\"claims\":[{\"name\":\"source_identity\",\"result\":\"PASS\",\"evidence\":[\"ev-1\"]},{\"name\":\"c11_compile\",\"result\":\"PASS\",\"evidence\":[\"ev-1\"]},{\"name\":\"sandbox_exec\",\"result\":\"PASS\",\"evidence\":[\"ev-1\"]},{\"name\":\"test_result\",\"result\":\"PASS\",\"evidence\":[\"ev-1\"]},{\"name\":\"receipt_integrity\",\"result\":\"PASS\",\"evidence\":[\"ev-1\"]}],\"evidence\":[{\"id\":\"ev-1\",\"kind\":\"build-log\",\"path\":\"build.log\",\"sha256\":\"${EV_HASH}\"}],\"violated\":false,\"rejected\":false,\"proof\":{\"path\":\"proof.jsonl\",\"sha256\":\"${PROOF_HASH}\"}}")

execute_process(
    COMMAND "${VERIFIER}" "valid.json"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE RC_PASS
)
if(NOT RC_PASS EQUAL 0)
    message(FATAL_ERROR "Expected exit 0 on valid receipt, got ${RC_PASS}")
endif()

# Tamper evidence file after receipt creation -> verifier must reject with exit code 1
file(APPEND "${EV_FILE}" "tampered\n")
execute_process(
    COMMAND "${VERIFIER}" "valid.json"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE RC_REJECT
)
if(NOT RC_REJECT EQUAL 1)
    message(FATAL_ERROR "Expected exit 1 on tampered evidence, got ${RC_REJECT}")
endif()
