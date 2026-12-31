cmake_minimum_required(VERSION 3.25)
project(pal_native_core LANGUAGES CXX)

# Offline native resident and differential experiment project. The native wheel
# builds only _pal_native_resident; the standalone demo remains opt-in.
# No download happens at configure or build time.

option(PAL_NATIVE_ANTHROPIC_CONTIGUOUS_PREFIX "Experiment with contiguous non-economic Anthropic L" OFF)
option(PAL_NATIVE_GEMINI_CONTIGUOUS_PREFIX "Experiment with contiguous full-replay Gemini L" OFF)
option(PAL_NATIVE_CHAT_CONTIGUOUS_PREFIX "Experiment with contiguous implicit-cache Chat L wire storage" OFF)
option(PAL_NATIVE_RESPONSES_CONTIGUOUS_PREFIX "Experiment with contiguous Responses L wire storage" OFF)
option(PAL_NATIVE_SHAPES_ONLY "Build only the standalone native shape images and codec tests" OFF)
set(PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE "" CACHE FILEPATH "Optional pytest interpreter for offline shape oracle tests")
if(PAL_NATIVE_SHAPES_ONLY)
    # A separate build profile: do not configure any resident, demo, HTTP
    # transport, Python extension or model assembly targets.
    set(PAL_NATIVE_BUILD_APP OFF)
    set(PAL_NATIVE_BUILD_LIVE OFF)
    set(PAL_NATIVE_BUILD_RESIDENT_OWNER OFF)
    set(PAL_NATIVE_BUILD_BOOTSTRAP OFF)
    set(PAL_NATIVE_BUILD_HTTP OFF)
    set(PAL_NATIVE_BUILD_IR ON)
    set(PAL_NATIVE_MODEL_NOEXCEPT ON)
endif()

option(PAL_NATIVE_BUILD_APP
    "Build the pal-native-demo executable (needs the pinned dependency sources and libraries)" ON)
option(PAL_NATIVE_BUILD_TESTS "Build the isolated_demo developer tests" ON)
option(PAL_NATIVE_BUILD_LIVE "Build the Portal asynchronous resident extension" OFF)
option(PAL_NATIVE_BUILD_CHANNEL_LANGUAGE_EDGE "Build the optional Portal human channel language image and test host" OFF)
option(PAL_NATIVE_BUILD_RESIDENT_OWNER "Build the independent resident owner library" OFF)
option(PAL_NATIVE_BUILD_BOOTSTRAP "Build the independent native CLI (implemented startup commands only)" OFF)
option(PAL_NATIVE_BUILD_HTTP "Build the provider-neutral native HTTP port" OFF)
option(PAL_NATIVE_BUILD_IR "Build the typed model IR and service boundary" OFF)
option(PAL_NATIVE_MODEL_NOEXCEPT "Build a consistent exception-disabled model host, IR and shape images" OFF)
if(PAL_NATIVE_MODEL_NOEXCEPT)
    if(NOT PAL_NATIVE_BUILD_IR OR NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "PAL_NATIVE_MODEL_NOEXCEPT requires IR build with GCC/Clang")
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra")

# The actual resident reducer has a typed startup and receipt contract.
# The CPython/Portal edge remains a separately compiled exception boundary.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(live/effect_values.cpp PROPERTIES
        COMPILE_OPTIONS "-fno-exceptions"
        COMPILE_DEFINITIONS PAL_NATIVE_REQUIRE_EFFECT_NOEXCEPT=1)
    set_source_files_properties(kernel/stagnation.cpp PROPERTIES
        COMPILE_OPTIONS "-fno-exceptions"
        COMPILE_DEFINITIONS PAL_NATIVE_REQUIRE_STAGNATION_NOEXCEPT=1)
    set_source_files_properties(kernel/resident.cpp PROPERTIES
        COMPILE_OPTIONS "-fno-exceptions"
        COMPILE_DEFINITIONS PAL_NATIVE_REQUIRE_RESIDENT_NOEXCEPT=1)
    set_source_files_properties(transport/http.cpp transport/http_bridge.cpp PROPERTIES
        COMPILE_OPTIONS "-fno-exceptions"
        COMPILE_DEFINITIONS PAL_NATIVE_REQUIRE_HTTP_NOEXCEPT=1)
    set_source_files_properties(transport/websocket.cpp transport/websocket_bridge.cpp PROPERTIES
        COMPILE_OPTIONS "-fno-exceptions"
        COMPILE_DEFINITIONS PAL_NATIVE_REQUIRE_WEBSOCKET_NOEXCEPT=1)
endif()

# Revisions this project was verified against. Documented here instead of fetched, so
# a mismatch is a visible input blocker rather than a silent substitution.
set(PAL_NATIVE_FLUX_FOUNDRY_PIN "08300b3fc7240a810651549ecfa4fa898b99f027" CACHE STRING
    "Flux Foundry revision providing the bounded FF loop and libuv bindings")
set(PAL_NATIVE_JACQUARD_PIN "1a5176486bb1bb6396ec03733e823d937f370933" CACHE STRING
    "Jacquard revision providing the generated production DSL")
set(PAL_NATIVE_PORTAL_PIN "18a6752d07e89c9ef96e1b1076dff4e148371c1f" CACHE STRING
    "Portal revision providing the typed in-process Python binding")
set(PAL_NATIVE_LEASE_PIN "f99738a73fdfef0fcd3684b6e63e746273283345" CACHE STRING
    "Lease revision for scoped native history access")
set(PAL_NATIVE_CCTZ_PIN "981dc6b192121ebbae8431c26069cadbb86b5930" CACHE STRING
    "CCTZ v2.4 system IANA calendar conversion")
set(PAL_NATIVE_CCTZ_SOURCE_DIR "$ENV{PAL_NATIVE_CCTZ_SOURCE_DIR}" CACHE PATH "Local pinned CCTZ source root")
set(PAL_NATIVE_PAL_REFERENCE_COMMIT "8ad7788cc32a2d95431adbfe3dedd9a1ac89ac00" CACHE STRING
    "Pal reference tree whose Python environment provides the effect implementations")

# Explicit overrides for the pinned, header-only C++ projects. No synthetic archives
# or network resolution. The Portal checkout must also include the binding extension.
set(PAL_NATIVE_FF_INCLUDE_DIR "" CACHE PATH "Flux Foundry header root")
set(PAL_NATIVE_JACQUARD_INCLUDE_DIR "" CACHE PATH "Jacquard DSL header root")
set(PAL_NATIVE_PORTAL_INCLUDE_DIR "" CACHE PATH "Portal header root with the Python binding extension")
set(PAL_NATIVE_LEASE_INCLUDE_DIR "" CACHE PATH "Lease header root")
option(PAL_NATIVE_LEASE_CHECKING "Enable Lease access checking also in optimized native builds" OFF)
# The pinned Lease selects checking from NDEBUG, unconditionally. Keep
# the assertion mode consistent across all native targets, including HTTP
# and FF/Portal consumers, while retaining the selected optimization level.
if(PAL_NATIVE_LEASE_CHECKING)
    if(MSVC)
        add_compile_options(/UNDEBUG)
    else()
        add_compile_options(-UNDEBUG)
    endif()
endif()
set(PAL_NATIVE_PYTHON_EXECUTABLE "" CACHE FILEPATH
    "Pal Python >=3.11 interpreter used for embedding and the separate reference adapter")

function(pal_native_require variable pin purpose)
    if("${${variable}}" STREQUAL "")
        message(FATAL_ERROR
            "input blocker: ${variable} is empty. Set it to the local source override for "
            "${purpose} at ${pin}; this project never resolves that pin over the network.")
    endif()
    if(NOT EXISTS "${${variable}}")
        message(FATAL_ERROR
            "input blocker: ${variable} points at '${${variable}}', which does not exist. "
            "Provide the verified local build of ${purpose} at ${pin}.")
    endif()
endfunction()

# Generated atomic relations have their own include root to avoid exposing
# unrelated private detail headers to dependency includes.
include_directories("${CMAKE_CURRENT_SOURCE_DIR}/detail/atomic")
# Shared immutable IR and reply pins use FF storage and Jacquard signals.
foreach(dependency IN ITEMS PAL_NATIVE_FF_INCLUDE_DIR PAL_NATIVE_JACQUARD_INCLUDE_DIR PAL_NATIVE_LEASE_INCLUDE_DIR)
    if(${dependency})
        include_directories("${${dependency}}")
    endif()
endforeach()
set(PAL_NATIVE_LIMITED_CPP_DIR "" CACHE PATH "Limited C++ source tree for checked Pal targets")
option(PAL_NATIVE_LIMITED_CPP_ALL "Check every native Pal target with Limited C++ (experimental)" OFF)
if(PAL_NATIVE_LIMITED_CPP_ALL AND NOT PAL_NATIVE_LIMITED_CPP_DIR)
    message(FATAL_ERROR "PAL_NATIVE_LIMITED_CPP_ALL requires PAL_NATIVE_LIMITED_CPP_DIR")
endif()
if(PAL_NATIVE_LIMITED_CPP_DIR)
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    add_subdirectory("${PAL_NATIVE_LIMITED_CPP_DIR}" limited_cpp EXCLUDE_FROM_ALL)
    # Inline definitions must use the same transfer primitive in every Pal TU.
    add_compile_definitions(PAL_LIMITED_CPP=1)
    include_directories(SYSTEM "${PAL_NATIVE_LIMITED_CPP_DIR}/include")
    if(PAL_NATIVE_FF_INCLUDE_DIR)
        # Keep the pinned FF dependency outside Pal's numeric diagnostics.
        include_directories(SYSTEM "${PAL_NATIVE_FF_INCLUDE_DIR}")
    endif()
    set(pal_checked_roots "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../tests")
    if(PAL_NATIVE_LIMITED_CPP_ALL)
        # Check actual diagnostics, including LCPP020–031, before compiling any
        # strict target. Loading an older lcpp.so alone would silently pass.
        file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/limited_cpp" probe_dir)
        set(policy_stamp "${CMAKE_CURRENT_BINARY_DIR}/pal-lcpp-policy.stamp")
        add_custom_command(OUTPUT "${policy_stamp}"
            COMMAND "${CMAKE_CXX_COMPILER}" -std=c++20 -fsyntax-only -fno-exceptions -ferror-limit=0
                "-fplugin=$<TARGET_FILE:lcpp_plugin>" -Xclang -add-plugin -Xclang lcpp
                "-fplugin-arg-lcpp-sdk=${PAL_NATIVE_LIMITED_CPP_DIR}/include"
                "-fplugin-arg-lcpp-roots=${probe_dir}"
                -Xclang -verify -Xclang -verify-ignore-unexpected=note "${probe_dir}/contract.cpp"
            COMMAND "${CMAKE_COMMAND}" -E touch "${policy_stamp}"
            COMMENT "Checking Limited C++ business rules (LCPP005, LCPP019–031)"
            DEPENDS lcpp_plugin "${probe_dir}/contract.cpp" VERBATIM)
        add_custom_target(pal_lcpp_policy DEPENDS "${policy_stamp}")
        # Defer until all targets exist, including the shapes-only configuration.
        function(pal_check_all_native_targets)
            get_property(targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
            foreach(target IN LISTS targets)
                get_target_property(kind "${target}" TYPE)
                if(kind MATCHES "^(UTILITY|INTERFACE_LIBRARY)$" OR target STREQUAL "pal_native_cctz")
                    continue()
                endif()
                add_dependencies("${target}" pal_lcpp_policy)
                # These targets already opt in below, including PCRE2's scoped permission.
                if(target STREQUAL "pal_checked_compact" OR target STREQUAL "pal_native_archive_redaction"
                   OR target STREQUAL "native_identity_projection_driver")
                    continue()
                endif()
                # Fixed open/openat and close-on-exec operations. Callers still select all flags,
                # paths, modes and ownership under the full business rules.
                set(abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/posix/open")
                # dlopen credits and typed function lookup only. Lifetime,
                # provenance, ABI and quarantine decisions remain checked.
                list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/posix/loader")
                set(thread_users pal_native_resident_owner native_resident_noexcept_driver native_recovery_claim_driver
                    native_http_bridge_driver native_ws_bridge_driver native_model_registry_noexcept_driver
                    pal_native_model_host native_model_observation_noexcept_driver native_identity_read_lane_driver
                    native_l3_inventory_lane_driver native_resident_journal_driver native_closed_wire_test_common native_review_coordinator_driver
                    native_review_store_driver pal_native_cold_restore pal_native_dialogue pal_native_human_session
                    pal_native_resident_bootstrap)
                # Only fixture::Worker's existing typed uv_thread_create adapter.
                list(APPEND thread_users native_http_pool_noexcept_driver native_ws_port_driver
                    native_model_service_driver native_model_socket_owner_driver native_cache_notice_lifetime_driver
                    native_dialogue_driver native_text_portal_driver native_local_hub_driver native_channel_hub_driver
                    native_tool_execution_driver native_dialogue_tool_loop_driver native_sidecar_driver
                    native_kernel_developer_fixture native_kernel_verifier_fixture)
                if(target IN_LIST thread_users)
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/uv/thread")
                endif()
                if(target STREQUAL "native_resident_noexcept_driver" OR target STREQUAL "pal_native_resident_bootstrap")
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/uv/walk")
                endif()
                # The only accesses to uv_stdio_container_t and siginfo_t union payloads.
                set(process_users _pal_plugin_manager native_plugin_service_driver native_sidecar_driver pal_native_dialogue)
                if(target IN_LIST process_users)
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/posix/process")
                endif()
                set(sqlite_option_users dreaming sqlite_vec_l3 pal_native_dialogue native_dialogue_driver
                    native_personal_semantics_driver native_text_portal_driver)
                if(target IN_LIST sqlite_option_users)
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/sqlite/config")
                endif()
                # CPython retains writable PyModuleDef and PyMethodDef instances.
                # All manifest declarations, conversions and callbacks stay checked.
                set(cpython_images _pal_artifact_metadata _pal_bunshin_guards _pal_checklist _pal_dreaming
                    _pal_execution_approval _pal_execution_logical _pal_execution_process _pal_plugin_manager
                    _pal_sidecar pal_native_python_human_queue)
                if(target IN_LIST cpython_images)
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/live/abi/cpython")
                endif()
                # FF's cancellation delegate and allocator ABI only.
                set(cancel_users _pal_execution_logical _pal_execution_process native_execution_gate_driver
                    native_file_commit_driver native_file_io_driver native_file_mutation_driver native_file_read_driver
                    native_file_registry_driver native_file_text_driver native_local_process_driver native_read_window_benchmark
                    native_snapshot_capture_driver pal_native_dialogue)
                if(target IN_LIST cancel_users)
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/ff/cancel")
                endif()
                # Only the private libcurl ABI has access to erased native handles,
                # variadic option pairs and the tagged CURLMSG_DONE union.
                if(target STREQUAL "pal_native_http" OR target STREQUAL "native_http_noexcept_driver"
                   OR target STREQUAL "native_http_pool_noexcept_driver")
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/transport/abi/curl")
                endif()
                if(target STREQUAL "native_tool_execution_driver")
                    # Fixed SQLite auto-extension and hook ABI callbacks for fault injection.
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/abi/sqlite")
                endif()
                if(target STREQUAL "native_responses_pipeline_benchmark")
                    list(APPEND abi_headers "${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/abi/pipeline")
                endif()
                limited_cpp_enable("${target}" ROOTS ${pal_checked_roots}
                    TRUSTED ${abi_headers}
                    ALLOCATE "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/storage"
                    CONSTRUCT "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/storage"
                    UNSAFE_REINTERPRET
                        "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/sqlite"
                        "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/uv"
                        "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/octets"
                        "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/posix")
            endforeach()
        endfunction()
        cmake_language(DEFER CALL pal_check_all_native_targets)
    endif()
    add_library(pal_checked_compact OBJECT model/compact_admission.cpp)
    target_include_directories(pal_checked_compact PRIVATE include model "${PAL_NATIVE_JACQUARD_INCLUDE_DIR}")
    target_compile_options(pal_checked_compact PRIVATE -fno-exceptions)
    set_target_properties(pal_checked_compact PROPERTIES POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    limited_cpp_enable(pal_checked_compact ROOTS ${pal_checked_roots})
    if(PAL_NATIVE_BUILD_TESTS)
        enable_testing()
        add_executable(native_checked_compact ../tests/isolated_demo/developer/checked_compact.cpp)
        target_link_libraries(native_checked_compact PRIVATE pal_checked_compact)
        target_include_directories(native_checked_compact PRIVATE include model "${PAL_NATIVE_JACQUARD_INCLUDE_DIR}")
        target_compile_options(native_checked_compact PRIVATE -fno-exceptions)
        add_test(NAME native_checked_compact COMMAND native_checked_compact)
    endif()
endif()

include(cmake/NativeShapes.cmake)
if(PAL_NATIVE_SHAPES_ONLY)
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    pal_native_require(PAL_NATIVE_PORTAL_INCLUDE_DIR "${PAL_NATIVE_PORTAL_PIN}" "Portal")
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    pal_native_require(PAL_NATIVE_FF_INCLUDE_DIR "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    find_package(nlohmann_json 3.11 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    pal_native_add_ir()
    pal_native_add_shape_images()
    if(PAL_NATIVE_BUILD_TESTS)
        enable_testing()
        pal_native_add_shape_tests()
    endif()
    return()
endif()

# Searchable history masking is a passive owner operation; the native
# shapes-only profile has no dependency on these rules or PCRE2.
if(PAL_NATIVE_BUILD_RESIDENT_OWNER OR PAL_NATIVE_BUILD_LIVE OR
   (PAL_NATIVE_BUILD_IR AND (PAL_NATIVE_BUILD_APP OR PAL_NATIVE_BUILD_TESTS)))
    find_package(nlohmann_json 3.11 REQUIRED)
    find_path(PAL_NATIVE_PCRE2_INCLUDE_DIR NAMES pcre2.h REQUIRED)
    find_library(PAL_NATIVE_PCRE2_LIBRARY NAMES pcre2-8 REQUIRED)
    # Match the selected Python oracle's Unicode categories even when the
    # host PCRE2 uses a newer Unicode database. This is build-time only.
    if(PAL_NATIVE_PYTHON_EXECUTABLE)
        set(Python3_EXECUTABLE "${PAL_NATIVE_PYTHON_EXECUTABLE}")
    endif()
    find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
    set(PAL_NATIVE_ARCHIVE_UNICODE "${CMAKE_CURRENT_BINARY_DIR}/generated/archive_unicode.inc")
    add_custom_command(OUTPUT "${PAL_NATIVE_ARCHIVE_UNICODE}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/security/generate_archive_unicode.py" "${PAL_NATIVE_ARCHIVE_UNICODE}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/security/generate_archive_unicode.py" "${Python3_EXECUTABLE}"
        VERBATIM)
    add_library(pal_native_archive_redaction STATIC security/archive_redaction.cpp "${PAL_NATIVE_ARCHIVE_UNICODE}")
    set_target_properties(pal_native_archive_redaction PROPERTIES POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_include_directories(pal_native_archive_redaction PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/security
        PRIVATE ${PAL_NATIVE_PCRE2_INCLUDE_DIR} "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(pal_native_archive_redaction PRIVATE nlohmann_json::nlohmann_json ${PAL_NATIVE_PCRE2_LIBRARY})
    target_compile_definitions(pal_native_archive_redaction PRIVATE JSON_NOEXCEPTION)
    if(PAL_NATIVE_LIMITED_CPP_DIR)
        limited_cpp_enable(pal_native_archive_redaction ROOTS ${pal_checked_roots}
            UNSAFE_REINTERPRET "${CMAKE_CURRENT_SOURCE_DIR}/include/pal_native/interop/octets")
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_archive_redaction PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_archive_redaction PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    if(PAL_NATIVE_BUILD_TESTS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_executable(native_archive_redaction_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/archive_redaction_driver.cpp)
        target_link_libraries(native_archive_redaction_driver PRIVATE pal_native_archive_redaction nlohmann_json::nlohmann_json)
        target_compile_options(native_archive_redaction_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_archive_redaction_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        add_test(NAME native_archive_redaction_test COMMAND native_archive_redaction_driver --self-test)
    endif()
endif()

add_library(pal_native_demo_core STATIC
    demo/demo_input.cpp
    demo/evidence_compare.cpp
    demo/observable_compare.cpp
    demo/memory_metrics.cpp
    demo/report.cpp
    demo/run_plan.cpp
    demo/stale_receipts.cpp
    demo/supervisor.cpp)
target_include_directories(pal_native_demo_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/demo)

if(PAL_NATIVE_BUILD_APP OR PAL_NATIVE_BUILD_LIVE)
    pal_native_require(PAL_NATIVE_FF_INCLUDE_DIR "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    pal_native_require(PAL_NATIVE_PORTAL_INCLUDE_DIR "${PAL_NATIVE_PORTAL_PIN}" "Portal")
    pal_native_require(PAL_NATIVE_PYTHON_EXECUTABLE "${PAL_NATIVE_PAL_REFERENCE_COMMIT}"
        "the Pal Python environment")

    set(Python3_EXECUTABLE "${PAL_NATIVE_PYTHON_EXECUTABLE}")
    find_package(Python3 3.11 COMPONENTS Interpreter Development.Embed Development.Module QUIET)
    if(NOT Python3_FOUND)
        message(FATAL_ERROR "input blocker: the selected Pal Python needs matching CPython embedding headers and library (>= 3.11).")
    endif()

endif()

if(PAL_NATIVE_BUILD_APP OR PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_RESIDENT_OWNER OR
   PAL_NATIVE_BUILD_TESTS OR PAL_NATIVE_BUILD_HTTP)
    find_library(PAL_NATIVE_LIBUV_LIBRARY uv)
    if(NOT PAL_NATIVE_LIBUV_LIBRARY)
        message(FATAL_ERROR "input blocker: libuv is required for native owner affinity checks.")
    endif()
    # A non-system installation (e.g. Homebrew) needs its header path on
    # every consumer, including standalone tests of inline owner checks.
    get_filename_component(_pal_uv_libdir "${PAL_NATIVE_LIBUV_LIBRARY}" DIRECTORY)
    find_path(PAL_NATIVE_LIBUV_INCLUDE_DIR uv.h HINTS "${_pal_uv_libdir}/../include" REQUIRED)
    add_library(pal_native_libuv UNKNOWN IMPORTED)
    set_target_properties(pal_native_libuv PROPERTIES
        IMPORTED_LOCATION "${PAL_NATIVE_LIBUV_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${PAL_NATIVE_LIBUV_INCLUDE_DIR}")
endif()

# One authoritative reducer library, independent of the CPython edge.
if(PAL_NATIVE_BUILD_APP OR PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_RESIDENT_OWNER OR
   (PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_JACQUARD_INCLUDE_DIR AND PAL_NATIVE_LIBUV_LIBRARY))
    pal_native_require(PAL_NATIVE_FF_INCLUDE_DIR "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    add_library(pal_native_resident_owner STATIC kernel/resident.cpp)
    set_target_properties(pal_native_resident_owner PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_resident_owner PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${PAL_NATIVE_FF_INCLUDE_DIR}
        ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
    target_link_libraries(pal_native_resident_owner PUBLIC pal_native_libuv pthread)
endif()

# The typed startup configuration loader is usable by an independent
# resident and by the live Portal edge. No dependency is downloaded here.
if(PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_RESIDENT_OWNER OR PAL_NATIVE_BUILD_BOOTSTRAP)
    find_path(PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR NAMES toml++/toml.hpp REQUIRED)
    add_library(pal_native_config STATIC config/runtime_config.cpp)
    set_target_properties(pal_native_config PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR})
    target_compile_definitions(pal_native_config PRIVATE TOML_EXCEPTIONS=0 TOML_HEADER_ONLY=1)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_config PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_config PRIVATE PAL_NATIVE_REQUIRE_CONFIG_NOEXCEPT=1)
    endif()
    if(TARGET pal_native_resident_owner)
        target_link_libraries(pal_native_resident_owner PUBLIC pal_native_config)
    endif()
endif()
# The master key owner is also used by the independent cold checkpoint
# reader. Its implementation and disk semantics remain shared.
if(PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_RESIDENT_OWNER OR PAL_NATIVE_BUILD_BOOTSTRAP)
    find_package(nlohmann_json 3.11 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    add_library(pal_native_runtime_key STATIC persistence/runtime_key.cpp)
    set_target_properties(pal_native_runtime_key PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_runtime_key PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/persistence
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(pal_native_runtime_key PUBLIC nlohmann_json::nlohmann_json OpenSSL::Crypto)
    target_compile_definitions(pal_native_runtime_key PRIVATE JSON_NOEXCEPTION)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_runtime_key PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_runtime_key PRIVATE PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT=1)
    endif()
endif()
if(PAL_NATIVE_BUILD_LIVE OR (PAL_NATIVE_BUILD_IR AND PAL_NATIVE_MODEL_NOEXCEPT AND PAL_NATIVE_BUILD_RESIDENT_OWNER))
    add_library(pal_native_checklist_owner STATIC checklist/owner.cpp)
    set_target_properties(pal_native_checklist_owner PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_checklist_owner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/checklist
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_compile_definitions(pal_native_checklist_owner PRIVATE JSON_NOEXCEPTION)
    target_compile_options(pal_native_checklist_owner PRIVATE -fno-exceptions)
    target_link_libraries(pal_native_checklist_owner PUBLIC nlohmann_json::nlohmann_json PRIVATE OpenSSL::Crypto pal_native_libuv)
endif()
if(PAL_NATIVE_BUILD_BOOTSTRAP OR (PAL_NATIVE_MODEL_NOEXCEPT AND (PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_RESIDENT_OWNER)))
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    add_library(pal_native_checkpoint_read STATIC bootstrap/checkpoint.cpp)
    set_target_properties(pal_native_checkpoint_read PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_options(pal_native_checkpoint_read PRIVATE -fno-exceptions)
    target_compile_definitions(pal_native_checkpoint_read PRIVATE JSON_NOEXCEPTION)
    target_include_directories(pal_native_checkpoint_read PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_link_libraries(pal_native_checkpoint_read PUBLIC pal_native_runtime_key)
endif()
if(PAL_NATIVE_BUILD_BOOTSTRAP)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "Native bootstrap requires an exception-disabled GCC/Clang build")
    endif()
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    add_executable(pal-native bootstrap/main.cpp)
    target_compile_options(pal-native PRIVATE -fno-exceptions)
    target_compile_definitions(pal-native PRIVATE JSON_NOEXCEPTION)
    target_include_directories(pal-native PRIVATE ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_link_libraries(pal-native PRIVATE pal_native_config pal_native_checkpoint_read)
    if(PAL_NATIVE_BUILD_TESTS)
        enable_testing()
        add_test(NAME native_bootstrap_config_test
            COMMAND "${CMAKE_COMMAND}" "-DPAL_NATIVE_CLI=$<TARGET_FILE:pal-native>"
                    "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/native-bootstrap-fixture"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/check_config_test.cmake")
        add_executable(native_bootstrap_checkpoint_fixture
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/bootstrap_checkpoint_fixture.cpp)
        target_compile_options(native_bootstrap_checkpoint_fixture PRIVATE -fno-exceptions)
        target_compile_definitions(native_bootstrap_checkpoint_fixture PRIVATE JSON_NOEXCEPTION)
        target_include_directories(native_bootstrap_checkpoint_fixture PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_bootstrap_checkpoint_fixture PRIVATE pal_native_runtime_key)
        add_test(NAME native_bootstrap_checkpoint_test
            COMMAND "${CMAKE_COMMAND}" "-DPAL_NATIVE_CLI=$<TARGET_FILE:pal-native>"
                    "-DFIXTURE_WRITER=$<TARGET_FILE:native_bootstrap_checkpoint_fixture>"
                    "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/native-bootstrap-checkpoint"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/check_checkpoint_test.cmake")
    endif()
endif()
if(PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_RESIDENT_OWNER)
    # The complete identity owner uses a build-time Unicode table, not a Python
    # runtime converter, for the legacy display spelling of persisted values.
    find_package(nlohmann_json 3.11 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
    set(PAL_NATIVE_IDENTITY_PRINTABLE "${CMAKE_CURRENT_BINARY_DIR}/generated/identity_printable.inc")
    add_custom_command(OUTPUT "${PAL_NATIVE_IDENTITY_PRINTABLE}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/identity/generate_printable.py" "${PAL_NATIVE_IDENTITY_PRINTABLE}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/identity/generate_printable.py" "${Python3_EXECUTABLE}" VERBATIM)
    add_library(pal_native_legacy_display STATIC persistence/legacy_display.cpp "${PAL_NATIVE_IDENTITY_PRINTABLE}")
    set_target_properties(pal_native_legacy_display PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_legacy_display PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(pal_native_legacy_display PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto)
    target_compile_definitions(pal_native_legacy_display PRIVATE JSON_NOEXCEPTION)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_legacy_display PRIVATE -fno-exceptions)
    endif()
    add_library(pal_native_channel_route_owner STATIC channel/user_route.cpp)
    set_target_properties(pal_native_channel_route_owner PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_channel_route_owner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/channel
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(pal_native_channel_route_owner PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto pal_native_legacy_display pal_native_libuv)
    target_compile_definitions(pal_native_channel_route_owner PRIVATE JSON_NOEXCEPTION)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_channel_route_owner PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_channel_route_owner PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    find_package(SQLite3 3.24 REQUIRED)
    add_library(pal_native_identity_owner STATIC identity/profile_codec.cpp identity/service.cpp)
    set_target_properties(pal_native_identity_owner PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_identity_owner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/identity
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(pal_native_identity_owner PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3 pal_native_legacy_display)
    target_compile_definitions(pal_native_identity_owner PRIVATE JSON_NOEXCEPTION)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_identity_owner PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_identity_owner PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    target_link_libraries(pal_native_resident_owner PUBLIC pal_native_identity_owner)
    if(TARGET pal-native)
        target_sources(pal-native PRIVATE bootstrap/identity_inspect.cpp bootstrap/configuration_client.cpp)
        target_compile_definitions(pal-native PRIVATE PAL_NATIVE_IDENTITY_INSPECT=1)
        target_include_directories(pal-native PRIVATE ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(pal-native PRIVATE pal_native_identity_owner nlohmann_json::nlohmann_json SQLite::SQLite3)
    endif()
    find_package(nlohmann_json 3.11 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    pal_native_require(PAL_NATIVE_CCTZ_SOURCE_DIR "${PAL_NATIVE_CCTZ_PIN}" "CCTZ")
    # Exact upstream v2.4 library sources, without its tools/examples/tests.
    add_library(pal_native_cctz STATIC
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/civil_time_detail.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_fixed.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_format.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_if.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_impl.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_info.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_libc.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_lookup.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/time_zone_posix.cc
        ${PAL_NATIVE_CCTZ_SOURCE_DIR}/src/zone_info_source.cc)
    target_include_directories(pal_native_cctz PUBLIC ${PAL_NATIVE_CCTZ_SOURCE_DIR}/include)
    set_target_properties(pal_native_cctz PROPERTIES POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_cctz PRIVATE -fno-exceptions)
    endif()
    if(APPLE)
        find_library(PAL_NATIVE_CCTZ_COREFOUNDATION CoreFoundation REQUIRED)
        target_link_libraries(pal_native_cctz PUBLIC ${PAL_NATIVE_CCTZ_COREFOUNDATION})
    endif()
    add_library(pal_native_manifest STATIC persistence/resident_manifest.cpp persistence/memory_checkpoint_metadata.cpp persistence/archive_plan.cpp persistence/archive_range.cpp persistence/archive_calendar.cpp persistence/archive_reference.cpp persistence/archive_outbox.cpp)
    set_target_properties(pal_native_manifest PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_manifest PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_link_libraries(pal_native_manifest PUBLIC nlohmann_json::nlohmann_json pal_native_runtime_key pal_native_libuv PRIVATE OpenSSL::Crypto pal_native_cctz pal_native_legacy_display pthread)
    target_compile_definitions(pal_native_manifest PRIVATE JSON_NOEXCEPTION FLUX_FOUNDRY_NO_EXCEPTION_STRICT=1)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(pal_native_manifest PRIVATE -fno-exceptions)
        target_compile_definitions(pal_native_manifest PRIVATE PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT=1)
    endif()
    target_link_libraries(pal_native_resident_owner PUBLIC pal_native_manifest)
endif()

if(PAL_NATIVE_BUILD_APP)
    # The isolated differential consumer links only its own implementations.
    # Production-only translation units have separate targets and dependency pins.
    add_executable(pal-native-demo
        corpus/fixture_corpus.cpp
        demo/incarnation.cpp
        demo/launch.cpp
        demo/main.cpp
        demo/plan_driver.cpp
        demo/run.cpp
        edge/edge_session.cpp
        edge/pinned_portal_owner.cpp
        edge/portal_owner.cpp
        edge/sha256.cpp
        evidence/evidence_format.cpp
        evidence/evidence_reader.cpp
        evidence/resident_projection.cpp
        reference/reference_launch.cpp)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(pal-native-demo PRIVATE
        pal_native_demo_core
        pal_native_resident_owner
        Python3::Python
        OpenSSL::Crypto
        pal_native_libuv
        ${CMAKE_DL_LIBS}
        pthread)
    if(TARGET pal_native_archive_redaction)
        target_link_libraries(pal-native-demo PRIVATE pal_native_archive_redaction)
    endif()
    target_include_directories(pal-native-demo PRIVATE
        ${PAL_NATIVE_FF_INCLUDE_DIR}
        ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
        ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/edge
        ${CMAKE_CURRENT_SOURCE_DIR}/kernel)
    target_compile_definitions(pal-native-demo PRIVATE
        PAL_NATIVE_PINNED_PORTAL
        PAL_NATIVE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/native_support"
        PAL_NATIVE_PYTHON_EXECUTABLE="${Python3_EXECUTABLE}")
endif()

if(PAL_NATIVE_BUILD_LIVE OR PAL_NATIVE_BUILD_TESTS OR PAL_NATIVE_BUILD_CHANNEL_LANGUAGE_EDGE)
    set(PAL_MEMORY_CATALOGUE_SCHEMA_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../python/pal/memory/catalogue_schema.sql")
    set(PAL_MEMORY_CATALOGUE_BACKFILL_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../python/pal/memory/catalogue_binding_backfill.sql")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PAL_MEMORY_CATALOGUE_SCHEMA_SOURCE}" "${PAL_MEMORY_CATALOGUE_BACKFILL_SOURCE}")
    file(READ "${PAL_MEMORY_CATALOGUE_SCHEMA_SOURCE}" PAL_MEMORY_CATALOGUE_SCHEMA)
    file(READ "${PAL_MEMORY_CATALOGUE_BACKFILL_SOURCE}" PAL_MEMORY_CATALOGUE_BACKFILL)
    configure_file(history/catalogue_schema.hpp.in generated/catalogue_schema.hpp @ONLY)
endif()

if(PAL_NATIVE_BUILD_LIVE)
    find_package(nlohmann_json 3.11 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_package(SQLite3 3.24 REQUIRED)
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    Python3_add_library(_pal_native_resident MODULE WITH_SOABI
        live/python_module.cpp live/live_session.cpp live/effect_values.cpp kernel/stagnation.cpp)
    target_include_directories(_pal_native_resident PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/config ${CMAKE_CURRENT_SOURCE_DIR}/artifact
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/live
        ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${PAL_NATIVE_FF_INCLUDE_DIR}
        ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${CMAKE_CURRENT_SOURCE_DIR}/control ${CMAKE_CURRENT_SOURCE_DIR}/channel)
    target_link_libraries(_pal_native_resident PRIVATE pal_native_legacy_display pal_native_channel_route_owner pal_native_checklist_owner pal_native_resident_owner pal_native_libuv pthread OpenSSL::Crypto SQLite::SQLite3 nlohmann_json::nlohmann_json ${CMAKE_DL_LIBS})
    if(TARGET pal_native_archive_redaction)
        target_link_libraries(_pal_native_resident PRIVATE pal_native_archive_redaction)
    endif()
endif()

if(PAL_NATIVE_BUILD_TESTS)
    enable_testing()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    if(PAL_NATIVE_JACQUARD_INCLUDE_DIR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_executable(native_round_resource_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/round_resource_driver.cpp)
        target_include_directories(native_round_resource_driver PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_compile_options(native_round_resource_driver PRIVATE -fno-exceptions)
        add_test(NAME native_round_resource_test COMMAND native_round_resource_driver)
        add_executable(native_human_control_owner_noexcept_test
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/human_control_owner_noexcept_test.cpp)
        target_include_directories(native_human_control_owner_noexcept_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/control ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_compile_options(native_human_control_owner_noexcept_test PRIVATE -fno-exceptions)
        add_test(NAME native_human_control_owner_noexcept_test COMMAND native_human_control_owner_noexcept_test)
    endif()

    add_executable(native_turn_guard_driver kernel/stagnation.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/turn_guard_driver.cpp)
    target_include_directories(native_turn_guard_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kernel)
    target_link_libraries(native_turn_guard_driver PRIVATE OpenSSL::Crypto)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_turn_guard_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_turn_guard_driver PRIVATE PAL_NATIVE_REQUIRE_STAGNATION_NOEXCEPT=1)
    endif()
    add_test(NAME native_turn_guard_test COMMAND native_turn_guard_driver)

    add_executable(native_execution_dispatch_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/execution_dispatch_driver.cpp)
    target_include_directories(native_execution_dispatch_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution)
    target_link_libraries(native_execution_dispatch_driver PRIVATE pthread)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_execution_dispatch_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_execution_dispatch_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_execution_dispatch_test COMMAND native_execution_dispatch_driver)

    add_executable(native_execution_catalog_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/execution_catalog_driver.cpp)
    target_include_directories(native_execution_catalog_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_execution_catalog_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_execution_catalog_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_execution_catalog_test COMMAND native_execution_catalog_driver)
    add_executable(native_frozen_surface_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/frozen_surface_driver.cpp)
    target_include_directories(native_frozen_surface_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_frozen_surface_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_frozen_surface_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_frozen_surface_test COMMAND native_frozen_surface_driver)
    add_executable(native_prompt_layout_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/prompt_layout_driver.cpp)
    target_include_directories(native_prompt_layout_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/prompt)
    target_link_libraries(native_prompt_layout_driver PRIVATE pal_native_libuv)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_prompt_layout_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_prompt_layout_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_prompt_layout_test COMMAND native_prompt_layout_driver)
    add_executable(native_identity_projection_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/identity_projection_driver.cpp)
    target_include_directories(native_identity_projection_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/identity)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_identity_projection_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_identity_projection_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    if(PAL_NATIVE_LIMITED_CPP_DIR)
        limited_cpp_enable(native_identity_projection_driver ROOTS ${pal_checked_roots})
    endif()
    add_test(NAME native_identity_projection_test COMMAND native_identity_projection_driver)
    if(TARGET pal_native_config)
        add_executable(native_runtime_config_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/runtime_config_driver.cpp)
        target_link_libraries(native_runtime_config_driver PRIVATE pal_native_config)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_runtime_config_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_runtime_config_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_runtime_config_test COMMAND native_runtime_config_driver)
    endif()
    if(TARGET pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_memory_metadata_owner_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_metadata_owner_driver.cpp)
            target_compile_options(native_memory_metadata_owner_driver PRIVATE -fno-exceptions)
            target_link_libraries(native_memory_metadata_owner_driver PRIVATE pal_native_manifest pthread)
            add_test(NAME native_memory_metadata_owner_test COMMAND native_memory_metadata_owner_driver)
        endif()
        add_executable(native_resident_manifest_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/resident_manifest_driver.cpp)
        target_link_libraries(native_resident_manifest_driver PRIVATE pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_resident_manifest_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_resident_manifest_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_resident_manifest_test COMMAND native_resident_manifest_driver)
        add_executable(native_archive_range_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/archive_range_driver.cpp)
        target_link_libraries(native_archive_range_driver PRIVATE pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_archive_range_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_archive_range_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_archive_range_test COMMAND native_archive_range_driver)
        add_executable(native_runtime_key_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/runtime_key_driver.cpp)
        target_include_directories(native_runtime_key_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/persistence)
        target_link_libraries(native_runtime_key_driver PRIVATE pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_runtime_key_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_runtime_key_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_runtime_key_test COMMAND native_runtime_key_driver)
        add_executable(native_archive_calendar_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/archive_calendar_driver.cpp)
        target_link_libraries(native_archive_calendar_driver PRIVATE pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_archive_calendar_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_archive_calendar_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_archive_calendar_test COMMAND native_archive_calendar_driver)
        add_executable(native_archive_outbox_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/archive_outbox_driver.cpp)
        target_link_libraries(native_archive_outbox_driver PRIVATE pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_archive_outbox_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_archive_outbox_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_archive_outbox_test COMMAND native_archive_outbox_driver)
        add_executable(native_reply_stream_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/reply_stream_driver.cpp)
        target_include_directories(native_reply_stream_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_reply_stream_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_reply_stream_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_reply_stream_test COMMAND native_reply_stream_driver)
    endif()
    if(PAL_NATIVE_JACQUARD_INCLUDE_DIR AND PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_LEASE_INCLUDE_DIR AND PAL_NATIVE_LIBUV_LIBRARY)
        find_package(SQLite3 3.24 REQUIRED)
        add_executable(native_review_store_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/review_store_driver.cpp)
        target_include_directories(native_review_store_driver PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_review_store_driver PRIVATE SQLite::SQLite3 pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_review_store_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_review_store_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_review_store_test COMMAND native_review_store_driver)
        if(TARGET pal_native_legacy_display AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_plugin_data_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_data_driver.cpp)
            target_include_directories(native_plugin_data_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_plugin_data_driver PRIVATE pal_native_legacy_display SQLite::SQLite3 pal_native_libuv pthread)
            target_compile_options(native_plugin_data_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_plugin_data_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            add_test(NAME native_plugin_data_test COMMAND native_plugin_data_driver)
            add_executable(native_plugin_service_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_service_driver.cpp)
            target_include_directories(native_plugin_service_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(native_plugin_service_driver PRIVATE pal_native_libuv)
            target_include_directories(native_plugin_service_driver PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap)
            target_compile_options(native_plugin_service_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_service_test COMMAND native_plugin_service_driver)
            add_executable(native_plugin_switch_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_switch_driver.cpp)
            target_include_directories(native_plugin_switch_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(native_plugin_switch_driver PRIVATE nlohmann_json::nlohmann_json)
            target_compile_options(native_plugin_switch_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_plugin_switch_driver PRIVATE JSON_NOEXCEPTION)
            add_test(NAME native_plugin_switch_test COMMAND native_plugin_switch_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../python/pal/execution/native_direct.json)
            add_executable(native_plugin_registration_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_registration_driver.cpp)
            target_include_directories(native_plugin_registration_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_registration_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_registration_test COMMAND native_plugin_registration_driver)
            add_executable(native_plugin_membership_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_membership_driver.cpp)
            target_include_directories(native_plugin_membership_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_membership_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_membership_test COMMAND native_plugin_membership_driver)
            add_executable(native_plugin_cleanup_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_cleanup_driver.cpp)
            target_include_directories(native_plugin_cleanup_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_cleanup_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_cleanup_test COMMAND native_plugin_cleanup_driver)
            add_executable(native_plugin_attach_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_attach_driver.cpp)
            target_include_directories(native_plugin_attach_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_attach_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_attach_test COMMAND native_plugin_attach_driver)
            add_executable(native_plugin_batch_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_batch_driver.cpp)
            target_include_directories(native_plugin_batch_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_batch_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_batch_test COMMAND native_plugin_batch_driver)
            add_executable(native_plugin_management_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_management_driver.cpp)
            target_include_directories(native_plugin_management_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_management_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_management_test COMMAND native_plugin_management_driver)
            add_executable(native_plugin_retirement_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_retirement_driver.cpp)
            target_include_directories(native_plugin_retirement_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_retirement_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_retirement_test COMMAND native_plugin_retirement_driver)
            add_executable(native_plugin_scope_cleanup_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_scope_cleanup_driver.cpp)
            target_include_directories(native_plugin_scope_cleanup_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_scope_cleanup_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_scope_cleanup_test COMMAND native_plugin_scope_cleanup_driver)
            add_executable(native_plugin_publication_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_publication_driver.cpp)
            target_include_directories(native_plugin_publication_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_publication_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_publication_test COMMAND native_plugin_publication_driver)
            add_executable(native_plugin_scope_rollback_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/plugin_scope_rollback_driver.cpp)
            target_include_directories(native_plugin_scope_rollback_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_plugin_scope_rollback_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_plugin_scope_rollback_test COMMAND native_plugin_scope_rollback_driver)
            add_executable(native_channel_data_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/channel_data_driver.cpp)
            target_include_directories(native_channel_data_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/channel ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_channel_data_driver PRIVATE pal_native_legacy_display nlohmann_json::nlohmann_json SQLite::SQLite3 pal_native_libuv pthread)
            target_compile_options(native_channel_data_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_channel_data_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
            add_test(NAME native_channel_data_test COMMAND native_channel_data_driver)
            add_executable(native_human_control_protocol_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/human_control_protocol_driver.cpp)
            target_include_directories(native_human_control_protocol_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/control ${CMAKE_CURRENT_SOURCE_DIR}/include)
            target_link_libraries(native_human_control_protocol_driver PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto)
            target_compile_options(native_human_control_protocol_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_human_control_protocol_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
            add_test(NAME native_human_control_protocol_test COMMAND native_human_control_protocol_driver)
        endif()
    endif()
    if(PAL_NATIVE_BUILD_LIVE)
        add_executable(native_identity_repository_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/identity_repository_driver.cpp)
        target_include_directories(native_identity_repository_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/identity
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_identity_repository_driver PRIVATE pal_native_identity_owner SQLite::SQLite3 nlohmann_json::nlohmann_json
            pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_identity_repository_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_identity_repository_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        endif()
        add_test(NAME native_identity_repository_test COMMAND native_identity_repository_driver)
    endif()
    add_executable(native_effect_values_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/effect_values_driver.cpp)
    # The independent corpus validates the inline protocol. A full build
    # always repeats the same cases with the concrete live handles as well.
    if(PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_JACQUARD_INCLUDE_DIR AND PAL_NATIVE_LEASE_INCLUDE_DIR)
        target_sources(native_effect_values_driver PRIVATE live/effect_values.cpp)
        target_compile_definitions(native_effect_values_driver PRIVATE PAL_TEST_RESIDENT_PINS=1)
    endif()
    target_include_directories(native_effect_values_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/live)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_effect_values_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_effect_values_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_effect_values_test COMMAND native_effect_values_driver)




    add_executable(native_execution_rank_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/execution_rank_driver.cpp)
    target_include_directories(native_execution_rank_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_execution_rank_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_execution_rank_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_execution_rank_test COMMAND native_execution_rank_driver)
    add_executable(native_execution_result_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/execution_result_driver.cpp)
    target_include_directories(native_execution_result_driver PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_execution_result_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_execution_result_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_execution_result_test COMMAND native_execution_result_driver)
    add_executable(native_execution_output_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/execution_output_driver.cpp)
    target_include_directories(native_execution_output_driver PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(native_execution_output_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_execution_output_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
    endif()
    add_test(NAME native_execution_output_test COMMAND native_execution_output_driver)


    if(PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_JACQUARD_INCLUDE_DIR)
        find_package(nlohmann_json 3.11 REQUIRED)
        pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
        find_package(OpenSSL REQUIRED COMPONENTS Crypto)
        add_executable(native_execution_gate_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/execution_gate_driver.cpp)
        target_include_directories(native_execution_gate_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_execution_gate_driver PRIVATE pal_native_libuv pthread OpenSSL::Crypto)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_execution_gate_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_execution_gate_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_execution_gate_test COMMAND native_execution_gate_driver)

        add_executable(native_logical_state_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/logical_state_driver.cpp)
        target_include_directories(native_logical_state_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_logical_state_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_logical_state_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_logical_state_test COMMAND native_logical_state_driver)

        add_executable(native_file_registry_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/file_registry_driver.cpp)
        target_include_directories(native_file_registry_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_file_registry_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_file_registry_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_file_registry_test COMMAND native_file_registry_driver)

        add_executable(native_file_commit_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/file_commit_driver.cpp)
        target_include_directories(native_file_commit_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_file_commit_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_file_commit_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_file_commit_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_file_commit_test COMMAND native_file_commit_driver)
        add_executable(native_file_io_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/file_io_driver.cpp)
        target_include_directories(native_file_io_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_file_io_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_file_io_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_file_io_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_file_io_test COMMAND native_file_io_driver)
        add_executable(native_file_read_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/file_read_driver.cpp)
        target_include_directories(native_file_read_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_file_read_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_file_read_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_file_read_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_file_read_test COMMAND native_file_read_driver)
        foreach(target IN ITEMS read_window_driver read_window_benchmark)
            add_executable(native_${target} ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/${target}.cpp)
            target_include_directories(native_${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
            if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
                target_compile_options(native_${target} PRIVATE -fno-exceptions)
            endif()
        endforeach()
        target_link_libraries(native_read_window_benchmark PRIVATE pal_native_libuv pthread)
        add_test(NAME native_read_window_test COMMAND native_read_window_driver)
        add_test(NAME native_read_window_ff_test COMMAND native_read_window_benchmark --smoke)
        add_executable(native_local_process_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/local_process_driver.cpp)
        target_include_directories(native_local_process_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_local_process_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_local_process_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_local_process_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_local_process_test COMMAND native_local_process_driver)
        add_executable(native_file_mutation_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/file_mutation_driver.cpp)
        target_include_directories(native_file_mutation_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_file_mutation_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_file_mutation_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_file_mutation_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_file_mutation_test COMMAND native_file_mutation_driver)

        add_executable(native_file_text_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/file_text_driver.cpp)
        target_include_directories(native_file_text_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_file_text_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_file_text_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_file_text_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_file_text_test COMMAND native_file_text_driver)

        add_executable(native_snapshot_ledger_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/snapshot_ledger_driver.cpp)
        target_include_directories(native_snapshot_ledger_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_snapshot_ledger_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_snapshot_ledger_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_snapshot_ledger_test COMMAND native_snapshot_ledger_driver)

        add_executable(native_resident_journal_driver
            persistence/memory_checkpoint_metadata.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/resident_journal_driver.cpp)
        target_include_directories(native_resident_journal_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/persistence
            ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_resident_journal_driver PRIVATE pal_native_libuv pthread OpenSSL::Crypto nlohmann_json::nlohmann_json pal_native_manifest)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_resident_journal_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_resident_journal_driver PRIVATE JSON_NOEXCEPTION)
        endif()
        add_test(NAME native_resident_journal_test COMMAND native_resident_journal_driver)

        add_executable(native_snapshot_transaction_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/snapshot_transaction_driver.cpp)
        target_include_directories(native_snapshot_transaction_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/persistence
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_snapshot_transaction_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_snapshot_transaction_driver PRIVATE -fno-exceptions)
        endif()
        add_test(NAME native_snapshot_transaction_test COMMAND native_snapshot_transaction_driver)


        add_executable(native_fernet_envelope_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/fernet_envelope_driver.cpp)
        target_include_directories(native_fernet_envelope_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/security)
        target_link_libraries(native_fernet_envelope_driver PRIVATE OpenSSL::Crypto)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_fernet_envelope_driver PRIVATE -fno-exceptions)
        endif()
        add_test(NAME native_fernet_envelope_test COMMAND native_fernet_envelope_driver)


        foreach(snapshot_target IN ITEMS native_snapshot_file_io_driver native_snapshot_capture_driver)
            string(REPLACE "native_" "" snapshot_source "${snapshot_target}")
            add_executable(${snapshot_target}
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/${snapshot_source}.cpp)
            target_include_directories(${snapshot_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(${snapshot_target} PRIVATE pal_native_libuv pthread OpenSSL::Crypto)
            if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
                target_compile_options(${snapshot_target} PRIVATE -fno-exceptions)
                target_compile_definitions(${snapshot_target} PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            endif()
            if(snapshot_target STREQUAL "native_snapshot_capture_driver" AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
                target_link_options(${snapshot_target} PRIVATE "LINKER:--wrap=posix_memalign")
                target_compile_definitions(${snapshot_target} PRIVATE PAL_TEST_CONTROLLER_ALLOCATION=1)
            endif()
            add_test(NAME ${snapshot_target}_test COMMAND ${snapshot_target})
        endforeach()
    endif()
    if(PAL_NATIVE_JACQUARD_INCLUDE_DIR)
        add_executable(native_history_cut_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/history_cut_driver.cpp)
        target_include_directories(native_history_cut_driver PRIVATE
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/history)
        target_link_libraries(native_history_cut_driver PRIVATE pthread pal_native_libuv)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_history_cut_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_history_cut_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_history_cut_test COMMAND native_history_cut_driver)
        add_executable(native_channel_hub_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/channel_hub_driver.cpp)
        target_include_directories(native_channel_hub_driver PRIVATE
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/channel ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_channel_hub_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_channel_hub_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_channel_hub_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_channel_hub_test COMMAND native_channel_hub_driver)
        add_executable(native_channel_buffer_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/channel_buffer_driver.cpp)
        target_include_directories(native_channel_buffer_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/channel ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_channel_buffer_driver PRIVATE pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_channel_buffer_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_channel_buffer_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_channel_buffer_test COMMAND native_channel_buffer_driver)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_configuration_directory_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/configuration_directory_driver.cpp)
            target_include_directories(native_configuration_directory_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_configuration_directory_driver PRIVATE pal_native_libuv pthread)
            target_compile_options(native_configuration_directory_driver PRIVATE -UNDEBUG -fno-exceptions)
            add_test(NAME native_configuration_directory_test COMMAND native_configuration_directory_driver)
        endif()
        add_executable(native_module_roster_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/module_roster_driver.cpp)
        target_include_directories(native_module_roster_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${CMAKE_CURRENT_SOURCE_DIR}/history ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_module_roster_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_module_roster_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_module_roster_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_module_roster_test COMMAND native_module_roster_driver)
        add_executable(native_port_roster_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/port_roster_driver.cpp)
        target_include_directories(native_port_roster_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_port_roster_driver PRIVATE pal_native_libuv pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_port_roster_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_port_roster_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_port_roster_test COMMAND native_port_roster_driver)
        add_executable(native_module_publication_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/module_publication_driver.cpp)
        target_include_directories(native_module_publication_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_module_publication_driver PRIVATE pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_module_publication_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_module_publication_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_module_publication_test COMMAND native_module_publication_driver)
        add_executable(native_module_lifecycle_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/module_lifecycle_driver.cpp)
        target_include_directories(native_module_lifecycle_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_module_lifecycle_driver PRIVATE pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_module_lifecycle_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_module_lifecycle_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_module_lifecycle_test COMMAND native_module_lifecycle_driver)
    endif()
    if(TARGET pal_native_channel_route_owner)
        add_executable(native_channel_route_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/channel_route_driver.cpp)
        target_link_libraries(native_channel_route_driver PRIVATE pal_native_channel_route_owner OpenSSL::Crypto nlohmann_json::nlohmann_json pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_channel_route_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_channel_route_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        endif()
        add_test(NAME native_channel_route_test COMMAND native_channel_route_driver)
    endif()
    if(PAL_NATIVE_BUILD_LIVE)
        add_test(NAME native_live_owner_bridge
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_live_bridge.py tests/test_native_module_roster.py tests/test_native_port_roster.py tests/test_native_module_publication.py tests/test_module_publication_cleanup.py tests/test_native_module_lifecycle.py tests/test_native_l3_directory.py)
        set_tests_properties(native_live_owner_bridge PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
        add_test(NAME native_live_timers
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_timers.py)
        set_tests_properties(native_live_timers PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
        add_test(NAME native_live_owner_work
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_owner_work.py)
        set_tests_properties(native_live_owner_work PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
        add_test(NAME native_live_compaction_policy
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_compaction_policy.py tests/test_native_compact_checkpoint.py)
        set_tests_properties(native_live_compaction_policy PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
        add_test(NAME native_live_review_store
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_review_store.py tests/test_native_review_state.py tests/test_memory_review.py)
        set_tests_properties(native_live_review_store PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
        add_test(NAME native_live_control
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_control_admission.py tests/test_native_control_transactions.py tests/test_native_control_lexer.py tests/test_native_control_routes.py tests/test_native_pending_control.py tests/test_native_event_owner.py tests/test_native_channel_hub.py tests/test_native_channel_buffer.py tests/test_native_channel_route.py)
        set_tests_properties(native_live_control PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
        add_test(NAME native_live_core_host
            COMMAND ${CMAKE_COMMAND} -E env
                PAL_NATIVE_LIVE_DIR=$<TARGET_FILE_DIR:_pal_native_resident>
                ${Python3_EXECUTABLE} -m pytest -q tests/test_native_core_host.py tests/test_native_runtime_app.py tests/test_native_operator_dogfood.py)
        set_tests_properties(native_live_core_host PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
    endif()
    set(PAL_NATIVE_DEVELOPER_TEST_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer)
    foreach(test IN ITEMS demo_input evidence_compare observable_compare report run_plan supervisor memory_metrics stale_receipts)
        add_executable(native_${test}_test ${PAL_NATIVE_DEVELOPER_TEST_DIR}/${test}_test.cpp)
        target_include_directories(native_${test}_test PRIVATE ${PAL_NATIVE_DEVELOPER_TEST_DIR})
        target_link_libraries(native_${test}_test PRIVATE pal_native_demo_core)
        add_test(NAME native_${test}_test COMMAND native_${test}_test)
    endforeach()
endif()

# Independent, provider-blind transport target. Explicit shared library
# overrides allow isolated builds without installing system development files.
if(PAL_NATIVE_BUILD_HTTP)
    pal_native_require(PAL_NATIVE_FF_INCLUDE_DIR "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    if(PAL_NATIVE_CURL_INCLUDE_DIR AND PAL_NATIVE_CURL_LIBRARY)
        add_library(pal_native_curl UNKNOWN IMPORTED)
        set_target_properties(pal_native_curl PROPERTIES
            IMPORTED_LOCATION "${PAL_NATIVE_CURL_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${PAL_NATIVE_CURL_INCLUDE_DIR}")
    else()
        find_package(CURL 8.14 REQUIRED)
        add_library(pal_native_curl ALIAS CURL::libcurl)
    endif()
    add_library(pal_native_http STATIC transport/http.cpp transport/http_bridge.cpp
        transport/websocket.cpp transport/websocket_bridge.cpp)
    set_target_properties(pal_native_http PROPERTIES POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_native_http PRIVATE -fno-gnu-unique)
    endif()
    target_include_directories(pal_native_http PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/transport)
    target_link_libraries(pal_native_http PUBLIC pal_native_curl pal_native_libuv)
endif()

if(PAL_NATIVE_BUILD_HTTP AND PAL_NATIVE_BUILD_TESTS)
    # The loop-bound test receivers borrow the observer through Lease.
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    pal_native_require(PAL_NATIVE_FF_INCLUDE_DIR "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_executable(native_http_noexcept_driver transport/http.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/http_port_driver.cpp)
        add_executable(native_http_pool_noexcept_driver transport/http.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/http_pool_noexcept_driver.cpp)
        foreach(target IN ITEMS native_http_noexcept_driver native_http_pool_noexcept_driver)
            target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/transport ${PAL_NATIVE_FF_INCLUDE_DIR}
                ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(${target} PRIVATE pal_native_curl pal_native_libuv pthread)
            target_compile_options(${target} PRIVATE -fno-exceptions)
            target_compile_definitions(${target} PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endforeach()
        add_test(NAME native_http_pool_noexcept_test COMMAND native_http_pool_noexcept_driver)
    endif()
    if(PAL_NATIVE_LEASE_INCLUDE_DIR)
        add_executable(native_ollama_client_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/ollama_client_driver.cpp)
        target_include_directories(native_ollama_client_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_ollama_client_driver PRIVATE pal_native_http pthread)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_ollama_client_driver PRIVATE -fno-exceptions)
        endif()
    endif()
    add_executable(native_http_port_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/http_port_driver.cpp)
    target_include_directories(native_http_port_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_http_port_driver PRIVATE pal_native_http pthread)
    add_executable(native_ws_port_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/websocket_port_driver.cpp)
    target_include_directories(native_ws_port_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_ws_port_driver PRIVATE pal_native_http pthread)
    add_executable(native_ws_phase_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/websocket_phase_driver.cpp)
    target_include_directories(native_ws_phase_driver PRIVATE
        ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/transport)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        foreach(target IN ITEMS native_http_port_driver native_ws_port_driver native_ws_phase_driver)
            target_compile_options(${target} PRIVATE -fno-exceptions)
            target_compile_definitions(${target} PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endforeach()
    endif()
    add_test(NAME native_ws_phase_test COMMAND native_ws_phase_driver)
endif()

if(PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_FF_INCLUDE_DIR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_executable(native_blocking_replies_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/blocking_replies_driver.cpp)
    target_include_directories(native_blocking_replies_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/detail ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_compile_options(native_blocking_replies_driver PRIVATE -fno-exceptions)
    target_link_libraries(native_blocking_replies_driver PRIVATE pal_native_libuv pthread)
    add_test(NAME native_blocking_replies_test COMMAND native_blocking_replies_driver)
    set_tests_properties(native_blocking_replies_test PROPERTIES TIMEOUT 30)
endif()

if(PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_LEASE_INCLUDE_DIR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_executable(native_published_slots_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/published_slots_driver.cpp)
    target_include_directories(native_published_slots_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/detail ${PAL_NATIVE_LEASE_INCLUDE_DIR})
    target_compile_options(native_published_slots_driver PRIVATE -fno-exceptions -UNDEBUG)
    target_link_libraries(native_published_slots_driver PRIVATE pthread)
    add_test(NAME native_published_slots_test COMMAND native_published_slots_driver)
    set_tests_properties(native_published_slots_test PROPERTIES TIMEOUT 30)
endif()

if(PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_JACQUARD_INCLUDE_DIR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_executable(native_tool_completion_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/tool_completion_driver.cpp)
    target_include_directories(native_tool_completion_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/detail ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    target_compile_options(native_tool_completion_driver PRIVATE -fno-exceptions -UNDEBUG)
    target_link_libraries(native_tool_completion_driver PRIVATE pal_native_libuv pthread)
    add_test(NAME native_tool_completion_test COMMAND native_tool_completion_driver)
    set_tests_properties(native_tool_completion_test PROPERTIES TIMEOUT 30)
endif()

if(PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_JACQUARD_INCLUDE_DIR AND PAL_NATIVE_LIBUV_LIBRARY
        AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    add_executable(native_resident_noexcept_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/resident_noexcept_driver.cpp)
    target_include_directories(native_resident_noexcept_driver PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/kernel
        ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
    target_compile_options(native_resident_noexcept_driver PRIVATE -fno-exceptions)
    target_link_libraries(native_resident_noexcept_driver PRIVATE pal_native_resident_owner)
    add_test(NAME native_resident_noexcept_test COMMAND native_resident_noexcept_driver)

    # The independent test scripts compile these three sources outside CMake.
    # Give each its own checked command, with no inherited test-driver grants.
    if(PAL_NATIVE_LIMITED_CPP_ALL)
        set(standalone_sources "${CMAKE_CURRENT_SOURCE_DIR}/../tests")
        foreach(role IN ITEMS developer verifier)
            set(driver native_kernel_${role}_fixture)
            add_executable(${driver}
                "${standalone_sources}/resident_kernel/${role}/resident_${role}_test.cpp")
            target_include_directories(${driver} PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR}
                ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(${driver} PRIVATE pal_native_resident_owner)
            target_compile_options(${driver} PRIVATE -fno-exceptions)
            add_test(NAME ${driver} COMMAND ${driver})
        endforeach()
        add_executable(native_ollama_codec_fixture
            "${standalone_sources}/isolated_demo/developer/ollama_codec_driver.cpp")
        target_include_directories(native_ollama_codec_fixture PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_options(native_ollama_codec_fixture PRIVATE -fno-exceptions)
        add_custom_target(pal-native-standalone-fixtures DEPENDS
            native_kernel_developer_fixture native_kernel_verifier_fixture native_ollama_codec_fixture)
    endif()
endif()

if(PAL_NATIVE_BUILD_HTTP AND PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_JACQUARD_INCLUDE_DIR)
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    add_executable(native_http_resident_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/http_resident_driver.cpp)
    target_include_directories(native_http_resident_driver PRIVATE
        ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/kernel)
    target_compile_options(native_http_resident_driver PRIVATE -fno-exceptions)
    target_link_libraries(native_http_resident_driver PRIVATE pal_native_resident_owner pal_native_http pthread)
endif()

if(PAL_NATIVE_BUILD_HTTP AND PAL_NATIVE_BUILD_TESTS AND PAL_NATIVE_JACQUARD_INCLUDE_DIR)
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    add_executable(native_http_bridge_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/http_bridge_driver.cpp)
    target_include_directories(native_http_bridge_driver PRIVATE
        ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${CMAKE_CURRENT_SOURCE_DIR}/transport)
    target_compile_options(native_http_bridge_driver PRIVATE -fno-exceptions)
    target_link_libraries(native_http_bridge_driver PRIVATE pal_native_resident_owner pal_native_http pthread)
    add_executable(native_ws_bridge_driver
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/websocket_bridge_driver.cpp)
    target_include_directories(native_ws_bridge_driver PRIVATE
        ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${CMAKE_CURRENT_SOURCE_DIR}/transport)
    target_compile_options(native_ws_bridge_driver PRIVATE -fno-exceptions)
    target_link_libraries(native_ws_bridge_driver PRIVATE pal_native_resident_owner pal_native_http pthread)
endif()

if(PAL_NATIVE_BUILD_HTTP AND PAL_NATIVE_BUILD_LIVE)
    find_package(nlohmann_json 3.11 REQUIRED)
    target_include_directories(_pal_native_resident PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/transport)
    target_compile_definitions(_pal_native_resident PRIVATE PAL_NATIVE_HTTP)
    target_link_libraries(_pal_native_resident PRIVATE pal_native_http nlohmann_json::nlohmann_json)
endif()

if(PAL_NATIVE_BUILD_IR)
    pal_native_require(PAL_NATIVE_LEASE_INCLUDE_DIR "${PAL_NATIVE_LEASE_PIN}" "Lease")
    find_package(nlohmann_json 3.11 REQUIRED)
    set(PAL_NATIVE_IR_SOURCES ir/prompt_ir.cpp ir/json_scanner.cpp)
    pal_native_add_ir()
    if(TARGET pal_native_manifest AND PAL_NATIVE_MODEL_NOEXCEPT)
        set(PAL_REPOSITORY_GUIDANCE_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/prompt/repository_guidance.txt")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PAL_REPOSITORY_GUIDANCE_SOURCE}")
        file(READ "${PAL_REPOSITORY_GUIDANCE_SOURCE}" PAL_REPOSITORY_WORK_GUIDANCE)
        string(STRIP "${PAL_REPOSITORY_WORK_GUIDANCE}" PAL_REPOSITORY_WORK_GUIDANCE)
        configure_file(prompt/repository_guidance.hpp.in generated/repository_guidance.hpp @ONLY)
        set(PAL_EXECUTION_GUIDANCE_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/execution/prompt_guidance.txt")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PAL_EXECUTION_GUIDANCE_SOURCE}")
        file(READ "${PAL_EXECUTION_GUIDANCE_SOURCE}" PAL_EXECUTION_GUIDANCE)
        string(STRIP "${PAL_EXECUTION_GUIDANCE}" PAL_EXECUTION_GUIDANCE)
        configure_file(execution/prompt_guidance.hpp.in generated/prompt_guidance.hpp @ONLY)
        set(PAL_CORE_POLICY_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/prompt/core_instruction_policy.json")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PAL_CORE_POLICY_SOURCE}")
        file(READ "${PAL_CORE_POLICY_SOURCE}" PAL_CORE_POLICY_JSON)
        set(PAL_CORE_POLICY_ROWS "")
        set(PAL_CORE_POLICY_COUNT 0)
        foreach(section system_map source_of_truth prompt_context_policy priority core_policies)
            string(JSON title GET "${PAL_CORE_POLICY_JSON}" "${section}" title)
            string(JSON body GET "${PAL_CORE_POLICY_JSON}" "${section}" content)
            string(JSON priority GET "${PAL_CORE_POLICY_JSON}" "${section}" priority)
            string(APPEND PAL_CORE_POLICY_ROWS "    {\"${section}\", R\"pal_policy(${title})pal_policy\", R\"pal_policy(${body})pal_policy\", ${priority}},\n")
            math(EXPR PAL_CORE_POLICY_COUNT "${PAL_CORE_POLICY_COUNT} + 1")
        endforeach()
        string(JSON actual_policy_count LENGTH "${PAL_CORE_POLICY_JSON}")
        if(NOT actual_policy_count EQUAL PAL_CORE_POLICY_COUNT)
            message(FATAL_ERROR "Core system instruction catalogue differs from its compiled fixed sections")
        endif()
        configure_file(prompt/core_instruction_policy.hpp.in generated/core_instruction_policy.hpp @ONLY)
        add_library(pal_native_prompt_owner STATIC prompt/epoch.cpp prompt/core_guidance.cpp)
        set_target_properties(pal_native_prompt_owner PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_include_directories(pal_native_prompt_owner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/prompt
            ${CMAKE_CURRENT_SOURCE_DIR}/history ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
            PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_link_libraries(pal_native_prompt_owner PUBLIC pal_native_ir
            PRIVATE pal_native_model_compile_mode OpenSSL::Crypto)
        find_package(SQLite3 3.24 REQUIRED)
        add_library(pal_native_cold_restore STATIC persistence/background_inbox.cpp plugins/background_projection.cpp bootstrap/cold_restore.cpp bootstrap/memory_checkpoint.cpp persistence/snapshot_cleanup_journal.cpp)
        set_target_properties(pal_native_cold_restore PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_include_directories(pal_native_cold_restore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap ${CMAKE_CURRENT_SOURCE_DIR}/history ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
            PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/execution)
        target_link_libraries(pal_native_cold_restore PUBLIC pal_native_ir pal_native_manifest pal_native_checkpoint_read
            PRIVATE pal_native_archive_redaction pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3 ${CMAKE_DL_LIBS} pal_native_libuv pthread)
        if(PAL_NATIVE_BUILD_TESTS)
            add_executable(native_memory_checkpoint_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_checkpoint_driver.cpp)
            target_link_libraries(native_memory_checkpoint_driver PRIVATE pal_native_cold_restore pal_native_prompt_owner pal_native_checklist_owner pal_native_model_compile_mode OpenSSL::Crypto)
            add_test(NAME native_memory_checkpoint_owner_test COMMAND native_memory_checkpoint_driver)
            add_test(NAME native_memory_checkpoint_multi_module_test COMMAND native_memory_checkpoint_driver --multi-module)
            add_test(NAME native_memory_checkpoint_reset_test COMMAND native_memory_checkpoint_driver --reset)
            add_test(NAME native_memory_checkpoint_reset_stale_test COMMAND native_memory_checkpoint_driver --reset-stale)
            add_test(NAME native_memory_checkpoint_active_tail_compact_test COMMAND native_memory_checkpoint_driver --active-tail-compact)
            add_test(NAME native_memory_checkpoint_round_fifo_test COMMAND native_memory_checkpoint_driver --round-fifo)
            add_test(NAME native_memory_checkpoint_round_fifo_failure_test COMMAND native_memory_checkpoint_driver --round-fifo-failure)
            add_test(NAME native_checklist_owner_test COMMAND native_memory_checkpoint_driver --checklist)
        endif()
        if(TARGET pal_native_config)
            add_executable(native_embedding_configuration_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/embedding_configuration_driver.cpp)
            target_link_libraries(native_embedding_configuration_driver PRIVATE pal_native_ir pal_native_config pal_native_model_compile_mode OpenSSL::Crypto)
            add_executable(native_embedding_journal_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/embedding_journal_driver.cpp)
            target_include_directories(native_embedding_journal_driver PRIVATE ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/persistence "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_link_libraries(native_embedding_journal_driver PRIVATE pal_native_ir pal_native_config pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3)
            add_executable(native_embedding_resume_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/embedding_resume_driver.cpp)
            target_include_directories(native_embedding_resume_driver PRIVATE ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/persistence "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_link_libraries(native_embedding_resume_driver PRIVATE pal_native_ir pal_native_config pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3)
            if(TARGET pal_native_curl)
                target_compile_definitions(native_embedding_resume_driver PRIVATE PAL_NATIVE_EMBEDDING_URL_VALIDATION=1)
                target_link_libraries(native_embedding_resume_driver PRIVATE pal_native_curl)
            endif()
        endif()
        if(TARGET pal_native_identity_owner)
            add_library(pal_native_plugin_roster STATIC config/plugin_roster.cpp)
            target_include_directories(pal_native_plugin_roster PRIVATE ${PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR})
            target_compile_definitions(pal_native_plugin_roster PRIVATE TOML_EXCEPTIONS=0 TOML_HEADER_ONLY=1 JSON_NOEXCEPTION)
            target_compile_options(pal_native_plugin_roster PRIVATE -fno-exceptions)
            target_link_libraries(pal_native_plugin_roster PUBLIC pal_native_ir SQLite::SQLite3)
        endif()
        if(TARGET pal-native)
            target_sources(pal-native PRIVATE bootstrap/check_restore.cpp bootstrap/endpoint_inspect.cpp bootstrap/endpoint_mutation.cpp plugins/bunshin/endpoint_usage.cpp bootstrap/memory_inspect.cpp bootstrap/cache_configuration.cpp)
            target_compile_definitions(pal-native PRIVATE PAL_NATIVE_COLD_RESTORE=1 PAL_NATIVE_ENDPOINT_INSPECT=1 PAL_NATIVE_MEMORY_INSPECT=1 PAL_NATIVE_CACHE_CONFIGURATION=1)
            target_link_libraries(pal-native PRIVATE pal_native_cold_restore pal_native_legacy_display SQLite::SQLite3 OpenSSL::Crypto)
            if(TARGET pal_native_curl)
                target_compile_definitions(pal-native PRIVATE PAL_NATIVE_EMBEDDING_PLAN=1)
                target_link_libraries(pal-native PRIVATE pal_native_curl)
            endif()
            if(TARGET pal_native_identity_owner)
                target_sources(pal-native PRIVATE bootstrap/storage_initialize.cpp)
                target_compile_definitions(pal-native PRIVATE PAL_NATIVE_STORAGE_INIT=1)
                target_link_libraries(pal-native PRIVATE pal_native_identity_owner pal_native_plugin_roster)
            endif()
            if(TARGET native_bootstrap_checkpoint_fixture)
                target_compile_definitions(native_bootstrap_checkpoint_fixture PRIVATE PAL_NATIVE_BOOTSTRAP_RESTORE_TEST=1)
                target_link_libraries(native_bootstrap_checkpoint_fixture PRIVATE pal_native_manifest)
                add_test(NAME native_bootstrap_restore_test
                    COMMAND "${CMAKE_COMMAND}" "-DPAL_NATIVE_CLI=$<TARGET_FILE:pal-native>"
                        "-DFIXTURE_WRITER=$<TARGET_FILE:native_bootstrap_checkpoint_fixture>"
                        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/native-bootstrap-restore"
                        "-P" "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/check_restore_test.cmake")
            endif()
        endif()
    endif()
    if(PAL_NATIVE_BUILD_TESTS)
        target_compile_definitions(native_turn_guard_driver PRIVATE PAL_NATIVE_HISTORY_PAYLOAD)
        target_link_libraries(native_turn_guard_driver PRIVATE pal_native_ir)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        set_source_files_properties(live/role_guards.cpp live/artifact_metadata.cpp PROPERTIES COMPILE_OPTIONS "-fno-exceptions" COMPILE_DEFINITIONS "JSON_NOEXCEPTION")
    endif()
    if(PAL_NATIVE_BUILD_LIVE)
        target_sources(_pal_native_resident PRIVATE live/role_guards.cpp live/artifact_metadata.cpp)
        target_compile_definitions(_pal_native_resident PRIVATE PAL_NATIVE_HISTORY_PAYLOAD)
        target_link_libraries(_pal_native_resident PRIVATE pal_native_ir)
        # The payload-enabled wheel carries the core IR library beside the
        # extension. Do not leave an absolute build-directory dependency.
        if(APPLE)
            set_target_properties(_pal_native_resident PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
        elseif(UNIX)
            set_target_properties(_pal_native_resident PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
        endif()
    endif()
    if(PAL_NATIVE_BUILD_TESTS)
        add_executable(native_pin_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/pin_driver.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/pin_factory.cpp)
        target_include_directories(native_pin_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(native_pin_driver PRIVATE pal_native_model_compile_mode)
        endif()
        add_test(NAME native_pin_test COMMAND native_pin_driver)
        add_executable(native_receipt_pin_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/receipt_pin_driver.cpp)
        target_include_directories(native_receipt_pin_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(native_receipt_pin_driver PRIVATE pal_native_model_compile_mode)
        endif()
        add_test(NAME native_receipt_pin_test COMMAND native_receipt_pin_driver)
        add_executable(native_continuation_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/continuation_driver.cpp)
        target_include_directories(native_continuation_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR})
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(native_continuation_driver PRIVATE pal_native_model_compile_mode)
        endif()
        add_test(NAME native_continuation_test COMMAND native_continuation_driver)
        add_executable(native_ir_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/prompt_ir_driver.cpp)
        target_link_libraries(native_ir_driver PRIVATE pal_native_ir)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(native_ir_driver PRIVATE pal_native_model_compile_mode)
            find_package(OpenSSL REQUIRED COMPONENTS Crypto)
            add_executable(native_secret_file_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/secret_file_driver.cpp)
            target_include_directories(native_secret_file_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/security)
            target_link_libraries(native_secret_file_driver PRIVATE pal_native_ir pal_native_model_compile_mode OpenSSL::Crypto)
            add_test(NAME native_secret_file_test COMMAND native_secret_file_driver)
            add_executable(native_subscription_access_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/subscription_access_driver.cpp)
            target_include_directories(native_subscription_access_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly/chatgpt)
            target_link_libraries(native_subscription_access_driver PRIVATE pal_native_ir pal_native_model_compile_mode OpenSSL::Crypto)
        endif()
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            add_executable(native_cold_history_record_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/cold_history_record_driver.cpp)
            target_include_directories(native_cold_history_record_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history)
            target_link_libraries(native_cold_history_record_driver PRIVATE pal_native_ir pal_native_model_compile_mode OpenSSL::Crypto ${CMAKE_DL_LIBS})
        endif()
        if(TARGET pal_native_ir AND TARGET pal_native_legacy_display AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_memory_recall_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_recall_driver.cpp)
            target_include_directories(native_memory_recall_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history)
            target_link_libraries(native_memory_recall_driver PRIVATE pal_native_ir pal_native_legacy_display OpenSSL::Crypto)
            target_compile_options(native_memory_recall_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_memory_recall_driver PRIVATE JSON_NOEXCEPTION PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            add_test(NAME native_memory_recall_test COMMAND native_memory_recall_driver)
        endif()
        if(TARGET pal_native_ir AND TARGET SQLite::SQLite3 AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_role_memory_source_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/role_memory_source_driver.cpp)
            target_include_directories(native_role_memory_source_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history)
            target_link_libraries(native_role_memory_source_driver PRIVATE pal_native_ir SQLite::SQLite3 pal_native_libuv)
            target_compile_options(native_role_memory_source_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_role_memory_source_driver PRIVATE JSON_NOEXCEPTION PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            add_test(NAME native_role_memory_source_test COMMAND native_role_memory_source_driver)
            add_executable(native_artifact_read_repository_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/artifact_read_repository_driver.cpp)
            target_include_directories(native_artifact_read_repository_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/artifact ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(native_artifact_read_repository_driver PRIVATE pal_native_ir SQLite::SQLite3)
            target_compile_options(native_artifact_read_repository_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_artifact_read_repository_driver PRIVATE JSON_NOEXCEPTION PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            add_test(NAME native_artifact_read_repository_test COMMAND native_artifact_read_repository_driver)
        endif()
        if(TARGET pal_native_ir AND TARGET pal_native_runtime_key AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_role_checkpoint_auth_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/role_checkpoint_auth_driver.cpp)
            target_include_directories(native_role_checkpoint_auth_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history)
            target_link_libraries(native_role_checkpoint_auth_driver PRIVATE pal_native_ir pal_native_runtime_key OpenSSL::Crypto)
            target_compile_options(native_role_checkpoint_auth_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_role_checkpoint_auth_driver PRIVATE JSON_NOEXCEPTION PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            add_test(NAME native_role_checkpoint_auth_test COMMAND native_role_checkpoint_auth_driver)
        endif()
        if(PAL_NATIVE_JACQUARD_INCLUDE_DIR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_review_state_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/review_state_driver.cpp)
            if(TARGET pal_native_cold_restore)
                target_link_libraries(native_review_state_driver PRIVATE pal_native_cold_restore)
            else()
                target_sources(native_review_state_driver PRIVATE ${PAL_NATIVE_IR_SOURCES})
            endif()
            target_include_directories(native_review_state_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(native_review_state_driver PRIVATE nlohmann_json::nlohmann_json)
            if(TARGET pal_native_legacy_display)
                target_link_libraries(native_review_state_driver PRIVATE pal_native_legacy_display OpenSSL::Crypto)
                target_compile_definitions(native_review_state_driver PRIVATE PAL_NATIVE_REVIEW_BATCH_DIGEST=1)
            endif()
            target_compile_options(native_review_state_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_review_state_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
            add_test(NAME native_review_state_test COMMAND native_review_state_driver)
            if(TARGET pal_native_cold_restore AND TARGET pal_native_legacy_display AND PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_LEASE_INCLUDE_DIR AND PAL_NATIVE_LIBUV_LIBRARY)
                add_executable(native_review_coordinator_driver
                    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/review_coordinator_driver.cpp)
                target_include_directories(native_review_coordinator_driver PRIVATE
                    ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/include
                    ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                target_link_libraries(native_review_coordinator_driver PRIVATE pal_native_cold_restore
                    pal_native_legacy_display nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3 pal_native_libuv pthread)
                target_compile_options(native_review_coordinator_driver PRIVATE -UNDEBUG -fno-exceptions)
                target_compile_definitions(native_review_coordinator_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
                add_test(NAME native_review_coordinator_test COMMAND native_review_coordinator_driver)
            endif()
            add_executable(native_checkpoint_msgpack_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/checkpoint_msgpack_driver.cpp)
            target_include_directories(native_checkpoint_msgpack_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/persistence
                ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_checkpoint_msgpack_driver PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto)
            target_compile_options(native_checkpoint_msgpack_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_checkpoint_msgpack_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
            add_test(NAME native_checkpoint_msgpack_test COMMAND native_checkpoint_msgpack_driver)

            add_executable(native_turn_table_noexcept_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/turn_table_driver.cpp)
            if(TARGET pal_native_cold_restore)
                target_link_libraries(native_turn_table_noexcept_driver PRIVATE pal_native_cold_restore)
                add_executable(native_round_pin_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/round_pin_driver.cpp)
                target_include_directories(native_round_pin_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history)
                target_link_libraries(native_round_pin_driver PRIVATE pal_native_cold_restore pal_native_model_compile_mode OpenSSL::Crypto)
                add_test(NAME native_round_pin_test COMMAND native_round_pin_driver)
            else()
                target_sources(native_turn_table_noexcept_driver PRIVATE ${PAL_NATIVE_IR_SOURCES})
            endif()
            target_include_directories(native_turn_table_noexcept_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_LEASE_INCLUDE_DIR}
                ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/history)
            find_package(OpenSSL REQUIRED COMPONENTS Crypto)
            target_link_libraries(native_turn_table_noexcept_driver PRIVATE pal_native_archive_redaction nlohmann_json::nlohmann_json pthread pal_native_libuv OpenSSL::Crypto ${CMAKE_DL_LIBS})
            target_compile_options(native_turn_table_noexcept_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_turn_table_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            if(PAL_NATIVE_MODEL_NOEXCEPT)
                target_compile_definitions(native_turn_table_noexcept_driver PRIVATE JSON_NOEXCEPTION)
            endif()
            if(PAL_NATIVE_LEASE_CHECKING)
                target_compile_definitions(native_turn_table_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
            endif()
            add_test(NAME native_turn_table_test COMMAND native_turn_table_noexcept_driver)
            add_test(NAME native_warm_coverage_test COMMAND native_turn_table_noexcept_driver --warm-coverage)
            add_test(NAME native_selected_seed_test COMMAND native_turn_table_noexcept_driver --selected-seed)
            add_test(NAME native_continuity_anchor_test COMMAND native_turn_table_noexcept_driver --continuity-anchor)
            if(TARGET pal_native_manifest AND PAL_NATIVE_MODEL_NOEXCEPT)
                target_link_libraries(native_turn_table_noexcept_driver PRIVATE pal_native_manifest)
                target_compile_definitions(native_turn_table_noexcept_driver PRIVATE PAL_NATIVE_CHECKPOINT_GRAPH_TEST=1)
                add_test(NAME native_checkpoint_owner_graph_test COMMAND native_turn_table_noexcept_driver --checkpoint-graph)
            endif()
            add_executable(native_history_visibility_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/history_visibility_driver.cpp)
            target_include_directories(native_history_visibility_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_history_visibility_driver PRIVATE nlohmann_json::nlohmann_json)
            target_compile_options(native_history_visibility_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_history_visibility_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            add_test(NAME native_history_visibility_test COMMAND native_history_visibility_driver)

        endif()
        if(PAL_NATIVE_JACQUARD_INCLUDE_DIR)
            add_executable(native_round_benchmark
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/round_benchmark.cpp)
            target_include_directories(native_round_benchmark PRIVATE
                ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/history)
            target_link_libraries(native_round_benchmark PRIVATE pal_native_ir pal_native_archive_redaction pal_native_libuv pthread)
            if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
                target_compile_options(native_round_benchmark PRIVATE -fno-exceptions)
                target_compile_definitions(native_round_benchmark PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            endif()
        endif()
        # Separate all-no-exceptions IR evidence target. Do not mix nlohmann
        # inline exception modes across the existing shape image ABI.
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_ir_noexcept_driver ${PAL_NATIVE_IR_SOURCES}
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/prompt_ir_driver.cpp)
            target_include_directories(native_ir_noexcept_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_ir_noexcept_driver PRIVATE nlohmann_json::nlohmann_json)
            target_compile_options(native_ir_noexcept_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_ir_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            if(PAL_NATIVE_LEASE_CHECKING)
                target_compile_definitions(native_ir_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
            endif()
        endif()
    endif()
endif()

if(PAL_NATIVE_BUILD_IR)
    pal_native_require(PAL_NATIVE_PORTAL_INCLUDE_DIR "${PAL_NATIVE_PORTAL_PIN}" "Portal")
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    add_library(pal_native_model_registry STATIC model/model_registry.cpp)
    set_target_properties(pal_native_model_registry PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(pal_native_model_registry PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(pal_native_model_registry PUBLIC pal_native_ir ${CMAKE_DL_LIBS} OpenSSL::Crypto pal_native_libuv)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(pal_native_model_registry PUBLIC pal_native_model_compile_mode)
    endif()
    set_target_properties(pal_native_model_registry PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(PAL_NATIVE_BUILD_TESTS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        # Separate consistent exception-free image/host ABI. Do not mix
        # JSON exception modes with the production shape modules.
        add_library(pal_model_registry_noexcept_test_image MODULE
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_registry_noexcept_module.cpp)
        add_executable(native_model_registry_noexcept_driver model/model_registry.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_registry_noexcept_driver.cpp)
        foreach(target IN ITEMS pal_model_registry_noexcept_test_image native_model_registry_noexcept_driver)
            target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
                ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(${target} PRIVATE nlohmann_json::nlohmann_json pthread ${CMAKE_DL_LIBS})
            target_compile_options(${target} PRIVATE -fno-exceptions)
            target_compile_definitions(${target} PRIVATE JSON_NOEXCEPTION PORTAL_NO_EXCEPTION_STRICT=1)
            if(PAL_NATIVE_LEASE_CHECKING)
                target_compile_definitions(${target} PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
            endif()
        endforeach()
        target_compile_definitions(pal_model_registry_noexcept_test_image PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
        set_target_properties(pal_model_registry_noexcept_test_image PROPERTIES PREFIX ""
            CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(pal_model_registry_noexcept_test_image PRIVATE -fno-gnu-unique)
        endif()
        target_link_libraries(native_model_registry_noexcept_driver PRIVATE pal_native_libuv)
        add_test(NAME native_model_registry_noexcept_test COMMAND native_model_registry_noexcept_driver
            $<TARGET_FILE:pal_model_registry_noexcept_test_image> $<TARGET_FILE:pal_model_default_assembly> $<TARGET_FILE:pal_model_common_strategies>)
        add_executable(native_model_observation_noexcept_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_observation_noexcept_driver.cpp)
        target_include_directories(native_model_observation_noexcept_driver PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/model
            ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_model_observation_noexcept_driver PRIVATE nlohmann_json::nlohmann_json pal_native_libuv pthread)
        target_compile_options(native_model_observation_noexcept_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_model_observation_noexcept_driver PRIVATE JSON_NOEXCEPTION)
        if(PAL_NATIVE_LEASE_CHECKING)
            target_compile_definitions(native_model_observation_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
        endif()
        # Indirect IR payloads now retire in the IR library. These isolated
        # fixtures must use the same JSON mode on both sides of the image.
        foreach(target IN ITEMS native_model_observation_noexcept_driver native_model_registry_noexcept_driver pal_model_registry_noexcept_test_image)
            if(PAL_NATIVE_MODEL_NOEXCEPT)
                target_link_libraries(${target} PRIVATE pal_native_ir)
            else()
                target_sources(${target} PRIVATE ${PAL_NATIVE_IR_SOURCES})
            endif()
        endforeach()
        add_test(NAME native_model_observation_noexcept_test COMMAND native_model_observation_noexcept_driver)
        add_executable(native_model_left_noexcept_driver ${PAL_NATIVE_IR_SOURCES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_left_noexcept_driver.cpp)
        target_include_directories(native_model_left_noexcept_driver PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/history
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_model_left_noexcept_driver PRIVATE pal_native_archive_redaction nlohmann_json::nlohmann_json pal_native_libuv pthread)
        target_compile_options(native_model_left_noexcept_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_model_left_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        if(PAL_NATIVE_LEASE_CHECKING)
            target_compile_definitions(native_model_left_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
        endif()
        add_test(NAME native_model_left_noexcept_test COMMAND native_model_left_noexcept_driver)
        add_executable(native_budget_book_noexcept_driver ${PAL_NATIVE_IR_SOURCES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/native_budget_book_driver.cpp)
        target_include_directories(native_budget_book_noexcept_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(native_budget_book_noexcept_driver PRIVATE nlohmann_json::nlohmann_json pthread OpenSSL::Crypto)
        target_compile_options(native_budget_book_noexcept_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_budget_book_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        if(PAL_NATIVE_LEASE_CHECKING)
            target_compile_definitions(native_budget_book_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
        endif()
        add_test(NAME native_budget_book_noexcept_test COMMAND native_budget_book_noexcept_driver)
        add_executable(native_cache_reminder_owner_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/cache_reminder_owner_driver.cpp)
        target_include_directories(native_cache_reminder_owner_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_compile_options(native_cache_reminder_owner_driver PRIVATE -UNDEBUG -fno-exceptions)
        target_link_libraries(native_cache_reminder_owner_driver PRIVATE pal_native_model_compile_mode OpenSSL::Crypto nlohmann_json::nlohmann_json pal_native_libuv pthread)
        add_test(NAME native_cache_reminder_owner_test COMMAND native_cache_reminder_owner_driver)
        add_executable(native_cache_paid_deadline_owner_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/cache_paid_deadline_owner_driver.cpp)
        target_include_directories(native_cache_paid_deadline_owner_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_compile_options(native_cache_paid_deadline_owner_driver PRIVATE -UNDEBUG -fno-exceptions)
        target_link_libraries(native_cache_paid_deadline_owner_driver PRIVATE pal_native_model_compile_mode OpenSSL::Crypto nlohmann_json::nlohmann_json pal_native_libuv pthread)
        add_test(NAME native_cache_paid_deadline_owner_test COMMAND native_cache_paid_deadline_owner_driver)
        add_executable(native_cache_notice_lifetime_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/cache_notice_lifetime_driver.cpp)
        target_include_directories(native_cache_notice_lifetime_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_compile_options(native_cache_notice_lifetime_driver PRIVATE -UNDEBUG -fno-exceptions)
        target_link_libraries(native_cache_notice_lifetime_driver PRIVATE pal_native_libuv pthread)
        if(TARGET pal_native_resident_owner)
            target_link_libraries(native_cache_notice_lifetime_driver PRIVATE pal_native_resident_owner)
            target_compile_definitions(native_cache_notice_lifetime_driver PRIVATE PAL_NATIVE_NOTICE_KERNEL_TIMER_TEST=1)
        endif()
        add_test(NAME native_cache_notice_lifetime_test COMMAND native_cache_notice_lifetime_driver)
        set_tests_properties(native_cache_notice_lifetime_test PROPERTIES TIMEOUT 20)
        add_executable(native_cache_deadline_noexcept_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/native_cache_deadline_driver.cpp)
        target_include_directories(native_cache_deadline_noexcept_driver PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/model)
        target_compile_options(native_cache_deadline_noexcept_driver PRIVATE -UNDEBUG -fno-exceptions)
        add_test(NAME native_cache_deadline_noexcept_test COMMAND native_cache_deadline_noexcept_driver)
        add_executable(native_keepalive_account_noexcept_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/native_keepalive_account_driver.cpp)
        target_include_directories(native_keepalive_account_noexcept_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_compile_options(native_keepalive_account_noexcept_driver PRIVATE -fno-exceptions)
        add_test(NAME native_keepalive_account_noexcept_test COMMAND native_keepalive_account_noexcept_driver)
        add_executable(native_budget_noexcept_driver ${PAL_NATIVE_IR_SOURCES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/native_budget_driver.cpp)
        target_include_directories(native_budget_noexcept_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_budget_noexcept_driver PRIVATE nlohmann_json::nlohmann_json pthread)
        target_compile_options(native_budget_noexcept_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_budget_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        if(PAL_NATIVE_LEASE_CHECKING)
            target_compile_definitions(native_budget_noexcept_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
        endif()
        pal_native_add_shape_tests()
        add_executable(native_anthropic_cache_book_driver ${PAL_NATIVE_IR_SOURCES}
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/anthropic_cache_book_driver.cpp)
        target_include_directories(native_anthropic_cache_book_driver PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/shapes
            ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_anthropic_cache_book_driver PRIVATE nlohmann_json::nlohmann_json pthread)
        target_compile_options(native_anthropic_cache_book_driver PRIVATE -fno-exceptions)
        target_compile_definitions(native_anthropic_cache_book_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        if(PAL_NATIVE_LEASE_CHECKING)
            target_compile_definitions(native_anthropic_cache_book_driver PRIVATE PAL_NATIVE_REQUIRE_LEASE_CHECKS=1)
        endif()
        add_test(NAME native_anthropic_cache_book_test COMMAND native_anthropic_cache_book_driver --self-test)
    endif()
    add_library(pal_model_default_assembly MODULE model/assembly/default.cpp)
    target_include_directories(pal_model_default_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(pal_model_default_assembly PRIVATE pal_native_ir OpenSSL::Crypto)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(pal_model_default_assembly PRIVATE pal_native_model_compile_mode)
    endif()
    target_compile_definitions(pal_model_default_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
    set_target_properties(pal_model_default_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_model_default_assembly PRIVATE -fno-gnu-unique)
    endif()
    if(APPLE)
        set_target_properties(pal_model_default_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(pal_model_default_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    endif()
    add_library(pal_model_deepseek_assembly MODULE model/assembly/deepseek.cpp)
    target_include_directories(pal_model_deepseek_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(pal_model_deepseek_assembly PRIVATE pal_native_ir OpenSSL::Crypto)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(pal_model_deepseek_assembly PRIVATE pal_native_model_compile_mode)
    endif()
    target_compile_definitions(pal_model_deepseek_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
    set_target_properties(pal_model_deepseek_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_model_deepseek_assembly PRIVATE -fno-gnu-unique)
    endif()
    if(APPLE)
        set_target_properties(pal_model_deepseek_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(pal_model_deepseek_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    endif()
    add_library(pal_model_gemini_assembly MODULE model/assembly/gemini.cpp)
    target_include_directories(pal_model_gemini_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(pal_model_gemini_assembly PRIVATE pal_native_ir OpenSSL::Crypto)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(pal_model_gemini_assembly PRIVATE pal_native_model_compile_mode)
    endif()
    target_compile_definitions(pal_model_gemini_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
    set_target_properties(pal_model_gemini_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_model_gemini_assembly PRIVATE -fno-gnu-unique)
    endif()
    if(APPLE)
        set_target_properties(pal_model_gemini_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(pal_model_gemini_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    endif()
    add_library(pal_model_chatgpt_assembly MODULE model/assembly/chatgpt.cpp)
    target_include_directories(pal_model_chatgpt_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly/chatgpt ${CMAKE_CURRENT_SOURCE_DIR}/security ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(pal_model_chatgpt_assembly PRIVATE pal_native_ir OpenSSL::Crypto)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(pal_model_chatgpt_assembly PRIVATE pal_native_model_compile_mode)
    endif()
    target_compile_definitions(pal_model_chatgpt_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
    set_target_properties(pal_model_chatgpt_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_model_chatgpt_assembly PRIVATE -fno-gnu-unique)
    endif()
    if(APPLE)
        set_target_properties(pal_model_chatgpt_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(pal_model_chatgpt_assembly PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    endif()
    add_library(pal_model_common_strategies MODULE model/strategy/common.cpp)
    target_include_directories(pal_model_common_strategies PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR})
    target_link_libraries(pal_model_common_strategies PRIVATE pal_native_ir)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(pal_model_common_strategies PRIVATE pal_native_model_compile_mode)
    endif()
    target_compile_definitions(pal_model_common_strategies PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
    set_target_properties(pal_model_common_strategies PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_model_common_strategies PRIVATE -fno-gnu-unique)
    endif()
    if(APPLE)
        set_target_properties(pal_model_common_strategies PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(pal_model_common_strategies PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    endif()
    if(PAL_NATIVE_BUILD_TESTS)
        add_library(pal_model_fixture_opaque_assembly MODULE ../tests/isolated_demo/developer/model_fixture_opaque_assembly.cpp)
        target_include_directories(pal_model_fixture_opaque_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(pal_model_fixture_opaque_assembly PRIVATE pal_native_ir OpenSSL::Crypto)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(pal_model_fixture_opaque_assembly PRIVATE pal_native_model_compile_mode)
        endif()
        target_compile_definitions(pal_model_fixture_opaque_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
        set_target_properties(pal_model_fixture_opaque_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(pal_model_fixture_opaque_assembly PRIVATE -fno-gnu-unique)
        endif()
        add_library(pal_model_fixture_paid_assembly MODULE ../tests/isolated_demo/developer/model_fixture_paid_assembly.cpp)
        target_include_directories(pal_model_fixture_paid_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly ${PAL_NATIVE_FF_INCLUDE_DIR})
        target_link_libraries(pal_model_fixture_paid_assembly PRIVATE pal_native_ir OpenSSL::Crypto)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(pal_model_fixture_paid_assembly PRIVATE pal_native_model_compile_mode)
        endif()
        target_compile_definitions(pal_model_fixture_paid_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
        set_target_properties(pal_model_fixture_paid_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(pal_model_fixture_paid_assembly PRIVATE -fno-gnu-unique)
        endif()
        add_library(pal_model_fixture_cache_assembly MODULE ../tests/isolated_demo/developer/model_fixture_cache_assembly.cpp)
        target_include_directories(pal_model_fixture_cache_assembly PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR})
        target_link_libraries(pal_model_fixture_cache_assembly PRIVATE pal_native_ir)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(pal_model_fixture_cache_assembly PRIVATE pal_native_model_compile_mode)
        endif()
        target_compile_definitions(pal_model_fixture_cache_assembly PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
        set_target_properties(pal_model_fixture_cache_assembly PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(pal_model_fixture_cache_assembly PRIVATE -fno-gnu-unique)
        endif()
        add_library(pal_model_fixture_strategy MODULE ../tests/isolated_demo/developer/model_fixture_strategy.cpp)
        target_include_directories(pal_model_fixture_strategy PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR})
        target_link_libraries(pal_model_fixture_strategy PRIVATE pal_native_ir)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_link_libraries(pal_model_fixture_strategy PRIVATE pal_native_model_compile_mode)
        endif()
        target_compile_definitions(pal_model_fixture_strategy PRIVATE LSE_ACCESS_UNLOADABLE_IMAGE=1)
        set_target_properties(pal_model_fixture_strategy PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(pal_model_fixture_strategy PRIVATE -fno-gnu-unique)
        endif()
    endif()
    pal_native_add_shape_images()
    if(TARGET native_turn_table_noexcept_driver)
        add_dependencies(native_turn_table_noexcept_driver pal_model_openai_completion pal_model_anthropic_messages pal_model_openai_response pal_model_gemini_interactions)
        add_test(NAME native_history_shape_repair_test COMMAND native_turn_table_noexcept_driver --repair-root $<TARGET_FILE_DIR:pal_model_openai_completion>)
    endif()
    if(TARGET native_cold_history_record_driver)
        add_dependencies(native_cold_history_record_driver pal_model_openai_completion pal_model_anthropic_messages pal_model_openai_response pal_model_gemini_interactions)
        if(PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE)
            get_filename_component(cold_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
            add_test(NAME native_cold_history_record_test
                COMMAND ${CMAKE_COMMAND} -E env "PAL_NATIVE_MODEL_BUILD=$<TARGET_FILE_DIR:native_cold_history_record_driver>"
                    "PYTHONPATH=${cold_repo_root}/python:${cold_repo_root}" "PYTHONNOUSERSITE=1" "PYTEST_DISABLE_PLUGIN_AUTOLOAD=1"
                    "${PAL_NATIVE_SHAPE_PYTEST_EXECUTABLE}" -m pytest -q
                    "${cold_repo_root}/tests/isolated_demo/developer/test_native_cold_history_record.py")
            set_tests_properties(native_cold_history_record_test PROPERTIES LABELS native-history TIMEOUT 120 WORKING_DIRECTORY "${cold_repo_root}")
        endif()
    endif()
endif()

# The actual model owner is a native service library. The optional Python
# binding consumes the same port as every independent native caller.
if(PAL_NATIVE_BUILD_IR AND PAL_NATIVE_BUILD_HTTP)
    find_package(SQLite3 3.24 REQUIRED)
    add_library(pal_native_model_host SHARED model/model_host_port.cpp model/request_policy.cpp model/cold_endpoint_policy.cpp)
    # Only the targeted SDK experiment needs a separate checked object.
    # In a full build, retain the production owner's guards and dependencies.
    if(TARGET pal_checked_compact AND NOT PAL_NATIVE_LIMITED_CPP_ALL)
        target_link_libraries(pal_native_model_host PRIVATE pal_checked_compact)
    else()
        target_sources(pal_native_model_host PRIVATE model/compact_admission.cpp)
    endif()
    target_include_directories(pal_native_model_host PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/security ${CMAKE_CURRENT_SOURCE_DIR}/control)
    target_link_libraries(pal_native_model_host PUBLIC pal_native_ir PRIVATE pal_native_model_registry pal_native_http SQLite::SQLite3 OpenSSL::Crypto pthread)
    set_target_properties(pal_native_model_host PROPERTIES SOVERSION 179 CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(pal_native_model_host PRIVATE -fno-gnu-unique)
    endif()
    if(APPLE)
        set_target_properties(pal_native_model_host PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "@loader_path")
    elseif(UNIX)
        set_target_properties(pal_native_model_host PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "$ORIGIN")
    endif()
    if(TARGET pal_native_cold_restore AND TARGET pal_native_prompt_owner AND PAL_NATIVE_MODEL_NOEXCEPT)
        add_library(pal_native_dialogue STATIC bootstrap/dialogue.cpp bootstrap/passive_checkpoint_modules.cpp)
        if(TARGET pal_native_resident_owner)
            target_sources(pal_native_dialogue PRIVATE bootstrap/tool_group.cpp bootstrap/dialogue_effects.cpp bootstrap/text_exchange.cpp bootstrap/native_tool_execution.cpp bootstrap/tool_declarations.cpp bootstrap/sidecar_catalogue.cpp bootstrap/sidecar_host.cpp bootstrap/sidecar_channel.cpp checklist/service.cpp execution/basic_shell.cpp execution/basic_execution.cpp kernel/stagnation.cpp)
            target_compile_definitions(pal_native_dialogue PRIVATE PAL_NATIVE_HISTORY_PAYLOAD=1)
            target_include_directories(pal_native_dialogue PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_PORTAL_INCLUDE_DIR})
            set_source_files_properties(bootstrap/sidecar_catalogue.cpp bootstrap/sidecar_host.cpp bootstrap/sidecar_channel.cpp PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/control;${CMAKE_CURRENT_SOURCE_DIR}/channel;${CMAKE_CURRENT_SOURCE_DIR}/identity;${CMAKE_CURRENT_SOURCE_DIR}/persistence;${CMAKE_CURRENT_SOURCE_DIR}/bootstrap;${CMAKE_CURRENT_SOURCE_DIR}/history;${CMAKE_CURRENT_SOURCE_DIR}/prompt")
            target_link_libraries(pal_native_dialogue PUBLIC pal_native_resident_owner)
        endif()
        set_target_properties(pal_native_dialogue PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_include_directories(pal_native_dialogue PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/config)
        target_link_libraries(pal_native_dialogue PUBLIC pal_native_cold_restore pal_native_prompt_owner pal_native_model_host
            PRIVATE pal_native_checklist_owner pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3 pal_native_legacy_display)
        add_library(pal_native_human_session STATIC bootstrap/dialogue_session.cpp bootstrap/dialogue_host.cpp bootstrap/bundle_deployment.cpp)
        # One authoritative target roster supplies both the relocatable
        # bundle install and the native host's compiled logical registry.
        set(PAL_NATIVE_BUNDLE_shape pal_model_openai_completion pal_model_openai_response
            pal_model_anthropic_messages pal_model_gemini_interactions)
        set(PAL_NATIVE_BUNDLE_assembly pal_model_default_assembly pal_model_deepseek_assembly
            pal_model_gemini_assembly pal_model_chatgpt_assembly)
        set(PAL_NATIVE_BUNDLE_strategy pal_model_common_strategies)
        set(PAL_NATIVE_BUNDLE_IMAGES)
        set(PAL_NATIVE_BUNDLE_DECLARATIONS "")
        foreach(kind shape assembly strategy)
            foreach(target IN LISTS PAL_NATIVE_BUNDLE_${kind})
                list(APPEND PAL_NATIVE_BUNDLE_IMAGES ${target})
                string(REGEX REPLACE "^pal_model_" "" identity "${target}")
                string(APPEND PAL_NATIVE_BUNDLE_DECLARATIONS
                    "    {Kind::${kind}, \"${identity}\", \"$<TARGET_FILE_NAME:${target}>\"},\n")
            endforeach()
        endforeach()
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/native_bundle_images.inc"
            CONTENT "${PAL_NATIVE_BUNDLE_DECLARATIONS}")
        set_target_properties(pal_native_human_session PROPERTIES POSITION_INDEPENDENT_CODE ON)
        target_include_directories(pal_native_human_session PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/kernel
            ${CMAKE_CURRENT_SOURCE_DIR}/control
            ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_link_libraries(pal_native_human_session PUBLIC pal_native_dialogue
            PRIVATE pal_native_identity_owner pal_native_config pal_native_plugin_roster pal_native_model_compile_mode SQLite::SQLite3 OpenSSL::Crypto
            pal_native_libuv pthread ${CMAKE_DL_LIBS})
        if(PAL_NATIVE_BUILD_TESTS)
            add_executable(native_l3_inventory_lane_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/l3_inventory_lane_driver.cpp)
            target_include_directories(native_l3_inventory_lane_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${CMAKE_CURRENT_SOURCE_DIR}/execution ${PAL_NATIVE_FF_INCLUDE_DIR}
                ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_link_libraries(native_l3_inventory_lane_driver PRIVATE pal_native_ir pal_native_config pal_native_model_compile_mode
                nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3 pal_native_libuv pthread)
            target_compile_options(native_l3_inventory_lane_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_l3_inventory_lane_driver PRIVATE JSON_NOEXCEPTION)
            add_executable(native_identity_read_lane_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/identity_read_lane_driver.cpp)
            target_include_directories(native_identity_read_lane_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/identity ${CMAKE_CURRENT_SOURCE_DIR}/include
                ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${CMAKE_CURRENT_SOURCE_DIR}/execution ${PAL_NATIVE_FF_INCLUDE_DIR}
                ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_link_libraries(native_identity_read_lane_driver PRIVATE pal_native_identity_owner pal_native_model_compile_mode
                nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3 pal_native_libuv pthread)
            target_compile_options(native_identity_read_lane_driver PRIVATE -UNDEBUG)
            add_test(NAME native_identity_read_lane_test COMMAND native_identity_read_lane_driver)
        endif()
        add_library(pal_native_local_channel STATIC bootstrap/local_socket.cpp bootstrap/queued_human_transport.cpp bootstrap/registered_language_factory.cpp)
        target_include_directories(pal_native_local_channel PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/config)
        if(TARGET pal_native_resident_owner)
            target_sources(pal_native_local_channel PRIVATE bootstrap/local_resident_text.cpp channel/recovery_endpoint.cpp)
            target_link_libraries(pal_native_local_channel PRIVATE OpenSSL::Crypto pal_native_channel_route_owner pal_native_dialogue_presentation)
            target_include_directories(pal_native_local_channel PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/control)
        endif()
        target_include_directories(pal_native_local_channel PUBLIC ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/channel)
        target_link_libraries(pal_native_local_channel PUBLIC pal_native_human_session SQLite::SQLite3
            PRIVATE pal_native_model_compile_mode pal_native_libuv)
        if(PAL_NATIVE_BUILD_TESTS)
            add_executable(native_local_hub_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/local_hub_driver.cpp)
            # This driver exercises libuv setup and teardown inside assertions.
            target_compile_options(native_local_hub_driver PRIVATE -UNDEBUG)
            target_include_directories(native_local_hub_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/channel)
            target_link_libraries(native_local_hub_driver PRIVATE pal_native_local_channel pal_native_model_compile_mode pal_native_libuv)
            if(TARGET pal_native_resident_owner)
                target_compile_definitions(native_local_hub_driver PRIVATE PAL_TEST_RESIDENT_CHANNEL)
                target_link_libraries(native_local_hub_driver PRIVATE pal_native_resident_owner)
            endif()
            add_test(NAME native_local_hub_test COMMAND native_local_hub_driver)
        endif()
        # Shared receipt presentation is an adapter, not the Resident owner.
        add_library(pal_native_dialogue_presentation STATIC bootstrap/dialogue_presentation.cpp)
        target_link_libraries(pal_native_dialogue_presentation PUBLIC pal_native_human_session SQLite::SQLite3 OpenSSL::Crypto
            PRIVATE pal_native_model_compile_mode pal_native_libuv)
        target_include_directories(pal_native_dialogue_presentation PRIVATE ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        if(PAL_NATIVE_BUILD_TESTS)
            add_executable(native_fault_presentation_test
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/fault_presentation_test.cpp)
            target_include_directories(native_fault_presentation_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap
                ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
                ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
            target_link_libraries(native_fault_presentation_test PRIVATE pal_native_dialogue_presentation pal_native_model_compile_mode)
            target_compile_options(native_fault_presentation_test PRIVATE -UNDEBUG)
            add_test(NAME native_fault_presentation_test COMMAND native_fault_presentation_test)
        endif()
        if(TARGET pal_native_resident_owner)
            # The common Resident composition does not link the old CLI
            # consumer or instantiate a second turn loop during cold startup.
            find_package(LibArchive 3.3 REQUIRED)
            add_library(pal_native_resident_bootstrap STATIC bootstrap/resident_bootstrap.cpp bootstrap/channel_endpoint_inspection.cpp bootstrap/failure_observation.cpp config/package_inventory.cpp config/package_artifact.cpp config/package_cache.cpp config/package_retirement.cpp config/package_candidate.cpp config/package_prepare.cpp config/package_manifest.cpp config/package_hook.cpp config/package_job.cpp bootstrap/package_runtime.cpp bootstrap/package_publication.cpp bootstrap/package_activation.cpp bootstrap/package_removal_flow.cpp bootstrap/package_completion.cpp bootstrap/memory_review_control.cpp bootstrap/memory_swap_work.cpp bootstrap/plugin_inventory_work.cpp bootstrap/memory_swap_background.cpp bootstrap/memory_swap_generation_background.cpp)
            target_link_libraries(pal_native_resident_bootstrap PUBLIC pal_native_archive_redaction pal_native_local_channel pal_native_dialogue_presentation
                PRIVATE pal_native_model_compile_mode OpenSSL::Crypto pal_native_libuv)
            target_link_libraries(pal_native_resident_bootstrap PRIVATE LibArchive::LibArchive)
            set_source_files_properties(bootstrap/failure_observation.cpp PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/execution")
            set_source_files_properties(config/package_manifest.cpp config/package_artifact.cpp config/package_retirement.cpp PROPERTIES
                INCLUDE_DIRECTORIES "${PAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR}"
                COMPILE_DEFINITIONS "TOML_EXCEPTIONS=0;TOML_HEADER_ONLY=1")
            target_include_directories(pal_native_resident_bootstrap PRIVATE ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR}
                ${PAL_NATIVE_FF_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/config ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/kernel ${CMAKE_CURRENT_SOURCE_DIR}/persistence "${CMAKE_CURRENT_BINARY_DIR}/generated")
            if(PAL_NATIVE_BUILD_CHANNEL_LANGUAGE_EDGE)
                find_package(Python3 3.11 COMPONENTS Interpreter Development.Embed Development.Module REQUIRED)
                # The Manager needs two Portal contracts and no resident/model runtime.
                Python3_add_library(_pal_bunshin_guards MODULE live/role_guards_module.cpp live/role_guards.cpp)
                Python3_add_library(_pal_artifact_metadata MODULE live/artifact_metadata_module.cpp live/artifact_metadata.cpp)
                Python3_add_library(_pal_execution_approval MODULE live/execution_approval_module.cpp)
                Python3_add_library(_pal_sidecar MODULE live/sidecar_module.cpp)
                target_include_directories(_pal_sidecar PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
                target_compile_options(_pal_sidecar PRIVATE -fno-exceptions)
                if(PAL_NATIVE_BUILD_TESTS)
                    add_executable(native_sidecar_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/sidecar_driver.cpp)
                    target_include_directories(native_sidecar_driver PRIVATE ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
                        ${PAL_NATIVE_PORTAL_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap)
                    # The receipt fixture uses the generated history contracts.
                    target_include_directories(native_sidecar_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/history)
                    target_link_libraries(native_sidecar_driver PRIVATE SQLite::SQLite3 nlohmann_json::nlohmann_json pal_native_libuv)
                    target_compile_definitions(native_sidecar_driver PRIVATE JSON_NOEXCEPTION)
                    target_compile_options(native_sidecar_driver PRIVATE -UNDEBUG -fno-exceptions)
                    add_dependencies(native_sidecar_driver _pal_sidecar)
                    add_test(NAME native_sidecar_test COMMAND native_sidecar_driver "${Python3_EXECUTABLE}"
                        "$<TARGET_FILE_DIR:_pal_sidecar>:${CMAKE_CURRENT_SOURCE_DIR}/../python"
                        "${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/sidecar_fixture.py")
                    set_tests_properties(native_sidecar_test PROPERTIES TIMEOUT 20)
                    option(PAL_NATIVE_TEST_BWRAP "Test installed Linux Bubblewrap with a local Python virtual environment" OFF)
                    if(PAL_NATIVE_TEST_BWRAP)
                        add_test(NAME native_sidecar_bwrap_test COMMAND native_sidecar_driver "${Python3_EXECUTABLE}"
                            "$<TARGET_FILE_DIR:_pal_sidecar>:${CMAKE_CURRENT_SOURCE_DIR}/../python"
                            "${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/sidecar_fixture.py" sandbox)
                        set_tests_properties(native_sidecar_bwrap_test PROPERTIES TIMEOUT 20)
                    endif()
                endif()
                Python3_add_library(_pal_plugin_manager MODULE live/plugin_manager_module.cpp)
                target_link_libraries(_pal_plugin_manager PRIVATE pal_native_libuv)
                target_include_directories(_pal_plugin_manager PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/config ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                Python3_add_library(_pal_checklist MODULE live/checklist_module.cpp)
                target_link_libraries(_pal_checklist PRIVATE pal_native_checklist_owner)
                target_include_directories(_pal_checklist PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                Python3_add_library(_pal_execution_logical MODULE live/execution_logical_module.cpp)
                target_link_libraries(_pal_execution_logical PRIVATE pal_native_libuv)
                target_include_directories(_pal_execution_logical PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/execution ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                Python3_add_library(_pal_execution_process MODULE live/execution_process_module.cpp)
                target_link_libraries(_pal_execution_process PRIVATE pal_native_libuv)
                target_include_directories(_pal_execution_process PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/execution ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                Python3_add_library(_pal_dreaming MODULE live/dreaming_module.cpp)
                target_link_libraries(_pal_dreaming PRIVATE ${CMAKE_DL_LIBS})
                add_library(dreaming MODULE plugins/dreaming.cpp)
                set_target_properties(dreaming PROPERTIES PREFIX "" SUFFIX ".so" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
                target_compile_definitions(dreaming PRIVATE JSON_NOEXCEPTION)
                target_compile_options(dreaming PRIVATE -fno-exceptions $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)
                target_include_directories(dreaming PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
                target_link_libraries(dreaming PRIVATE nlohmann_json::nlohmann_json OpenSSL::Crypto SQLite::SQLite3)
                add_dependencies(_pal_dreaming dreaming)
                target_link_libraries(_pal_execution_approval PRIVATE OpenSSL::Crypto)
                target_include_directories(_pal_execution_approval PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/control ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
                target_include_directories(_pal_artifact_metadata PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/artifact ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
                target_link_libraries(_pal_bunshin_guards PRIVATE pal_native_runtime_key)
                foreach(image IN ITEMS _pal_bunshin_guards _pal_artifact_metadata _pal_execution_approval _pal_execution_logical _pal_execution_process _pal_checklist _pal_plugin_manager _pal_dreaming)
                    target_include_directories(${image} PRIVATE ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
                        ${CMAKE_CURRENT_SOURCE_DIR}/live ${CMAKE_CURRENT_SOURCE_DIR}/include)
                    target_compile_definitions(${image} PRIVATE JSON_NOEXCEPTION)
                    target_link_libraries(${image} PRIVATE pal_native_ir SQLite::SQLite3)
                    if(PAL_NATIVE_MODEL_NOEXCEPT)
                        target_link_libraries(${image} PRIVATE pal_native_model_compile_mode)
                    endif()
                    set_target_properties(${image} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
                    if(APPLE)
                        set_target_properties(${image} PROPERTIES INSTALL_RPATH "@loader_path")
                    elseif(UNIX)
                        set_target_properties(${image} PROPERTIES INSTALL_RPATH "$ORIGIN")
                    endif()
                endforeach()
                add_library(pal_native_python_human_queue STATIC bootstrap/python_human_queue.cpp bootstrap/tool_declarations.cpp)
                set_target_properties(pal_native_python_human_queue PROPERTIES POSITION_INDEPENDENT_CODE ON
                    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
                target_include_directories(pal_native_python_human_queue PUBLIC ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
                    ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include
                    ${CMAKE_CURRENT_SOURCE_DIR}/channel ${CMAKE_CURRENT_SOURCE_DIR}/identity ${CMAKE_CURRENT_SOURCE_DIR}/persistence
                    ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/prompt)
                target_compile_definitions(pal_native_python_human_queue PUBLIC JSON_NOEXCEPTION)
                target_link_libraries(pal_native_python_human_queue PUBLIC Python3::Python nlohmann_json::nlohmann_json SQLite::SQLite3 ${CMAKE_DL_LIBS})
                set(PAL_SEARCH_CASE "${CMAKE_CURRENT_BINARY_DIR}/generated/search_case.inc")
                add_custom_command(OUTPUT "${PAL_SEARCH_CASE}"
                    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/plugins/generate_search_case.py" "${PAL_SEARCH_CASE}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/native/plugins/generate_search_case.py" "${Python3_EXECUTABLE}" VERBATIM)
                execute_process(COMMAND "${Python3_EXECUTABLE}" -I -c
                    "from pathlib import Path; import sqlite_vec; print(next(p for p in Path(sqlite_vec.__file__).parent.glob('vec0.*') if p.suffix in ('.so','.dylib')))"
                    OUTPUT_VARIABLE PAL_VEC_EXTENSION OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
                add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/vec0.so"
                    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PAL_VEC_EXTENSION}" "${CMAKE_CURRENT_BINARY_DIR}/vec0.so"
                    DEPENDS "${PAL_VEC_EXTENSION}" VERBATIM)
                add_custom_target(pal_vec_extension DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/vec0.so")
                add_library(sqlite_vec_l3 MODULE plugins/sqlite_vec_l3.cpp "${PAL_SEARCH_CASE}")
                add_dependencies(sqlite_vec_l3 pal_vec_extension)
                add_dependencies(dreaming pal_vec_extension)
                target_sources(dreaming PRIVATE "${PAL_SEARCH_CASE}")
                target_include_directories(dreaming PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_BINARY_DIR}/generated)
                target_link_libraries(dreaming PRIVATE pal_native_http pal_native_legacy_display pal_native_ir ${CMAKE_DL_LIBS})
                if(APPLE)
                    set_target_properties(dreaming PROPERTIES INSTALL_RPATH "@loader_path")
                else()
                    set_target_properties(dreaming PROPERTIES INSTALL_RPATH "$ORIGIN")
                    target_link_options(dreaming PRIVATE "LINKER:-z,defs")
                endif()
                set_target_properties(sqlite_vec_l3 PROPERTIES PREFIX "" SUFFIX ".so" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
                target_include_directories(sqlite_vec_l3 PRIVATE ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
                    ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/persistence ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_BINARY_DIR}/generated)
                target_compile_definitions(sqlite_vec_l3 PRIVATE JSON_NOEXCEPTION)
                target_compile_options(sqlite_vec_l3 PRIVATE -fno-exceptions $<$<CXX_COMPILER_ID:GNU>:-fno-gnu-unique>)
                target_link_libraries(sqlite_vec_l3 PRIVATE pal_native_legacy_display SQLite::SQLite3 OpenSSL::Crypto nlohmann_json::nlohmann_json ${CMAKE_DL_LIBS})
                add_library(pal_native_python_channel_image MODULE bootstrap/python_human_queue_image.cpp)
                target_link_libraries(pal_native_python_channel_image PRIVATE pal_native_python_human_queue)
                # The Portal language backend reports checked conversion failures.
                if(PAL_NATIVE_MODEL_NOEXCEPT)
                    target_link_libraries(pal_native_python_human_queue PRIVATE pal_native_model_compile_mode)
                    target_link_libraries(pal_native_python_channel_image PRIVATE pal_native_model_compile_mode)
                endif()
                set_target_properties(pal_native_python_channel_image PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

                if(PAL_NATIVE_BUILD_TESTS)
                    add_library(native_physical_language_bad_abi MODULE
                        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/physical_language_bad_abi.cpp)
                    target_include_directories(native_physical_language_bad_abi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap)
                    target_link_libraries(native_physical_language_bad_abi PRIVATE Python3::Python pal_native_local_channel pal_native_model_compile_mode)
                    add_executable(native_python_channel_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/python_channel_driver.cpp)
                    target_compile_options(native_python_channel_driver PRIVATE -fno-exceptions)
                    target_link_libraries(native_python_channel_driver PRIVATE pal_native_http pal_native_python_human_queue pal_native_resident_bootstrap Python3::Python)
                    target_compile_definitions(native_python_channel_driver PRIVATE JSON_NOEXCEPTION PAL_NATIVE_PYTHON_EXECUTABLE="${Python3_EXECUTABLE}")
                    target_include_directories(native_python_channel_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap "${CMAKE_CURRENT_BINARY_DIR}/generated")
                    add_dependencies(native_python_channel_driver sqlite_vec_l3 ${PAL_NATIVE_BUNDLE_IMAGES} native_physical_language_bad_abi)
                endif()
            endif()
            if(PAL_NATIVE_BUILD_TESTS)
                add_executable(native_memory_swap_lane_driver
                    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_swap_lane_driver.cpp)
                target_link_libraries(native_memory_swap_lane_driver PRIVATE pal_native_resident_bootstrap pal_native_model_compile_mode
                    pal_native_libuv SQLite::SQLite3 OpenSSL::Crypto)
                target_include_directories(native_memory_swap_lane_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap
                    ${CMAKE_CURRENT_SOURCE_DIR}/config ${CMAKE_CURRENT_SOURCE_DIR}/history "${CMAKE_CURRENT_BINARY_DIR}/generated"
                    ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR} ${PAL_NATIVE_FF_INCLUDE_DIR})
                target_compile_options(native_memory_swap_lane_driver PRIVATE -UNDEBUG -fno-exceptions)
                add_test(NAME native_memory_swap_lane_test COMMAND native_memory_swap_lane_driver)
                add_executable(native_package_job_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/package_job_driver.cpp)
                target_link_libraries(native_package_job_driver PRIVATE pal_native_resident_bootstrap pal_native_model_compile_mode pal_native_libuv)
                target_include_directories(native_package_job_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/config ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                target_compile_options(native_package_job_driver PRIVATE -UNDEBUG -fno-exceptions)
                add_test(NAME native_package_job_test COMMAND native_package_job_driver)
                add_executable(native_resident_bootstrap_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/resident_bootstrap_driver.cpp)
                target_link_libraries(native_resident_bootstrap_driver PRIVATE pal_native_resident_bootstrap pal_native_model_compile_mode)
                target_include_directories(native_resident_bootstrap_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bootstrap
                    ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
                add_dependencies(native_resident_bootstrap_driver ${PAL_NATIVE_BUNDLE_IMAGES})
            endif()
        endif()
        if(TARGET pal-native)
            target_sources(pal-native PRIVATE bootstrap/dialogue_main.cpp)
            target_compile_definitions(pal-native PRIVATE PAL_NATIVE_DIALOGUE=1)
            if(TARGET pal_native_resident_bootstrap)
                target_compile_definitions(pal-native PRIVATE PAL_NATIVE_COMMON_TEXT=1)
                target_link_libraries(pal-native PRIVATE pal_native_resident_bootstrap)
                if(TARGET pal_native_python_channel_image)
                    target_sources(pal-native PRIVATE bootstrap/physical_language_loader.cpp bootstrap/tools_eval.cpp)
                    target_link_libraries(pal-native PRIVATE pal_native_http)
                    target_compile_definitions(pal-native PRIVATE PAL_NATIVE_PHYSICAL_LANGUAGE=1
                        PAL_NATIVE_PHYSICAL_LANGUAGE_FILENAME="$<TARGET_FILE_NAME:pal_native_python_channel_image>")
                    add_dependencies(pal-native pal_native_python_channel_image)
                    if(TARGET pal_native_curl)
                        target_sources(pal-native PRIVATE bootstrap/embedding_cli.cpp)
                        target_include_directories(pal-native PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
                        target_compile_definitions(pal-native PRIVATE PAL_NATIVE_EMBEDDING_MIGRATE=1)
                    endif()
                endif()
            endif()
            target_link_libraries(pal-native PRIVATE pal_native_local_channel pal_native_dialogue_presentation pal_native_model_compile_mode OpenSSL::Crypto pal_native_libuv)
        endif()
    endif()
    if(PAL_NATIVE_BUILD_LIVE)
        target_compile_definitions(_pal_native_resident PRIVATE PAL_NATIVE_MODEL_SERVICE=1)
        if(PAL_NATIVE_MODEL_NOEXCEPT)
            target_compile_definitions(_pal_native_resident PRIVATE PAL_NATIVE_MODEL_HOST_NOEXCEPT=1)
        endif()
        target_include_directories(_pal_native_resident PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)
        target_link_libraries(_pal_native_resident PRIVATE pal_native_model_host)
        # The Portal extension and all dynamically mounted shapes must
        # belong to one current build, including targeted extension builds.
        add_dependencies(_pal_native_resident pal_model_default_assembly pal_model_common_strategies pal_model_deepseek_assembly pal_model_gemini_assembly pal_model_chatgpt_assembly
            pal_model_openai_response pal_model_openai_completion pal_model_anthropic_messages pal_model_gemini_interactions)
        if(PAL_NATIVE_BUILD_TESTS)
            # Test images are paired with the host but never installed with it.
            add_custom_target(pal-native-portal-fixtures DEPENDS
                _pal_native_resident native_archive_calendar_driver
                pal_model_fixture_cache_assembly pal_model_fixture_opaque_assembly
                pal_model_fixture_paid_assembly pal_model_fixture_strategy)
        endif()
    endif()
    if(PAL_NATIVE_BUILD_TESTS)
        add_executable(native_model_settings_store_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_settings_store_driver.cpp)
        target_sources(native_model_settings_store_driver PRIVATE model/request_policy.cpp)
        target_include_directories(native_model_settings_store_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/include ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_model_settings_store_driver PRIVATE SQLite::SQLite3)
        if(PAL_NATIVE_FF_INCLUDE_DIR AND PAL_NATIVE_LEASE_INCLUDE_DIR AND PAL_NATIVE_LIBUV_LIBRARY)
            target_include_directories(native_model_settings_store_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_link_libraries(native_model_settings_store_driver PRIVATE pal_native_libuv pthread)
            target_compile_definitions(native_model_settings_store_driver PRIVATE PAL_NATIVE_ROLE_SETTINGS_LANE=1)
        endif()

        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_model_settings_store_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_model_settings_store_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_model_settings_store_test COMMAND native_model_settings_store_driver)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(native_role_semantic_receipt_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/role_semantic_receipt_driver.cpp)
            target_include_directories(native_role_semantic_receipt_driver PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_role_semantic_receipt_driver PRIVATE -UNDEBUG -fno-exceptions)
            target_compile_definitions(native_role_semantic_receipt_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
            target_link_libraries(native_role_semantic_receipt_driver PRIVATE pthread OpenSSL::Crypto)
            add_test(NAME native_role_semantic_receipt_test COMMAND native_role_semantic_receipt_driver)
        endif()

        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
            add_executable(native_memory_fence_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_fence_driver.cpp)
            target_include_directories(native_memory_fence_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
            target_compile_options(native_memory_fence_driver PRIVATE -fno-exceptions)
            target_link_libraries(native_memory_fence_driver PRIVATE SQLite::SQLite3)
            add_executable(native_memory_catalogue_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_catalogue_driver.cpp)
            target_include_directories(native_memory_catalogue_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_compile_options(native_memory_catalogue_driver PRIVATE -fno-exceptions)
            target_link_libraries(native_memory_catalogue_driver PRIVATE SQLite::SQLite3)
            add_executable(native_memory_generation_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_generation_driver.cpp)
            target_include_directories(native_memory_generation_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_compile_options(native_memory_generation_driver PRIVATE -fno-exceptions)
            target_link_libraries(native_memory_generation_driver PRIVATE SQLite::SQLite3)
            add_executable(native_memory_catalogue_metadata_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_catalogue_metadata_driver.cpp)
            target_include_directories(native_memory_catalogue_metadata_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_compile_options(native_memory_catalogue_metadata_driver PRIVATE -fno-exceptions)
            target_link_libraries(native_memory_catalogue_metadata_driver PRIVATE SQLite::SQLite3)
            add_executable(native_memory_swap_store_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_swap_store_driver.cpp)
            target_include_directories(native_memory_swap_store_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history "${CMAKE_CURRENT_BINARY_DIR}/generated" ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_memory_swap_store_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_memory_swap_store_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_memory_swap_store_driver PRIVATE SQLite::SQLite3 nlohmann_json::nlohmann_json)
            add_executable(native_memory_swap_precommit_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/memory_swap_precommit_driver.cpp)
            target_include_directories(native_memory_swap_precommit_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history "${CMAKE_CURRENT_BINARY_DIR}/generated" ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_compile_options(native_memory_swap_precommit_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_memory_swap_precommit_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_memory_swap_precommit_driver PRIVATE SQLite::SQLite3 nlohmann_json::nlohmann_json OpenSSL::Crypto)

            add_executable(native_generation_data_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/generation_data_driver.cpp)
            target_include_directories(native_generation_data_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
            target_compile_options(native_generation_data_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_generation_data_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_generation_data_driver PRIVATE SQLite::SQLite3 OpenSSL::Crypto nlohmann_json::nlohmann_json)
            add_executable(native_revision_archive_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/revision_archive_driver.cpp)
            target_include_directories(native_revision_archive_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history "${CMAKE_CURRENT_BINARY_DIR}/generated" ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
            target_compile_options(native_revision_archive_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_revision_archive_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_revision_archive_driver PRIVATE pal_native_ir SQLite::SQLite3 OpenSSL::Crypto nlohmann_json::nlohmann_json)
            add_executable(native_generation_reindex_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/generation_reindex_driver.cpp)
            target_include_directories(native_generation_reindex_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history ${CMAKE_CURRENT_SOURCE_DIR}/persistence "${CMAKE_CURRENT_BINARY_DIR}/generated" ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_generation_reindex_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_generation_reindex_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_generation_reindex_driver PRIVATE pal_native_ir SQLite::SQLite3 OpenSSL::Crypto nlohmann_json::nlohmann_json)
            add_executable(native_generation_retention_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/generation_retention_driver.cpp)
            target_include_directories(native_generation_retention_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history "${CMAKE_CURRENT_BINARY_DIR}/generated" ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_generation_retention_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_generation_retention_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_generation_retention_driver PRIVATE SQLite::SQLite3 OpenSSL::Crypto nlohmann_json::nlohmann_json)
            add_executable(native_generation_lifecycle_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/generation_lifecycle_driver.cpp)
            target_include_directories(native_generation_lifecycle_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/history "${CMAKE_CURRENT_BINARY_DIR}/generated" ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
            target_compile_options(native_generation_lifecycle_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_generation_lifecycle_driver PRIVATE JSON_NOEXCEPTION)
            target_link_libraries(native_generation_lifecycle_driver PRIVATE SQLite::SQLite3 OpenSSL::Crypto nlohmann_json::nlohmann_json)





        endif()
        add_executable(native_model_usage_ledger_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_usage_ledger_driver.cpp)
        target_include_directories(native_model_usage_ledger_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/include)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_model_usage_ledger_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_model_usage_ledger_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1)
        endif()
        add_test(NAME native_model_usage_ledger_test COMMAND native_model_usage_ledger_driver)
        add_executable(native_model_catalogue_view_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_catalogue_view_driver.cpp)
        target_include_directories(native_model_catalogue_view_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)
        target_link_libraries(native_model_catalogue_view_driver PRIVATE pal_native_ir)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_model_catalogue_view_driver PRIVATE -fno-exceptions)
            target_compile_definitions(native_model_catalogue_view_driver PRIVATE PAL_NATIVE_REQUIRE_NO_EXCEPTIONS=1 JSON_NOEXCEPTION)
        endif()
        add_test(NAME native_model_catalogue_view_test COMMAND native_model_catalogue_view_driver)
    endif()
endif()

if(PAL_NATIVE_BUILD_IR AND PAL_NATIVE_BUILD_HTTP AND PAL_NATIVE_BUILD_TESTS)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        add_executable(native_secret_file_lane_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/secret_file_lane_driver.cpp)
        target_include_directories(native_secret_file_lane_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/security
            ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_secret_file_lane_driver PRIVATE pal_native_model_registry pal_native_libuv pthread)
        add_test(NAME native_secret_file_lane_test COMMAND native_secret_file_lane_driver)
        add_executable(native_subscription_access_runtime_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/subscription_access_runtime_driver.cpp)
        target_include_directories(native_subscription_access_runtime_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/security
            ${CMAKE_CURRENT_SOURCE_DIR}/model ${CMAKE_CURRENT_SOURCE_DIR}/model/assembly/chatgpt
            ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR})
        target_link_libraries(native_subscription_access_runtime_driver PRIVATE pal_native_model_registry pal_native_libuv pthread)
    endif()
    add_executable(native_model_socket_owner_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_socket_owner_driver.cpp)
    target_include_directories(native_model_socket_owner_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_model_socket_owner_driver PRIVATE pal_native_model_registry pal_native_http pthread)
    add_test(NAME native_model_socket_owner_test COMMAND native_model_socket_owner_driver cancel)
    find_package(SQLite3 3.24 REQUIRED)
    add_executable(native_recovery_claim_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/recovery_claim_driver.cpp)
    target_include_directories(native_recovery_claim_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)
    target_link_libraries(native_recovery_claim_driver PRIVATE pal_native_model_registry pal_native_libuv pthread)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(native_recovery_claim_driver PRIVATE pal_native_model_compile_mode)
    endif()
    add_test(NAME native_recovery_claim_test COMMAND native_recovery_claim_driver)
    add_executable(native_model_host_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_host_driver.cpp)
    # These images are loaded with dlopen. Link dependencies alone cannot
    # keep their invocation ABI in sync with a focused driver rebuild.
    if(TARGET pal_model_fixture_opaque_assembly)
        add_dependencies(native_model_host_driver pal_model_fixture_opaque_assembly pal_model_fixture_paid_assembly
            pal_model_fixture_cache_assembly pal_model_fixture_strategy)
    endif()
    target_include_directories(native_model_host_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)
    target_link_libraries(native_model_host_driver PRIVATE pal_native_model_host pal_native_libuv)
    if(PAL_NATIVE_MODEL_NOEXCEPT)
        target_link_libraries(native_model_host_driver PRIVATE pal_native_model_compile_mode)
    endif()
    if(TARGET pal_native_cold_restore AND PAL_NATIVE_MODEL_NOEXCEPT)
        add_executable(native_prompt_model_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/prompt_model_driver.cpp)
        target_link_libraries(native_prompt_model_driver PRIVATE pal_native_cold_restore pal_native_prompt_owner pal_native_model_host
            pal_native_model_compile_mode OpenSSL::Crypto pal_native_libuv)
        add_test(NAME native_prompt_epoch_test COMMAND native_prompt_model_driver --epoch-only)
        add_test(NAME native_switch_continuity_test COMMAND native_prompt_model_driver --switch-continuity)
        add_test(NAME native_borrowed_continuity_test COMMAND native_prompt_model_driver --borrowed-continuity)
        add_test(NAME native_ordinary_continuity_test COMMAND native_prompt_model_driver --ordinary-continuity)
        add_test(NAME native_legacy_model_continuity_test COMMAND native_prompt_model_driver --legacy-model-continuity)
    endif()
    if(TARGET pal_native_dialogue)
        add_executable(native_dialogue_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/dialogue_driver.cpp)
        target_include_directories(native_dialogue_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/model)
        target_link_libraries(native_dialogue_driver PRIVATE pal_native_human_session pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3 pal_native_libuv)
        if(TARGET pal_native_resident_owner)
            target_compile_definitions(native_dialogue_driver PRIVATE PAL_NATIVE_TEST_TEXT_EFFECTS=1)
            if(TARGET pal_native_python_human_queue)
                add_executable(native_text_portal_driver
                    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/dialogue_driver.cpp)
                target_include_directories(native_text_portal_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${CMAKE_CURRENT_SOURCE_DIR}/model)
                target_compile_definitions(native_text_portal_driver PRIVATE PAL_NATIVE_TEST_TEXT_EFFECTS=1 PAL_NATIVE_TEST_TEXT_PORTAL=1)
                target_link_libraries(native_text_portal_driver PRIVATE pal_native_python_human_queue pal_native_human_session
                    pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3 pal_native_libuv)
                add_dependencies(native_text_portal_driver pal_model_fixture_opaque_assembly pal_model_openai_completion)
            endif()
        endif()
        add_dependencies(native_dialogue_driver pal_model_fixture_opaque_assembly)
        add_test(NAME native_dialogue_active_restore_test COMMAND native_dialogue_driver --active-restore)
        add_test(NAME native_dialogue_passive_module_restore_test COMMAND native_dialogue_driver --passive-module-restore)
        add_test(NAME native_dialogue_passive_execution_clock_test COMMAND native_dialogue_driver --passive-execution-clock)
        add_executable(native_personal_semantics_driver
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/personal_semantics_driver.cpp)
        target_link_libraries(native_personal_semantics_driver PRIVATE pal_native_dialogue pal_native_model_compile_mode OpenSSL::Crypto SQLite::SQLite3)
        add_test(NAME native_personal_semantics_test COMMAND native_personal_semantics_driver)
        if(TARGET pal_native_resident_owner)
            add_executable(native_dialogue_tool_loop_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/dialogue_tool_loop_driver.cpp)
            target_include_directories(native_dialogue_tool_loop_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${PAL_NATIVE_FF_INCLUDE_DIR})
            target_link_libraries(native_dialogue_tool_loop_driver PRIVATE SQLite::SQLite3 pal_native_dialogue pal_native_model_compile_mode OpenSSL::Crypto pal_native_libuv pthread)
            add_dependencies(native_dialogue_tool_loop_driver pal_model_openai_completion pal_model_default_assembly pal_model_common_strategies)
            add_test(NAME native_dialogue_tool_loop_test COMMAND native_dialogue_tool_loop_driver $<TARGET_FILE_DIR:pal_model_openai_completion>)
            add_executable(native_tool_execution_driver
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/native_tool_execution_driver.cpp)
            target_include_directories(native_tool_execution_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/execution ${PAL_NATIVE_FF_INCLUDE_DIR})
            target_link_libraries(native_tool_execution_driver PRIVATE SQLite::SQLite3 pal_native_dialogue pal_native_model_compile_mode OpenSSL::Crypto pal_native_libuv pthread)
            add_dependencies(native_tool_execution_driver pal_model_openai_completion pal_model_openai_response pal_model_anthropic_messages
                pal_model_gemini_interactions pal_model_default_assembly pal_model_common_strategies)
            add_test(NAME native_tool_execution_test COMMAND native_tool_execution_driver $<TARGET_FILE_DIR:pal_model_openai_completion>)
        endif()
    endif()
    add_test(NAME native_model_host_delay_test COMMAND native_model_host_driver --delay)
    add_test(NAME native_model_host_async_abandon_test COMMAND native_model_host_driver --async-abandon)
    add_test(NAME native_model_host_bound_access_refusal_test COMMAND native_model_host_driver --bound-access-refusal)
    set_tests_properties(native_model_host_async_abandon_test PROPERTIES
        PASS_REGULAR_EXPRESSION "abandoned native operation receipt after producer join")
    add_executable(native_model_service_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_service_driver.cpp)
    target_include_directories(native_model_service_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_model_service_driver PRIVATE pal_native_model_registry pal_native_http pthread)
    add_executable(native_model_count_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_count_driver.cpp)
    target_include_directories(native_model_count_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_model_count_driver PRIVATE pal_native_model_registry pal_native_http pthread)
    add_executable(native_model_tool_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_tool_driver.cpp)
    target_include_directories(native_model_tool_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_model_tool_driver PRIVATE pal_native_model_registry pal_native_http pthread)
    add_executable(native_model_auxiliary_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_auxiliary_driver.cpp)
    target_include_directories(native_model_auxiliary_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_model_auxiliary_driver PRIVATE pal_native_model_registry pal_native_http pthread)
    add_executable(native_model_projection_driver ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/model_projection_driver.cpp)
    target_include_directories(native_model_projection_driver PRIVATE ${PAL_NATIVE_FF_INCLUDE_DIR})
    target_link_libraries(native_model_projection_driver PRIVATE pal_native_model_registry pal_native_http pthread)
    # The driver loads the selected shape, assembly and strategy at runtime.
    add_dependencies(native_model_projection_driver pal_native_shapes pal_model_default_assembly
        pal_model_deepseek_assembly pal_model_common_strategies)
    if(TARGET pal_native_manifest)
        add_library(native_closed_wire_test_common OBJECT
            persistence/memory_checkpoint_metadata.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/closed_wire_checkpoint_driver.cpp)
        target_include_directories(native_closed_wire_test_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/persistence
            ${CMAKE_CURRENT_SOURCE_DIR}/model ${PAL_NATIVE_PORTAL_INCLUDE_DIR}
            ${PAL_NATIVE_FF_INCLUDE_DIR} ${PAL_NATIVE_JACQUARD_INCLUDE_DIR} ${PAL_NATIVE_LEASE_INCLUDE_DIR})
        target_link_libraries(native_closed_wire_test_common PUBLIC pal_native_archive_redaction pal_native_model_registry pal_native_http
            pal_native_manifest OpenSSL::Crypto pthread)
        if(PAL_NATIVE_MODEL_NOEXCEPT AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(native_closed_wire_test_common PUBLIC -fno-exceptions)
            target_compile_definitions(native_closed_wire_test_common PUBLIC JSON_NOEXCEPTION)
        endif()
        add_custom_target(native_closed_wire_probes)
        foreach(shape IN ITEMS openai_response openai_completion gemini_interactions anthropic_messages)
            if(shape STREQUAL "openai_response")
                set(probe native_closed_wire_checkpoint_driver)
            else()
                set(probe native_closed_wire_${shape}_driver)
            endif()
            add_executable(${probe} ${CMAKE_CURRENT_SOURCE_DIR}/../tests/isolated_demo/developer/closed_wire_encoder.cpp)
            target_link_libraries(${probe} PRIVATE native_closed_wire_test_common)
            target_compile_definitions(${probe} PRIVATE PAL_PROBE_${shape}=1)
            add_dependencies(${probe} pal_model_${shape})
            add_dependencies(native_closed_wire_probes ${probe})
        endforeach()
    endif()
endif()

# Explicit, relocatable native entry bundle. This component is not part of a
# default install, Python wheel, service installation or runtime activation.
# All native images and runtime libraries come from this one build graph.
if(TARGET pal-native)
    set(PAL_NATIVE_BOOTSTRAP_LIBDIR "lib/pal-native")
    set(PAL_NATIVE_BOOTSTRAP_BINDIR "bin")
    add_custom_target(pal-native-bundle DEPENDS pal-native)
    find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)
    add_custom_target(pal-tool-contracts COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/check_tool_scheduling.py" VERBATIM)
    add_dependencies(pal-native-bundle pal-tool-contracts)
    if(APPLE)
        set_target_properties(pal-native PROPERTIES INSTALL_RPATH "@loader_path/../${PAL_NATIVE_BOOTSTRAP_LIBDIR}")
    elseif(UNIX)
        set_target_properties(pal-native PROPERTIES INSTALL_RPATH "$ORIGIN/../${PAL_NATIVE_BOOTSTRAP_LIBDIR}")
    endif()
    install(TARGETS pal-native
        RUNTIME DESTINATION "${PAL_NATIVE_BOOTSTRAP_BINDIR}" COMPONENT NativeBootstrap EXCLUDE_FROM_ALL)
    if(TARGET pal_native_cold_restore)
        install(TARGETS pal_native_ir
            LIBRARY DESTINATION "${PAL_NATIVE_BOOTSTRAP_LIBDIR}" COMPONENT NativeBootstrap EXCLUDE_FROM_ALL)
    endif()
    set(PAL_NATIVE_BUNDLE_DIALOGUE OFF)
    set(PAL_NATIVE_BUNDLE_COMMON OFF)
    if(TARGET pal_native_human_session)
        set(PAL_NATIVE_BUNDLE_DIALOGUE ON)
        if(TARGET pal_native_resident_owner)
            set(PAL_NATIVE_BUNDLE_COMMON ON)
        endif()
        # The rich executable advertises no-manifest startup, so its
        # build target must carry the entire same authoritative image
        # roster used by the embedded registry and component install.
        add_dependencies(pal-native ${PAL_NATIVE_BUNDLE_IMAGES})
        install(TARGETS pal_native_model_host ${PAL_NATIVE_BUNDLE_IMAGES}
            LIBRARY DESTINATION "${PAL_NATIVE_BOOTSTRAP_LIBDIR}" COMPONENT NativeBootstrap EXCLUDE_FROM_ALL)
    endif()
    if(TARGET pal_native_python_channel_image)
        add_dependencies(pal-native sqlite_vec_l3 _pal_bunshin_guards _pal_artifact_metadata _pal_execution_approval _pal_execution_logical _pal_execution_process _pal_checklist _pal_plugin_manager _pal_sidecar _pal_dreaming)
        install(FILES "${CMAKE_CURRENT_BINARY_DIR}/vec0.so" DESTINATION "${PAL_NATIVE_BOOTSTRAP_LIBDIR}"
            COMPONENT NativeBootstrap EXCLUDE_FROM_ALL)
        install(TARGETS pal_native_python_channel_image sqlite_vec_l3 _pal_bunshin_guards _pal_artifact_metadata _pal_execution_approval _pal_execution_logical _pal_execution_process _pal_checklist _pal_plugin_manager _pal_sidecar _pal_dreaming dreaming
            LIBRARY DESTINATION "${PAL_NATIVE_BOOTSTRAP_LIBDIR}" COMPONENT NativeBootstrap EXCLUDE_FROM_ALL)
    endif()
    if(PAL_NATIVE_BUILD_TESTS)
        add_test(NAME native_bootstrap_bundle_test
            COMMAND "${CMAKE_COMMAND}" "-DPAL_BINARY_DIR=${CMAKE_BINARY_DIR}"
                "-DPAL_CONFIG=$<CONFIG>" "-DPAL_DIALOGUE=${PAL_NATIVE_BUNDLE_DIALOGUE}"
                "-DPAL_COMMON_RESIDENT=${PAL_NATIVE_BUNDLE_COMMON}"
                "-DPAL_MODULE_SUFFIX=${CMAKE_SHARED_MODULE_SUFFIX}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap/check_bundle_test.cmake")
    endif()
endif()


# Both SDK entry points and native admission consume the same port contract.
if(TARGET pal_native_plugin_roster)
    set(OBSERVER_CONTRACT "${CMAKE_CURRENT_SOURCE_DIR}/../python/pal/plugins/observer_v1.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OBSERVER_CONTRACT}")
    file(READ "${OBSERVER_CONTRACT}" OBSERVER_SPEC)
    string(JSON OBSERVER_INTERFACE GET "${OBSERVER_SPEC}" interface)
    string(JSON OBSERVER_PORT GET "${OBSERVER_SPEC}" renderer port)
    string(JSON OBSERVER_PROVIDER GET "${OBSERVER_SPEC}" renderer provider)
    configure_file(plugins/observer_v1.hpp.in generated/pal_observer_v1.hpp @ONLY)
    foreach(owner IN ITEMS pal_native_plugin_roster pal_native_dialogue pal_native_resident_bootstrap pal-native native_sidecar_driver)
        if(TARGET ${owner})
            target_include_directories(${owner} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
        endif()
    endforeach()
endif()
