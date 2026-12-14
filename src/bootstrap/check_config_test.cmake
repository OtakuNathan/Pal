# Exercise the actual executable with only private, inert TOML fixtures.
string(RANDOM LENGTH 12 ALPHABET "0123456789abcdef" suffix)
set(root "${TEST_ROOT}-${suffix}")
file(MAKE_DIRECTORY "${root}")
function(check exit_code pattern)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "PYTHONHOME=${root}/missing-python"
            "PYTHONPATH=${root}/missing-python"
            "${PAL_NATIVE_CLI}" ${ARGN}
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error)
    if(NOT result STREQUAL "${exit_code}" OR NOT "${output}${error}" MATCHES "${pattern}")
        message(FATAL_ERROR "config inspection: expected ${exit_code}/${pattern}; got ${result}: ${output}${error}")
    endif()
    if("${output}${error}" MATCHES "PRIVATE_FIXTURE_VALUE")
        message(FATAL_ERROR "configuration inspection disclosed authored text")
    endif()
endfunction()

check(0 "Usage: pal-native" --help)
check(0 "pal-native run --runtime-root" --help)
check(2 "Usage: pal-native" check-config)
check(2 "Usage: pal-native" run --runtime-root "${root}" --unknown-flag)
check(0 "config: missing" check-config --runtime-root "${root}")
file(GLOB entries "${root}/*")
if(entries)
    message(FATAL_ERROR "inspection created files in a pristine root")
endif()
check(1 "\"stage\":\"database\"" run --runtime-root "${root}")
file(WRITE "${root}/config.toml"
    "[read]\nmax_lines_to_read = 1234\n[memory]\nembedding_ollama_model_name = \"PRIVATE_FIXTURE_VALUE\"\n")
file(SHA256 "${root}/config.toml" hash)
check(0 "config: loaded" check-config --runtime-root "${root}/")
file(SHA256 "${root}/config.toml" after)
if(NOT hash STREQUAL after)
    message(FATAL_ERROR "inspection changed the configuration")
endif()
file(WRITE "${root}/config.toml"
    "[read]\nmax_lines_to_read = \"PRIVATE_FIXTURE_VALUE\"\n")
check(1 "field: read.max_lines_to_read \\(invalid_value\\)" check-config --runtime-root "${root}")
file(WRITE "${root}/config.toml" "[bad\nPRIVATE_FIXTURE_VALUE")
check(1 "config: malformed\nsyntax location: [0-9]+:[0-9]+" check-config --runtime-root "${root}")
file(REMOVE "${root}/config.toml")
file(MAKE_DIRECTORY "${root}/config.toml")
check(1 "config: unreadable" check-config --runtime-root "${root}")
file(REMOVE_RECURSE "${root}")
