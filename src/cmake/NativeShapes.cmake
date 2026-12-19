# Shared build contract for both the resident project and the isolated shapes.
# These functions create the actual production image targets, not test copies.
function(pal_native_add_ir)
    get_filename_component(native_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    add_library(pal_native_ir SHARED ${native_root}/ir/prompt_ir.cpp ${native_root}/ir/json_scanner.cpp)
    set_target_properties(pal_native_ir PROPERTIES SOVERSION 36)
    set_target_properties(pal_native_ir PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_ir PUBLIC ${native_root}/include ${PAL_NATIVE_LEASE_INCLUDE_DIR})
    target_link_libraries(pal_native_ir PUBLIC nlohmann_json::nlohmann_json)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        # JSON types shared across the value ABI must use one mode. Portal
        # native invocations live exclusively inside the hidden host/image
        # libraries; the CPython boundary keeps its own exception policy.
        target_compile_options(pal_native_ir PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_ir PUBLIC JSON_NOEXCEPTION PRIVATE PAL_NATIVE_REQUIRE_IR_NOEXCEPT=1)
        add_library(pal_native_model_compile_mode INTERFACE)
        target_compile_options(pal_native_model_compile_mode INTERFACE -fno-exceptions)
        target_compile_definitions(pal_native_model_compile_mode INTERFACE PORTAL_NO_EXCEPTION_STRICT=1 PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 PAL_NATIVE_REQUIRE_MODEL_LANE_NOEXCEPT=1)
    endif()
    if(PAL_NATIVE_LEASE_CHECKING)
        target_compile_definitions(pal_native_ir PUBLIC PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
    endif()
endfunction()

function(pal_native_add_shape_images)
    get_filename_component(native_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    foreach(shape IN ITEMS openai_completion anthropic_messages openai_response gemini_interactions)
        add_library(pal_model_${shape} MODULE ${native_root}/model/shapes/${shape}.cpp)
        target_include_directories(pal_model_${shape} PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR} ${native_root}/model)
        target_link_libraries(pal_model_${shape} PRIVATE pal_native_ir OpenSSL::Crypto)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(pal_model_${shape} PRIVATE pal_native_model_compile_mode)
        endif()
        target_compile_definitions(pal_model_${shape} PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
        if(shape STREQUAL "openai_response" AND PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX)
            target_compile_definitions(pal_model_${shape} PRIVATE PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX=1)
        endif()
        if(shape STREQUAL "openai_completion" AND PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX)
            target_compile_definitions(pal_model_${shape} PRIVATE PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX=1)
        endif()
        if(shape STREQUAL "anthropic_messages" AND PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX)
            target_compile_definitions(pal_model_${shape} PRIVATE PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX=1)
        endif()
        if(shape STREQUAL "gemini_interactions" AND PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX)
            target_compile_definitions(pal_model_${shape} PRIVATE PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX=1)
        endif()
        set_target_properties(pal_model_${shape} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        if(APPLE)
            set_target_properties(pal_model_${shape} PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
        elseif(UNIX)
            set_target_properties(pal_model_${shape} PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
        endif()
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(pal_model_${shape} PRIVATE -fno-gnu-unique)
        endif()
    endforeach()
    add_custom_target(pal_native_shapes DEPENDS pal_model_openai_completion
        pal_model_anthropic_messages pal_model_openai_response pal_model_gemini_interactions)
endfunction()

function(pal_native_add_shape_tests)
    get_filename_component(native_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    add_executable(native_shape_validation_noexcept_driver ${native_root}/ir/prompt_ir.cpp ${native_root}/ir/json_scanner.cpp
        ${native_root}/../tests/isolated_demo/developer/shape_validation_noexcept_driver.cpp)
    target_include_directories(native_shape_validation_noexcept_driver PRIVATE
        ${native_root}/include ${native_root}/model ${native_root}/model/shapes
        ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
    target_link_libraries(native_shape_validation_noexcept_driver PRIVATE nlohmann_json::nlohmann_json pthread)
    target_compile_options(native_shape_validation_noexcept_driver PRIVATE -fno-exceptions)
    target_compile_definitions(native_shape_validation_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
    if(PAL_NATIVE_LEASE_CHECKING)
        target_compile_definitions(native_shape_validation_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
    endif()
    add_test(NAME native_shape_validation_noexcept_test COMMAND native_shape_validation_noexcept_driver)
    set_tests_properties(native_shape_validation_noexcept_test PROPERTIES LABELS native-shape TIMEOUT 60)
    add_executable(native_responses_pipeline_benchmark EXCLUDE_FROM_ALL
        ${native_root}/../tests/isolated_demo/developer/responses_pipeline_benchmark.cpp)
    target_include_directories(native_responses_pipeline_benchmark PRIVATE
        ${native_root}/model/shapes ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_compile_options(native_responses_pipeline_benchmark PRIVATE -fno-exceptions)
    target_compile_definitions(native_responses_pipeline_benchmark PRIVATE JSON_NOEXCEPTION)
    target_link_libraries(native_responses_pipeline_benchmark PRIVATE pal_native_ir pthread)
    add_custom_target(pal_native_shape_tests DEPENDS native_shape_validation_noexcept_driver)

    if(PAL_NATIVE_MODEL_NOEXCEPT)
        # Test the actual image encoder/decoder with a finite in-memory port
        # and the same exception mode as the production ABI.
        add_executable(native_shape_image_offline_driver
            ${native_root}/../tests/isolated_demo/developer/shape_image_offline_driver.cpp)
        target_include_directories(native_shape_image_offline_driver PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR})
        target_link_libraries(native_shape_image_offline_driver PRIVATE pal_native_ir pal_native_model_compile_mode ${CMAKE_DL_LIBS})
        add_dependencies(pal_native_shape_tests native_shape_image_offline_driver pal_native_shapes)
        foreach(shape IN ITEMS openai_completion anthropic_messages openai_response gemini_interactions)
            add_test(NAME native_shape_image_${shape}
                COMMAND native_shape_image_offline_driver ${shape} $<TARGET_FILE:pal_model_${shape}>)
            set_tests_properties(native_shape_image_${shape} PROPERTIES LABELS native-shape TIMEOUT 30)
        endforeach()
        foreach(pair IN ITEMS "openai_response|RESPONSES" "openai_completion|CHAT"
                              "anthropic_messages|ANTHROPIC" "gemini_interactions|GEMINI")
            string(REPLACE "|" ";" fields "${pair}")
            list(GET fields 0 shape)
            list(GET fields 1 family)
            if(PAL_NATIVE_${family}_CONTIGUOUS_PREFIX)
                set(round_prefix_expect arena)
            else()
                set(round_prefix_expect baseline)
            endif()
            add_test(NAME native_${shape}_sealed_round_prefix
                COMMAND native_shape_image_offline_driver --sealed-round-prefix ${shape}
                    $<TARGET_FILE:pal_model_${shape}> ${round_prefix_expect})
            set_tests_properties(native_${shape}_sealed_round_prefix PROPERTIES
                LABELS native-shape TIMEOUT 30)
            if(PAL_NATIVE_${family}_CONTIGUOUS_PREFIX)
                add_test(NAME native_${shape}_capped_wire_corpus
                    COMMAND native_shape_image_offline_driver --capped-wire-corpus ${shape}
                        $<TARGET_FILE:pal_model_${shape}> capped)
                set_tests_properties(native_${shape}_capped_wire_corpus PROPERTIES
                    LABELS native-shape TIMEOUT 60)
            endif()
        endforeach()
        add_executable(native_capped_wire_packer_driver
            ${native_root}/../tests/isolated_demo/developer/capped_wire_packer_driver.cpp)
        target_include_directories(native_capped_wire_packer_driver PRIVATE
            ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_capped_wire_packer_driver PRIVATE
            pal_native_ir pal_native_model_compile_mode OpenSSL::Crypto)
        add_dependencies(pal_native_shape_tests native_capped_wire_packer_driver)
        add_test(NAME native_capped_wire_packer COMMAND native_capped_wire_packer_driver)
        set_tests_properties(native_capped_wire_packer PROPERTIES LABELS native-shape TIMEOUT 30)
        if(PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX)
            set(responses_prefix_expect arena)
        else()
            set(responses_prefix_expect baseline)
        endif()
        add_test(NAME native_responses_prefix_snapshot
            COMMAND native_shape_image_offline_driver --responses-prefix openai_response
                $<TARGET_FILE:pal_model_openai_response> ${responses_prefix_expect})
        set_tests_properties(native_responses_prefix_snapshot PROPERTIES
            LABELS native-shape TIMEOUT 30)
        if(PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX)
            add_test(NAME native_responses_capped_heartbeat
                COMMAND native_shape_image_offline_driver --responses-rollover openai_response
                    $<TARGET_FILE:pal_model_openai_response> capped)
            set_tests_properties(native_responses_capped_heartbeat PROPERTIES
                LABELS native-shape TIMEOUT 60)
        endif()
        if(PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX)
            set(chat_prefix_expect arena)
        else()
            set(chat_prefix_expect baseline)
        endif()
        add_test(NAME native_chat_prefix_snapshot
            COMMAND native_shape_image_offline_driver --chat-prefix openai_completion
                $<TARGET_FILE:pal_model_openai_completion> ${chat_prefix_expect})
        set_tests_properties(native_chat_prefix_snapshot PROPERTIES LABELS native-shape TIMEOUT 30)
        foreach(pair IN ITEMS "anthropic_messages|ANTHROPIC" "gemini_interactions|GEMINI")
            string(REPLACE "|" ";" fields "${pair}")
            list(GET fields 0 shape)
            list(GET fields 1 family)
            if(PAL_NATIVE_${family}_CONTIGUOUS_PREFIX)
                set(prefix_expect arena)
            else()
                set(prefix_expect baseline)
            endif()
            add_test(NAME native_${shape}_prefix_snapshot
                COMMAND native_shape_image_offline_driver --ordinary-prefix ${shape}
                    $<TARGET_FILE:pal_model_${shape}> ${prefix_expect})
            set_tests_properties(native_${shape}_prefix_snapshot PROPERTIES
                LABELS native-shape TIMEOUT 30)
        endforeach()
    endif()

    # The checked-in oracle tests require only pytest, no Pal installation
    # or provider SDKs. Opt in with a test interpreter, never discover one
    # that silently cannot run the suite.
    if(PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE)
        get_filename_component(repo_root "${native_root}/.." ABSOLUTE)
        set(test_dir "${repo_root}/tests/isolated_demo/developer")
        execute_process(COMMAND "${PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE}" -c "import pytest"
            RESULT_VARIABLE pytest_import OUTPUT_QUIET ERROR_QUIET)
        if(NOT pytest_import STREQUAL "0")
            message(FATAL_ERROR "PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE must provide pytest")
        endif()
        add_test(NAME native_shape_sdk_corpus
            COMMAND ${CMAKE_COMMAND} -E env "PAL_NATIVE_MODEL_BUILD=$<TARGET_FILE_DIR:native_shape_validation_noexcept_driver>"
                "PYTHONPATH=${repo_root}" "PYTHONNOUSERSITE=1" "PYTEST_DISABLE_PLUGIN_AUTOLOAD=1"
                "${PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE}" -m pytest -q
                --confcutdir "${test_dir}"
                "${test_dir}/test_native_sdk_protocol.py"
                "${test_dir}/test_native_independent_shape_protocol.py")
        set_tests_properties(native_shape_sdk_corpus PROPERTIES LABELS native-shape TIMEOUT 120 WORKING_DIRECTORY "${repo_root}")
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            add_test(NAME native_shape_image_corpus
                COMMAND ${CMAKE_COMMAND} -E env "PAL_NATIVE_MODEL_BUILD=$<TARGET_FILE_DIR:native_shape_image_offline_driver>"
                    "PYTHONPATH=${repo_root}" "PYTHONNOUSERSITE=1" "PYTEST_DISABLE_PLUGIN_AUTOLOAD=1"
                    "${PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE}" -m pytest -q
                    --confcutdir "${test_dir}"
                    "${test_dir}/test_native_shape_image_corpus.py")
            set_tests_properties(native_shape_image_corpus PROPERTIES LABELS native-shape TIMEOUT 120 WORKING_DIRECTORY "${repo_root}")
        endif()
    endif()
endfunction()
