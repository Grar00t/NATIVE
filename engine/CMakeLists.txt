cmake_minimum_required(VERSION 3.20)
project(NiyahEngine VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(NIYAH_BUILD_TESTS "Build Niyah.Engine tests" ON)
option(NIYAH_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(NIYAH_ENABLE_CUDA "Build the optional CUDA backend" OFF)
option(NIYAH_ENABLE_OPENMP "Enable OpenMP CPU kernels" OFF)

if(NIYAH_ENABLE_SANITIZERS)
    if(MSVC)
        message(FATAL_ERROR "NIYAH_ENABLE_SANITIZERS is not supported for MSVC in this CI configuration")
    endif()

    include(CheckCCompilerFlag)
    include(CheckCSourceCompiles)

    set(_NIYAH_SAVED_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS}")
    set(_NIYAH_SAVED_REQUIRED_LINK_OPTIONS "${CMAKE_REQUIRED_LINK_OPTIONS}")
    set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -fsanitize=address,undefined")
    list(APPEND CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address,undefined")
    check_c_source_compiles("int main(void) { return 0; }"
                            NIYAH_HAS_ADDRESS_UNDEFINED_SANITIZERS)
    set(CMAKE_REQUIRED_FLAGS "${_NIYAH_SAVED_REQUIRED_FLAGS}")
    set(CMAKE_REQUIRED_LINK_OPTIONS "${_NIYAH_SAVED_REQUIRED_LINK_OPTIONS}")
    unset(_NIYAH_SAVED_REQUIRED_FLAGS)
    unset(_NIYAH_SAVED_REQUIRED_LINK_OPTIONS)

    check_c_compiler_flag("-fno-omit-frame-pointer" NIYAH_HAS_FRAME_POINTER_FLAG)

    if(NOT NIYAH_HAS_ADDRESS_UNDEFINED_SANITIZERS)
        message(FATAL_ERROR "AddressSanitizer and UndefinedBehaviorSanitizer could not compile and link with the active C compiler")
    endif()
    if(NOT NIYAH_HAS_FRAME_POINTER_FLAG)
        message(FATAL_ERROR "The active C compiler does not support -fno-omit-frame-pointer")
    endif()

    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

if(NIYAH_ENABLE_CUDA)
    include(CheckLanguage)
    check_language(CUDA)
    if(NOT CMAKE_CUDA_COMPILER)
        message(FATAL_ERROR "NIYAH_ENABLE_CUDA=ON but no CUDA compiler was found")
    endif()

    if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
        set(CMAKE_CUDA_ARCHITECTURES "60;75")
    endif()
    enable_language(CUDA)
    find_package(CUDAToolkit REQUIRED)

    add_library(niyah_cuda_backend STATIC
        src/niyah_cuda_matvec.cu
        src/niyah_cuda_generate_repetition.c
    )
    target_include_directories(niyah_cuda_backend
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_sources(niyah_cuda_backend
    PRIVATE
        src/niyah_cuda_train.cu
)

target_link_libraries(niyah_cuda_backend PRIVATE CUDA::cudart)
    set_target_properties(niyah_cuda_backend PROPERTIES
        CUDA_STANDARD 14
        CUDA_STANDARD_REQUIRED ON
        CUDA_EXTENSIONS OFF
    )
endif()

add_library(niyah STATIC
    src/niyah_arithmetic_gate.c
    src/niyah_model.c
    src/niyah_publish_internal.c
    src/niyah_pair_internal.c
    src/niyah_model_mmap.c
    src/niyah_model_mmap_compat.c
    src/niyah_math.c
    src/niyah_sha256.c
    src/niyah_tokenizer.c
    src/niyah_tokenizer_v2.c
    src/tarab_core.c
    src/harmonic_gemm.c
    src/niyah_tarab.c
    src/niyah_dataset.c
    src/niyah_dataset_shard.c
    src/niyah_transformer.c
    src/niyah_decode.c
    src/niyah_sampler.c
    src/niyah_generate.c
    src/niyah_train.c
    src/niyah_eval.c
    src/niyah_baseline.c
    src/niyah_backward.c
    src/niyah_training_loop.c
    src/niyah_optimizer.c
    src/niyah_checkpoint.c
    src/niyah_coordination.c
    src/niyah_oracle.c
    src/niyah_receipt.c
    src/niyah_receipt_chain.c
)

target_include_directories(niyah
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Tokenizer v2 encodes on several threads (POSIX threads, or C11 threads).
find_package(Threads)
if(Threads_FOUND)
    target_link_libraries(niyah PUBLIC Threads::Threads)
endif()

if(NIYAH_ENABLE_CUDA)
    target_link_libraries(niyah_cuda_backend PRIVATE niyah)

    add_executable(niyah_cuda_generation_bench
        tools/niyah_cuda_generation_bench.c
    )
    set_target_properties(
        niyah_cuda_generation_bench
        PROPERTIES OUTPUT_NAME "niyah-cuda-generation-bench"
    )
    target_include_directories(
        niyah_cuda_generation_bench
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        niyah_cuda_generation_bench
        PRIVATE
            niyah
            niyah_cuda_backend
    )

    if(MSVC)
        target_compile_options(
            niyah_cuda_generation_bench
            PRIVATE /W4 /WX
        )
    else()
        target_compile_options(
            niyah_cuda_generation_bench
            PRIVATE -Wall -Wextra -Wpedantic -Werror
        )
    endif()
endif()

if(MSVC)
    target_compile_options(niyah PRIVATE /W4 /WX)
else()
    target_compile_options(niyah PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(NOT MSVC)
    target_link_libraries(niyah PUBLIC m)

if(NIYAH_ENABLE_OPENMP)
    find_package(OpenMP REQUIRED)
    target_link_libraries(niyah PUBLIC OpenMP::OpenMP_C)
    target_compile_definitions(niyah PRIVATE NIYAH_ENABLE_OPENMP=1)
endif()
endif()

add_executable(niyah_train tools/niyah_train.c)
set_target_properties(niyah_train PROPERTIES OUTPUT_NAME "niyah-train")
target_link_libraries(niyah_train PRIVATE niyah)
target_include_directories(niyah_train PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(NIYAH_ENABLE_CUDA)
    target_include_directories(
        niyah_train
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(
        niyah_train
        PRIVATE
            niyah_cuda_backend
    )
    target_compile_definitions(
        niyah_train
        PRIVATE
            NIYAH_TRAIN_ENABLE_CUDA=1
    )
endif()

if(MSVC)
    target_compile_options(niyah_train PRIVATE /W4 /WX)
else()
    target_compile_options(niyah_train PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(niyah_cli tools/niyah.c)
set_target_properties(niyah_cli PROPERTIES OUTPUT_NAME "niyah")
target_include_directories(niyah_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(niyah_cli PRIVATE niyah)

if(NIYAH_ENABLE_CUDA)
    target_link_libraries(niyah_cli PRIVATE niyah_cuda_backend)
    target_compile_definitions(niyah_cli PRIVATE NIYAH_CLI_ENABLE_CUDA=1)
endif()

if(MSVC)
    target_compile_options(niyah_cli PRIVATE /W4 /WX)
else()
    target_compile_options(niyah_cli PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Local text server (POSIX sockets).
if(NOT WIN32)
    add_executable(niyah_listen tools/niyah_listen.c)
    set_target_properties(niyah_listen PROPERTIES OUTPUT_NAME "niyah-listen")
    target_link_libraries(niyah_listen PRIVATE niyah)
    target_compile_options(niyah_listen PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(niyah_probe tools/niyah_probe.c)
target_link_libraries(niyah_probe PRIVATE niyah)
if(MSVC)
    target_compile_options(niyah_probe PRIVATE /W4 /WX)
else()
    target_compile_options(niyah_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(NIYAH_BUILD_TESTS)
    enable_testing()
    add_executable(niyah_arithmetic_test tests/test_arithmetic_gate.c)
    target_link_libraries(niyah_arithmetic_test PRIVATE niyah)
    add_test(NAME niyah_arithmetic_test COMMAND niyah_arithmetic_test)

    add_test(NAME niyah_cli_help_test
             COMMAND niyah_cli --help)

    if(NOT WIN32)
        add_executable(niyah_listen_test tests/test_listen.c)
        target_compile_options(niyah_listen_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME niyah_listen_test
            COMMAND ${CMAKE_COMMAND}
                -DNIYAH_CLI=$<TARGET_FILE:niyah_cli>
                -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
                -DNIYAH_LISTEN=$<TARGET_FILE:niyah_listen>
                -DNIYAH_LISTEN_TEST=$<TARGET_FILE:niyah_listen_test>
                -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_listen.cmake)
    endif()

    add_test(NAME niyah_cli_prepare_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_CLI=$<TARGET_FILE:niyah_cli>
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_prepare.cmake)


    if(NIYAH_ENABLE_CUDA)
        add_executable(niyah_cuda_matvec_test tests/test_cuda_matvec.c)
        target_include_directories(niyah_cuda_matvec_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_matvec_test
            PRIVATE
                niyah
                niyah_cuda_backend
        )

        if(MSVC)
            target_compile_options(niyah_cuda_matvec_test PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_matvec_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(NAME niyah_cuda_matvec_test COMMAND niyah_cuda_matvec_test)

        add_executable(niyah_cuda_model_test tests/test_cuda_model.c)
        target_include_directories(niyah_cuda_model_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_model_test
            PRIVATE
                niyah
                niyah_cuda_backend
        )

        if(MSVC)
            target_compile_options(niyah_cuda_model_test PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_model_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(NAME niyah_cuda_model_test COMMAND niyah_cuda_model_test)

        add_executable(niyah_cuda_decode_state_test
            tests/test_cuda_decode_state.c
        )
        target_include_directories(niyah_cuda_decode_state_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_decode_state_test
            PRIVATE
                niyah
                niyah_cuda_backend
        )

        if(MSVC)
            target_compile_options(niyah_cuda_decode_state_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_decode_state_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_decode_state_test
            COMMAND niyah_cuda_decode_state_test
        )

        add_executable(niyah_cuda_device_matvec_test
            tests/test_cuda_device_matvec.c
        )
        target_include_directories(niyah_cuda_device_matvec_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_device_matvec_test
            PRIVATE
                niyah
                niyah_cuda_backend
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_device_matvec_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_device_matvec_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_device_matvec_test
            COMMAND niyah_cuda_device_matvec_test
        )

        add_executable(niyah_cuda_decode_token_test
            tests/test_cuda_decode_token.c
        )
        target_include_directories(niyah_cuda_decode_token_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_decode_token_test
            PRIVATE
                niyah
                niyah_cuda_backend
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_decode_token_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_decode_token_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_decode_token_test
            COMMAND niyah_cuda_decode_token_test
        )

        add_executable(niyah_cuda_generation_test
            tests/test_cuda_generation.c
        )
        target_include_directories(niyah_cuda_generation_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_generation_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_generation_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_generation_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_generation_test
            COMMAND niyah_cuda_generation_test
        )

        add_executable(niyah_cuda_train_linear_test
            tests/test_cuda_train_linear.c
        )
        target_include_directories(niyah_cuda_train_linear_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_train_linear_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_train_linear_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_train_linear_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_linear_test
            COMMAND niyah_cuda_train_linear_test
        )

        add_executable(niyah_cuda_train_rmsnorm_test
            tests/test_cuda_train_rmsnorm.c
        )
        target_include_directories(niyah_cuda_train_rmsnorm_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_train_rmsnorm_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_train_rmsnorm_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_train_rmsnorm_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_rmsnorm_test
            COMMAND niyah_cuda_train_rmsnorm_test
        )

        add_executable(niyah_cuda_train_rope_test
            tests/test_cuda_train_rope.c
        )
        target_include_directories(niyah_cuda_train_rope_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_train_rope_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_train_rope_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_train_rope_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_rope_test
            COMMAND niyah_cuda_train_rope_test
        )

        add_executable(niyah_cuda_train_residual_test
            tests/test_cuda_train_residual.c
        )
        target_include_directories(niyah_cuda_train_residual_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_train_residual_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(niyah_cuda_train_residual_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_cuda_train_residual_test
                PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_residual_test
            COMMAND niyah_cuda_train_residual_test
        )

        add_executable(niyah_cuda_train_ffn_backward_test
            tests/test_cuda_train_ffn_backward.c
        )
        target_include_directories(niyah_cuda_train_ffn_backward_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(niyah_cuda_train_ffn_backward_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(
                niyah_cuda_train_ffn_backward_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(
                niyah_cuda_train_ffn_backward_test
                PRIVATE
                    -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_ffn_backward_test
            COMMAND niyah_cuda_train_ffn_backward_test
        )

        add_executable(
            niyah_cuda_train_attention_backward_test
            tests/test_cuda_train_attention_backward.c
        )
        target_include_directories(
            niyah_cuda_train_attention_backward_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(
            niyah_cuda_train_attention_backward_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(
                niyah_cuda_train_attention_backward_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(
                niyah_cuda_train_attention_backward_test
                PRIVATE
                    -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_attention_backward_test
            COMMAND niyah_cuda_train_attention_backward_test
        )

        add_executable(
            niyah_cuda_train_full_backward_test
            tests/test_cuda_train_full_backward.c
        )
        target_include_directories(
            niyah_cuda_train_full_backward_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(
            niyah_cuda_train_full_backward_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(
                niyah_cuda_train_full_backward_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(
                niyah_cuda_train_full_backward_test
                PRIVATE
                    -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_full_backward_test
            COMMAND niyah_cuda_train_full_backward_test
        )

        add_executable(
            niyah_cuda_train_accumulate_test
            tests/test_cuda_train_accumulate.c
        )
        target_include_directories(
            niyah_cuda_train_accumulate_test
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(
            niyah_cuda_train_accumulate_test
            PRIVATE
                niyah_cuda_backend
                niyah
                CUDA::cudart
        )

        if(MSVC)
            target_compile_options(
                niyah_cuda_train_accumulate_test
                PRIVATE /W4 /WX)
        else()
            target_compile_options(
                niyah_cuda_train_accumulate_test
                PRIVATE
                    -Wall -Wextra -Wpedantic -Werror)
        endif()

        add_test(
            NAME niyah_cuda_train_accumulate_test
            COMMAND niyah_cuda_train_accumulate_test
        )
    endif()

    add_executable(niyah_model_test tests/test_model.c)
    target_link_libraries(niyah_model_test PRIVATE niyah)

    add_executable(niyah_model_mmap_test tests/test_model_mmap.c)
    target_link_libraries(niyah_model_mmap_test PRIVATE niyah)
    add_test(NAME niyah_model_mmap_test COMMAND niyah_model_mmap_test)

    add_executable(
        niyah_model_mmap_external_test
        tests/test_model_mmap_external.c
    )
    target_link_libraries(niyah_model_mmap_external_test PRIVATE niyah)
    add_test(
        NAME niyah_model_mmap_external_test
        COMMAND niyah_model_mmap_external_test
    )
    set_tests_properties(
        niyah_model_mmap_external_test
        PROPERTIES
            LABELS "external;mmap"
            SKIP_RETURN_CODE 77
    )

    add_test(
        NAME niyah_model_mmap_identity_test
        COMMAND ${CMAKE_COMMAND}
            -DTEST_EXECUTABLE=$<TARGET_FILE:niyah_model_mmap_external_test>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_model_mmap_identity.cmake
    )
    set_tests_properties(niyah_model_mmap_identity_test PROPERTIES
        LABELS "external;mmap"
        SKIP_REGULAR_EXPRESSION "SKIP: external model is not configured"
    )

    add_executable(niyah_tokenizer_test tests/test_tokenizer.c)
    target_link_libraries(niyah_tokenizer_test PRIVATE niyah)

    add_executable(niyah_tokenizer_ranked_test tests/test_tokenizer_ranked.c)
    target_link_libraries(niyah_tokenizer_ranked_test PRIVATE niyah)
    target_compile_options(niyah_tokenizer_ranked_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME niyah_tokenizer_ranked_test
        COMMAND niyah_tokenizer_ranked_test ${CMAKE_CURRENT_BINARY_DIR})

    add_executable(niyah_tokenizer_train_test tests/test_tokenizer_train.c)
    target_link_libraries(niyah_tokenizer_train_test PRIVATE niyah)
    target_compile_options(niyah_tokenizer_train_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME niyah_tokenizer_train_test COMMAND niyah_tokenizer_train_test)

    add_executable(niyah_tokenizer_v2_test tests/test_tokenizer_v2.c)
    target_link_libraries(niyah_tokenizer_v2_test PRIVATE niyah)
    target_compile_options(niyah_tokenizer_v2_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME niyah_tokenizer_v2_test
        COMMAND niyah_tokenizer_v2_test ${CMAKE_CURRENT_BINARY_DIR})
    add_test(NAME niyah_tokenizer_v2_cli_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_CLI=$<TARGET_FILE:niyah_cli>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_tokenizer_v2_cli.cmake)

    add_executable(niyah_tarab_test tests/test_niyah_tarab.c)
    target_link_libraries(niyah_tarab_test PRIVATE niyah)

    add_executable(niyah_tarab_harmonic_test tests/test_niyah_tarab_harmonic.c)
    target_link_libraries(niyah_tarab_harmonic_test PRIVATE niyah)

    add_executable(niyah_dataset_test tests/test_dataset.c)
    target_link_libraries(niyah_dataset_test PRIVATE niyah)

    add_executable(niyah_dataset_shard_test tests/test_dataset_shard.c)
    target_link_libraries(niyah_dataset_shard_test PRIVATE niyah)

    add_executable(niyah_dataset_collection_test tests/test_dataset_collection.c)
    target_link_libraries(niyah_dataset_collection_test PRIVATE niyah)

    add_executable(niyah_transformer_test tests/test_transformer.c)
    target_link_libraries(niyah_transformer_test PRIVATE niyah)

    add_executable(niyah_decode_test tests/test_decode.c)
    target_link_libraries(niyah_decode_test PRIVATE niyah)

    add_executable(niyah_generation_test tests/test_generation.c)
    target_link_libraries(niyah_generation_test PRIVATE niyah)

    add_executable(niyah_train_test tests/test_train.c)
    target_link_libraries(niyah_train_test PRIVATE niyah)

    add_executable(niyah_eval_test tests/test_eval.c)
    target_link_libraries(niyah_eval_test PRIVATE niyah)

    add_executable(niyah_baseline_test tests/test_baseline.c)
    target_link_libraries(niyah_baseline_test PRIVATE niyah)

    add_executable(niyah_training_loop_test tests/test_training_loop.c)
    target_link_libraries(niyah_training_loop_test PRIVATE niyah)

    add_executable(niyah_backward_test tests/test_backward.c)
    target_link_libraries(niyah_backward_test PRIVATE niyah)

    add_executable(niyah_text_pipeline_test tests/test_text_pipeline.c)
    target_link_libraries(niyah_text_pipeline_test PRIVATE niyah)

    add_executable(niyah_optimizer_test tests/test_optimizer.c)
    target_link_libraries(niyah_optimizer_test PRIVATE niyah)

    add_executable(niyah_lr_schedule_test tests/test_lr_schedule.c)
    target_link_libraries(niyah_lr_schedule_test PRIVATE niyah)

    add_executable(niyah_checkpoint_test tests/test_checkpoint.c)
    target_link_libraries(niyah_checkpoint_test PRIVATE niyah)

    add_executable(niyah_checkpoint_model_only_test tests/test_checkpoint_model_only.c)
    target_link_libraries(niyah_checkpoint_model_only_test PRIVATE niyah)

    add_executable(niyah_segment_embeddings_test tests/test_segment_embeddings.c)
    target_link_libraries(niyah_segment_embeddings_test PRIVATE niyah)

    add_executable(niyah_training_fixture tests/make_training_fixture.c)
    target_link_libraries(niyah_training_fixture PRIVATE niyah)

    if(MSVC)
        target_compile_options(niyah_model_test PRIVATE /W4 /WX)
        target_compile_options(niyah_tokenizer_test PRIVATE /W4 /WX)
        target_compile_options(niyah_dataset_test PRIVATE /W4 /WX)
        target_compile_options(niyah_dataset_shard_test PRIVATE /W4 /WX)
        target_compile_options(niyah_dataset_collection_test PRIVATE /W4 /WX)
        target_compile_options(niyah_transformer_test PRIVATE /W4 /WX)
        target_compile_options(niyah_decode_test PRIVATE /W4 /WX)
        target_compile_options(niyah_generation_test PRIVATE /W4 /WX)
        target_compile_options(niyah_train_test PRIVATE /W4 /WX)
        target_compile_options(niyah_eval_test PRIVATE /W4 /WX)
        target_compile_options(niyah_baseline_test PRIVATE /W4 /WX)
        target_compile_options(niyah_training_loop_test PRIVATE /W4 /WX)
        target_compile_options(niyah_backward_test PRIVATE /W4 /WX)
        target_compile_options(niyah_text_pipeline_test PRIVATE /W4 /WX)
        target_compile_options(niyah_optimizer_test PRIVATE /W4 /WX)
        target_compile_options(niyah_lr_schedule_test PRIVATE /W4 /WX)
        target_compile_options(niyah_checkpoint_test PRIVATE /W4 /WX)
        target_compile_options(niyah_checkpoint_model_only_test PRIVATE /W4 /WX)
        target_compile_options(niyah_segment_embeddings_test PRIVATE /W4 /WX)
        target_compile_options(niyah_training_fixture PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_model_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_tokenizer_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_dataset_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_dataset_shard_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_dataset_collection_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_transformer_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_decode_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_generation_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_train_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_eval_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_baseline_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_training_loop_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_backward_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_text_pipeline_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_optimizer_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_lr_schedule_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_checkpoint_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_checkpoint_model_only_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_segment_embeddings_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_compile_options(niyah_training_fixture PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_test(NAME niyah_model_test COMMAND niyah_model_test)
    add_test(NAME niyah_tokenizer_test COMMAND niyah_tokenizer_test)
    add_test(NAME niyah_dataset_test COMMAND niyah_dataset_test)
    add_test(NAME niyah_dataset_shard_test COMMAND niyah_dataset_shard_test)
    add_test(NAME niyah_dataset_collection_test COMMAND niyah_dataset_collection_test)
    add_test(NAME niyah_transformer_test COMMAND niyah_transformer_test)
    add_test(NAME niyah_decode_test COMMAND niyah_decode_test)
    add_test(NAME niyah_generation_test COMMAND niyah_generation_test)
    add_test(NAME niyah_train_test COMMAND niyah_train_test)
    add_test(NAME niyah_eval_test COMMAND niyah_eval_test)
    add_test(NAME niyah_baseline_test COMMAND niyah_baseline_test)
    add_test(NAME niyah_training_loop_test COMMAND niyah_training_loop_test)
    add_test(NAME niyah_backward_test COMMAND niyah_backward_test)
    add_test(NAME niyah_text_pipeline_test COMMAND niyah_text_pipeline_test)
    add_test(NAME niyah_optimizer_test COMMAND niyah_optimizer_test)
    add_test(NAME niyah_lr_schedule_test COMMAND niyah_lr_schedule_test)
    add_test(NAME niyah_checkpoint_test COMMAND niyah_checkpoint_test)
    add_test(NAME niyah_checkpoint_model_only_test COMMAND niyah_checkpoint_model_only_test)
    add_test(NAME niyah_segment_embeddings_test COMMAND niyah_segment_embeddings_test)
    add_test(NAME niyah_tarab_test COMMAND niyah_tarab_test)
    add_test(NAME niyah_tarab_harmonic_test COMMAND niyah_tarab_harmonic_test)

    set(_NIYAH_TRAIN_TOK "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture.tok")
    set(_NIYAH_TRAIN_SHARD "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture.srd")
    set(_NIYAH_TRAIN_SHARD_ALT "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_alt.srd")
    set(_NIYAH_TRAIN_CKPT1 "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_1.ckpt")
    set(_NIYAH_TRAIN_CUR1 "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_1.cursor")
    set(_NIYAH_TRAIN_CKPT2 "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_2.ckpt")
    set(_NIYAH_TRAIN_CUR2 "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_2.cursor")
    set(_NIYAH_TRAIN_CKPT3 "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_3.ckpt")
    set(_NIYAH_TRAIN_CUR3 "${CMAKE_CURRENT_BINARY_DIR}/niyah_train_fixture_3.cursor")

    add_test(NAME niyah_train_help_test COMMAND niyah_train --help)

    add_test(NAME niyah_training_fixture_test
        COMMAND niyah_training_fixture
            "${_NIYAH_TRAIN_TOK}" "${_NIYAH_TRAIN_SHARD}"
            "${_NIYAH_TRAIN_SHARD_ALT}"
            "${_NIYAH_TRAIN_CKPT1}" "${_NIYAH_TRAIN_CUR1}"
            "${_NIYAH_TRAIN_CKPT2}" "${_NIYAH_TRAIN_CUR2}")
    set_tests_properties(niyah_training_fixture_test PROPERTIES
        FIXTURES_SETUP niyah_train_files)

    add_test(NAME niyah_train_new_test
        COMMAND niyah_train new
            --tokenizer "${_NIYAH_TRAIN_TOK}"
            --shard "${_NIYAH_TRAIN_SHARD}"
            --checkpoint-out "${_NIYAH_TRAIN_CKPT1}"
            --cursor-out "${_NIYAH_TRAIN_CUR1}"
            --updates 2
            --batch-size 1
            --accumulation-steps 1
            --model-seed 42
            --data-seed 7
            --context-length 4
            --embedding-dim 8
            --layers 1
            --heads 2
            --kv-heads 1
            --ffn-hidden-dim 16
            --rms-norm-eps 0.00001
            --tie-word-embeddings 1
            --learning-rate 0.001
            --beta1 0.9
            --beta2 0.999
            --epsilon 0.00000001
            --weight-decay 0.0
            --max-grad-norm 1.0)
    set_tests_properties(niyah_train_new_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)

    add_test(NAME niyah_cli_run_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_FIXTURE=$<TARGET_FILE:niyah_training_fixture>
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DNIYAH_CLI=$<TARGET_FILE:niyah_cli>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -DBACKEND=cpu
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_run.cmake)

    add_test(NAME niyah_cli_eval_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_FIXTURE=$<TARGET_FILE:niyah_training_fixture>
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DNIYAH_CLI=$<TARGET_FILE:niyah_cli>
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_eval.cmake)

    if(NIYAH_ENABLE_CUDA)
        add_test(NAME niyah_cli_cuda_run_test
            COMMAND ${CMAKE_COMMAND}
                -DNIYAH_FIXTURE=$<TARGET_FILE:niyah_training_fixture>
                -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
                -DNIYAH_CLI=$<TARGET_FILE:niyah_cli>
                -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
                -DBACKEND=cuda
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_run.cmake)
    else()
        add_test(NAME niyah_cli_cuda_unavailable_test
            COMMAND niyah_cli run
                --tokenizer unused
                --checkpoint unused
                --prompt x
                --max-new-tokens 1
                --backend cuda)
        set_tests_properties(
            niyah_cli_cuda_unavailable_test
            PROPERTIES
                WILL_FAIL TRUE)
    endif()

    add_test(NAME niyah_train_finetune_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DTOKENIZER=${_NIYAH_TRAIN_TOK}
            -DBASE_SHARD=${_NIYAH_TRAIN_SHARD}
            -DFINETUNE_SHARD=${_NIYAH_TRAIN_SHARD_ALT}
            -DBASE_CHECKPOINT=${_NIYAH_TRAIN_CKPT1}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_train_finetune.cmake)
    set_tests_properties(niyah_train_finetune_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files
        DEPENDS niyah_train_new_test)

    add_test(NAME niyah_train_resume_test
        COMMAND niyah_train resume
            --tokenizer "${_NIYAH_TRAIN_TOK}"
            --shard "${_NIYAH_TRAIN_SHARD}"
            --checkpoint-in "${_NIYAH_TRAIN_CKPT1}"
            --cursor-in "${_NIYAH_TRAIN_CUR1}"
            --checkpoint-out "${_NIYAH_TRAIN_CKPT2}"
            --cursor-out "${_NIYAH_TRAIN_CUR2}"
            --updates 2
            --batch-size 1
            --accumulation-steps 1)
    set_tests_properties(niyah_train_resume_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files
        DEPENDS niyah_train_new_test)

    add_test(NAME niyah_train_resume_equivalence_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DTOKENIZER=${_NIYAH_TRAIN_TOK}
            -DSHARD=${_NIYAH_TRAIN_SHARD}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_train_resume_equivalence.cmake)
    set_tests_properties(niyah_train_resume_equivalence_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)

    add_test(NAME niyah_train_warmup_contract_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DTOKENIZER=${_NIYAH_TRAIN_TOK}
            -DSHARD=${_NIYAH_TRAIN_SHARD}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_train_warmup_contract.cmake)
    set_tests_properties(niyah_train_warmup_contract_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)

    add_test(NAME niyah_train_progress_details_test
        COMMAND ${CMAKE_COMMAND}
            -DNIYAH_TRAIN=$<TARGET_FILE:niyah_train>
            -DTOKENIZER=${_NIYAH_TRAIN_TOK}
            -DSHARD=${_NIYAH_TRAIN_SHARD}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_niyah_train_progress_details.cmake)
    set_tests_properties(niyah_train_progress_details_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)

    add_test(NAME niyah_train_resume_dataset_mismatch_test
        COMMAND ${CMAKE_COMMAND}
            "-DNIYAH_TRAIN_EXE=$<TARGET_FILE:niyah_train>"
            "-DNIYAH_TRAIN_TOK=${_NIYAH_TRAIN_TOK}"
            "-DNIYAH_TRAIN_SHARD=${_NIYAH_TRAIN_SHARD}"
            "-DNIYAH_TRAIN_SHARD_ALT=${_NIYAH_TRAIN_SHARD_ALT}"
            "-DNIYAH_TRAIN_CKPT=${_NIYAH_TRAIN_CKPT3}"
            "-DNIYAH_TRAIN_CUR=${_NIYAH_TRAIN_CUR3}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_train_resume_mismatch.cmake")
    set_tests_properties(niyah_train_resume_dataset_mismatch_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)

    add_test(NAME niyah_train_multishard_test
        COMMAND ${CMAKE_COMMAND}
            "-DNIYAH_TRAIN_EXE=$<TARGET_FILE:niyah_train>"
            "-DNIYAH_TRAIN_TOK=${_NIYAH_TRAIN_TOK}"
            "-DNIYAH_TRAIN_SHARD_A=${_NIYAH_TRAIN_SHARD}"
            "-DNIYAH_TRAIN_SHARD_B=${_NIYAH_TRAIN_SHARD_ALT}"
            "-DNIYAH_TRAIN_MULTI_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/niyah_train_multishard"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_train_multishard.cmake")
    set_tests_properties(niyah_train_multishard_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)

    add_test(NAME niyah_train_pair_mismatch_test
        COMMAND ${CMAKE_COMMAND}
            "-DNIYAH_TRAIN_EXE=$<TARGET_FILE:niyah_train>"
            "-DNIYAH_TRAIN_TOK=${_NIYAH_TRAIN_TOK}"
            "-DNIYAH_TRAIN_SHARD=${_NIYAH_TRAIN_SHARD}"
            "-DNIYAH_TRAIN_PAIR_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/niyah_train_pair"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_train_pair_mismatch.cmake")
    set_tests_properties(niyah_train_pair_mismatch_test PROPERTIES
        FIXTURES_REQUIRED niyah_train_files)
endif()

# Phalanx: optional CUDA component with static VRAM arenas (CUDA VMM).
# Not a prerequisite for training.
option(NIYAH_ENABLE_PHALANX "Build optional Phalanx gate" OFF)
if(NIYAH_ENABLE_CUDA AND NIYAH_ENABLE_PHALANX)
    add_library(phalanx_gate SHARED phalanx_gate.cu)
    target_compile_definitions(phalanx_gate PRIVATE PHALANX_BUILD_DLL)
    target_link_libraries(phalanx_gate PRIVATE CUDA::cuda_driver CUDA::cudart)
    set_target_properties(phalanx_gate PROPERTIES
        CUDA_STANDARD 17 CUDA_STANDARD_REQUIRED ON CUDA_EXTENSIONS OFF
        CUDA_RUNTIME_LIBRARY Shared POSITION_INDEPENDENT_CODE ON
        BUILD_RPATH_USE_ORIGIN ON)
    if(NIYAH_BUILD_TESTS)
        # main exists only in the PHALANX_SELF_TEST compilation of this source.
        add_executable(niyah_phalanx_gate_test phalanx_gate.cu)
        target_compile_definitions(niyah_phalanx_gate_test PRIVATE PHALANX_SELF_TEST)
        target_link_libraries(niyah_phalanx_gate_test PRIVATE CUDA::cuda_driver CUDA::cudart)
        set_target_properties(niyah_phalanx_gate_test PROPERTIES
            CUDA_STANDARD 17 CUDA_STANDARD_REQUIRED ON CUDA_EXTENSIONS OFF
            CUDA_RUNTIME_LIBRARY Shared)
        add_test(NAME niyah_phalanx_gate_test COMMAND niyah_phalanx_gate_test)
        set_tests_properties(niyah_phalanx_gate_test PROPERTIES
            LABELS "cuda;phalanx" RUN_SERIAL TRUE)
    endif()
endif()

# Fixed-capacity page-protected byte arenas (sealed control + resettable data).
# Linux x86-64 and Windows x64 only; the edge SDK arena generalizes it.
set(_niyah_sovereign_default OFF)
if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
    set(_niyah_sovereign_default ON)
endif()
option(NIYAH_ENABLE_SOVEREIGN_MEMORY "Build fixed-capacity page-protected byte arenas"
       ${_niyah_sovereign_default})
if(NIYAH_ENABLE_SOVEREIGN_MEMORY)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
       NOT (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux") OR
       NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
        message(FATAL_ERROR "Sovereign byte arenas require Windows x64 or Linux x86-64")
    endif()
    add_library(niyah_sovereign_mem STATIC src/sovereign_mem.c)
    target_include_directories(niyah_sovereign_mem PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    set_target_properties(niyah_sovereign_mem PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(niyah_sovereign_mem PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_sovereign_mem PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    if(NIYAH_BUILD_TESTS AND NOT WIN32)
        add_executable(niyah_sovereign_mem_test
            tests/test_sovereign_mem.c src/sovereign_mem.c)
        target_include_directories(niyah_sovereign_mem_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_compile_definitions(niyah_sovereign_mem_test PRIVATE SOVEREIGN_MEM_TESTING)
        target_compile_options(niyah_sovereign_mem_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME niyah_sovereign_mem_test COMMAND niyah_sovereign_mem_test)
        set_tests_properties(niyah_sovereign_mem_test PROPERTIES LABELS "host;memory" TIMEOUT 90)
    endif()
endif()

include(GNUInstallDirs)

install(TARGETS niyah
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)

install(TARGETS niyah_cli niyah_train niyah_probe
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/niyah"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    FILES_MATCHING PATTERN "*.h"
)

install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
    DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)

set(CPACK_PACKAGE_NAME "Niyah.Engine")
set(CPACK_PACKAGE_VENDOR "Niyah.Engine")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Native C11 autoregressive language-model runtime and training engine")
set(CPACK_PACKAGE_FILE_NAME
    "Niyah.Engine-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
include(CPack)

if(NIYAH_BUILD_TESTS)
    add_executable(
        niyah_training_gradient_accumulator_test
        tests/test_training_gradient_accumulator.c
    )

    target_link_libraries(
        niyah_training_gradient_accumulator_test
        PRIVATE niyah
    )

    if(MSVC)
        target_compile_options(
            niyah_training_gradient_accumulator_test
            PRIVATE /W4 /WX
        )
    else()
        target_compile_options(
            niyah_training_gradient_accumulator_test
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Werror
        )
    endif()

    add_test(
        NAME niyah_training_gradient_accumulator_test
        COMMAND niyah_training_gradient_accumulator_test
    )
endif()

if(NIYAH_BUILD_TESTS)
    add_executable(
        niyah_coordination_test
        tests/test_coordination.c
    )

    target_link_libraries(
        niyah_coordination_test
        PRIVATE niyah
    )

    if(MSVC)
        target_compile_options(
            niyah_coordination_test
            PRIVATE /W4 /WX
        )
    else()
        target_compile_options(
            niyah_coordination_test
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Werror
        )
    endif()

    add_test(
        NAME niyah_coordination_test
        COMMAND niyah_coordination_test
    )
endif()

if(NIYAH_BUILD_TESTS)
    add_executable(niyah_oracle_test tests/test_oracle.c)
    target_link_libraries(niyah_oracle_test PRIVATE niyah)
    if(MSVC)
        target_compile_options(niyah_oracle_test PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_oracle_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME niyah_oracle_test COMMAND niyah_oracle_test)
endif()

if(NIYAH_BUILD_TESTS)
    add_executable(niyah_oracle_coordination_test tests/test_oracle_coordination.c)
    target_link_libraries(niyah_oracle_coordination_test PRIVATE niyah)
    if(MSVC)
        target_compile_options(niyah_oracle_coordination_test PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_oracle_coordination_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME niyah_oracle_coordination_test COMMAND niyah_oracle_coordination_test)
endif()

if(NIYAH_BUILD_TESTS)
    add_executable(
        niyah_receipt_test
        tests/test_receipt.c
    )

    target_link_libraries(
        niyah_receipt_test
        PRIVATE niyah
    )

    if(MSVC)
        target_compile_options(
            niyah_receipt_test
            PRIVATE /W4 /WX
        )
    else()
        target_compile_options(
            niyah_receipt_test
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Werror
        )
    endif()

    add_test(
        NAME niyah_receipt_test
        COMMAND niyah_receipt_test
    )
endif()

if(NIYAH_BUILD_TESTS)
    add_executable(
        niyah_receipt_chain_test
        tests/test_receipt_chain.c
    )

    target_link_libraries(
        niyah_receipt_chain_test
        PRIVATE niyah
    )

    if(MSVC)
        target_compile_options(
            niyah_receipt_chain_test
            PRIVATE /W4 /WX
        )
    else()
        target_compile_options(
            niyah_receipt_chain_test
            PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Werror
        )
    endif()

    add_test(
        NAME niyah_receipt_chain_test
        COMMAND niyah_receipt_chain_test
    )
endif()

if(NIYAH_BUILD_TESTS)
    foreach(_test IN ITEMS probe sampler prompt_contract)
        add_executable(niyah_${_test}_test tests/test_${_test}.c)
        target_link_libraries(niyah_${_test}_test PRIVATE niyah)
        target_include_directories(niyah_${_test}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        if(MSVC)
            target_compile_options(niyah_${_test}_test PRIVATE /W4 /WX)
        else()
            target_compile_options(niyah_${_test}_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(NAME niyah_${_test}_test COMMAND niyah_${_test}_test)
    endforeach()
    add_executable(niyah_publication_driver tests/publication_driver.c)
    target_link_libraries(niyah_publication_driver PRIVATE niyah)
    target_include_directories(niyah_publication_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    if(MSVC)
        target_compile_options(niyah_publication_driver PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_publication_driver PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    if(UNIX)
        add_test(NAME niyah_publication_test COMMAND sh
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/publication.sh $<TARGET_FILE:niyah_publication_driver>)
        add_test(NAME niyah_unicode_io_test COMMAND sh
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/unicode_io.sh $<TARGET_FILE:niyah_cli>
            $<TARGET_FILE:niyah_train> $<TARGET_FILE:niyah_probe>)
    endif()
endif()

if(NIYAH_BUILD_TESTS)
    if(NOT WIN32)
        add_executable(niyah_pair_output_paths_test tests/test_pair_output_paths.c)
        target_include_directories(niyah_pair_output_paths_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_link_libraries(niyah_pair_output_paths_test PRIVATE niyah)
        target_compile_options(niyah_pair_output_paths_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME niyah_pair_output_paths_test COMMAND niyah_pair_output_paths_test)
    endif()

    add_executable(niyah_sha256_test tests/test_sha256.c src/niyah_sha256.c)
    target_include_directories(niyah_sha256_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    if(MSVC)
        target_compile_options(niyah_sha256_test PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_sha256_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME niyah_sha256_test COMMAND niyah_sha256_test)
endif()

# Repetition control is a unit test with deterministic decoder/CUDA doubles.
# Real CPU/GPU integration is registered separately; never equate the gates.
if(NIYAH_BUILD_TESTS)
    add_executable(niyah_repetition_control_test
        tests/test_repetition_control.c
        src/niyah_generate.c
        src/niyah_sampler.c
        src/niyah_cuda_generate_repetition.c)
    target_include_directories(niyah_repetition_control_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
    if(NOT MSVC)
        target_link_libraries(niyah_repetition_control_test PRIVATE m)
        target_compile_options(niyah_repetition_control_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    else()
        target_compile_options(niyah_repetition_control_test PRIVATE /W4 /WX)
    endif()
    add_test(NAME niyah_repetition_control_test COMMAND niyah_repetition_control_test)

    add_executable(niyah_generation_repetition_test tests/test_generation_repetition.c)
    target_link_libraries(niyah_generation_repetition_test PRIVATE niyah)
    if(NOT MSVC)
        target_compile_options(niyah_generation_repetition_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    else()
        target_compile_options(niyah_generation_repetition_test PRIVATE /W4 /WX)
    endif()
    add_test(NAME niyah_generation_repetition_test COMMAND niyah_generation_repetition_test)

    if(NIYAH_ENABLE_CUDA)
        add_executable(niyah_cuda_generation_repetition_test tests/test_generation_repetition.c)
        target_compile_definitions(niyah_cuda_generation_repetition_test PRIVATE NIYAH_REPETITION_TEST_CUDA=1)
        target_include_directories(niyah_cuda_generation_repetition_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_link_libraries(niyah_cuda_generation_repetition_test PRIVATE niyah niyah_cuda_backend)
        if(NOT MSVC)
            target_compile_options(niyah_cuda_generation_repetition_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        else()
            target_compile_options(niyah_cuda_generation_repetition_test PRIVATE /W4 /WX)
        endif()
        add_test(NAME niyah_cuda_generation_repetition_test COMMAND niyah_cuda_generation_repetition_test)
    endif()
endif()

# NIYAH_SHARED_GUARD_INTEGRATION_V1
if(NIYAH_BUILD_TESTS)
    add_executable(niyah_shared_guard_test tests/test_shared_guard.c)
    target_include_directories(niyah_shared_guard_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(MSVC)
        target_compile_options(niyah_shared_guard_test PRIVATE /W4 /WX)
    else()
        target_compile_options(niyah_shared_guard_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_link_libraries(niyah_shared_guard_test PRIVATE m)
    endif()
    add_test(NAME niyah_shared_guard_test COMMAND niyah_shared_guard_test)
endif()

add_executable(native_verify tools/native_verify.c)
target_include_directories(native_verify PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(native_verify PRIVATE niyah)
if(MSVC)
    target_compile_options(native_verify PRIVATE /W4 /WX)
else()
    target_compile_options(native_verify PRIVATE -Wall -Wextra -Werror -pedantic -Wvla)
endif()

add_test(NAME native_verify_parse_error_test
         COMMAND native_verify "${CMAKE_CURRENT_BINARY_DIR}/nonexistent_receipt.json")
set_tests_properties(native_verify_parse_error_test PROPERTIES WILL_FAIL TRUE)

add_test(NAME native_verify_matrix_test
    COMMAND "${CMAKE_COMMAND}"
        "-DVERIFIER=$<TARGET_FILE:native_verify>"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/verify_matrix"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_verify_matrix.cmake"
)
