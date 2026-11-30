cmake_minimum_required(VERSION 3.25)
project(pal_native_core LANGUAGES CXX)

# Opt-in, offline, isolated experiment project. Nothing here is part of the Pal
# Python build, packaging, deployment or entrypoint; configuring this directory is
# the only opt-in. No download happens at configure or build time.

option(PAL_NATIVE_BUILD_APP
    "Build the pal-native-demo executable (needs the pinned dependency sources and libraries)" ON)
option(PAL_NATIVE_BUILD_TESTS "Build the isolated_demo developer tests" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra")

# Revisions this project was verified against. Documented here instead of fetched, so
# a mismatch is a visible input blocker rather than a silent substitution.
set(PAL_NATIVE_FLUX_FOUNDRY_PIN "af454029d77a6d641652cd74674b91b0e5cfc326" CACHE STRING
    "Flux Foundry revision providing the bounded FF loop and libuv bindings")
set(PAL_NATIVE_JACQUARD_PIN "d5296bb0dff255f929968d741efe7b69e44f3f0c" CACHE STRING
    "Jacquard revision providing the generated production DSL")
set(PAL_NATIVE_PORTAL_PIN "7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0" CACHE STRING
    "Portal revision providing CPython embedding and the asyncio bridge")
set(PAL_NATIVE_PAL_REFERENCE_COMMIT "8ad7788cc32a2d95431adbfe3dedd9a1ac89ac00" CACHE STRING
    "Pal reference tree whose Python environment provides the effect implementations")

# Explicit local source overrides for the pinned projects. Each value must point at an
# already built/checked-out local source tree; the experiment never resolves these
# through the network.
set(PAL_NATIVE_FF_INCLUDE_DIR "" CACHE PATH "Flux Foundry public headers (<pin>/include)")
set(PAL_NATIVE_FF_LIBRARY "" CACHE FILEPATH "Flux Foundry library built from the pin")
set(PAL_NATIVE_JACQUARD_INCLUDE_DIR "" CACHE PATH "Jacquard generated DSL headers")
set(PAL_NATIVE_JACQUARD_LIBRARY "" CACHE FILEPATH "Jacquard generated DSL library")
set(PAL_NATIVE_PORTAL_INCLUDE_DIR "" CACHE PATH "Portal public headers")
set(PAL_NATIVE_PORTAL_LIBRARY "" CACHE FILEPATH "Portal CPython embedding library")
set(PAL_NATIVE_PYTHON_EXECUTABLE "" CACHE FILEPATH
    "Pal Python >=3.11 interpreter used by the separate reference adapter")

add_library(pal_native_demo_core STATIC
    demo/demo_input.cpp
    demo/evidence_compare.cpp
    demo/memory_metrics.cpp
    demo/report.cpp
    demo/run_plan.cpp
    demo/stale_receipts.cpp
    demo/supervisor.cpp)
target_include_directories(pal_native_demo_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/demo)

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

if(PAL_NATIVE_BUILD_APP)
    pal_native_require(PAL_NATIVE_FF_INCLUDE_DIR "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    pal_native_require(PAL_NATIVE_FF_LIBRARY "${PAL_NATIVE_FLUX_FOUNDRY_PIN}" "Flux Foundry")
    pal_native_require(PAL_NATIVE_JACQUARD_INCLUDE_DIR "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    pal_native_require(PAL_NATIVE_JACQUARD_LIBRARY "${PAL_NATIVE_JACQUARD_PIN}" "Jacquard")
    pal_native_require(PAL_NATIVE_PORTAL_INCLUDE_DIR "${PAL_NATIVE_PORTAL_PIN}" "Portal")
    pal_native_require(PAL_NATIVE_PORTAL_LIBRARY "${PAL_NATIVE_PORTAL_PIN}" "Portal")
    pal_native_require(PAL_NATIVE_PYTHON_EXECUTABLE "${PAL_NATIVE_PAL_REFERENCE_COMMIT}"
        "the Pal Python environment")

    find_library(PAL_NATIVE_LIBUV_LIBRARY uv)
    if(NOT PAL_NATIVE_LIBUV_LIBRARY)
        message(FATAL_ERROR
            "input blocker: libuv was not found. Install the pinned libuv used by Flux Foundry "
            "at ${PAL_NATIVE_FLUX_FOUNDRY_PIN} or set PAL_NATIVE_LIBUV_LIBRARY.")
    endif()

    # Compose every module of this experiment tree, including the driver translation
    # units that need the dependency implementations. The units this library already
    # provides, plus the CLI entry point, are filtered out so nothing is compiled twice;
    # a missing sibling implementation surfaces as an unresolved symbol instead of a
    # silently reduced experiment.
    file(GLOB_RECURSE PAL_NATIVE_MODULE_SOURCES CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
    list(FILTER PAL_NATIVE_MODULE_SOURCES EXCLUDE REGEX
        "/demo/(demo_input|evidence_compare|memory_metrics|report|run_plan|stale_receipts|supervisor|main)\\.cpp$")

    add_executable(pal-native-demo ${PAL_NATIVE_MODULE_SOURCES} demo/main.cpp)
    target_link_libraries(pal-native-demo PRIVATE
        pal_native_demo_core
        ${PAL_NATIVE_FF_LIBRARY}
        ${PAL_NATIVE_JACQUARD_LIBRARY}
        ${PAL_NATIVE_PORTAL_LIBRARY}
        ${PAL_NATIVE_LIBUV_LIBRARY}
        ${CMAKE_DL_LIBS}
        pthread)
    target_include_directories(pal-native-demo PRIVATE
        ${PAL_NATIVE_FF_INCLUDE_DIR}
        ${PAL_NATIVE_JACQUARD_INCLUDE_DIR}
        ${PAL_NATIVE_PORTAL_INCLUDE_DIR})
    target_compile_definitions(pal-native-demo PRIVATE
        PAL_NATIVE_PYTHON_EXECUTABLE="${PAL_NATIVE_PYTHON_EXECUTABLE}")
endif()

if(PAL_NATIVE_BUILD_TESTS)
    enable_testing()
    set(PAL_NATIVE_DEVELOPER_TEST_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/isolated_demo/developer)
    foreach(test IN ITEMS demo_input evidence_compare report run_plan supervisor memory_metrics stale_receipts)
        add_executable(native_${test}_test ${PAL_NATIVE_DEVELOPER_TEST_DIR}/${test}_test.cpp)
        target_include_directories(native_${test}_test PRIVATE ${PAL_NATIVE_DEVELOPER_TEST_DIR})
        target_link_libraries(native_${test}_test PRIVATE pal_native_demo_core)
        add_test(NAME native_${test}_test COMMAND native_${test}_test)
    endforeach()
endif()
