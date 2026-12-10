execute_process(
    COMMAND "${test_executable}" --static-teardown
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE diagnostics
)
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "Static registry fixture failed (${result})\n${output}\n${diagnostics}")
endif()
if(NOT diagnostics MATCHES "Initialized console before static registry teardown")
    message(FATAL_ERROR "Static registry fixture did not exercise the console\n${diagnostics}")
endif()

set(console_prefix "Parity: ")
if(allow_live_console)
    set(console_prefix "(Parity: |\\[Parity\\] \\[warning\\] )")
endif()
set(warning "${console_prefix}ObjectRegistry teardown with occupied slots: 1")
if(output MATCHES "expect-debug-warning")
    string(REGEX MATCHALL "${warning}(\r?\n|$)" warnings "${diagnostics}")
    list(LENGTH warnings warning_count)
    if(NOT warning_count EQUAL 1)
        message(FATAL_ERROR "Expected one static-teardown Debug warning\n${diagnostics}")
    endif()
elseif(NOT output MATCHES "expect-silent-teardown" OR diagnostics MATCHES "ObjectRegistry teardown")
    message(FATAL_ERROR "Expected silent Release registry teardown\n${output}\n${diagnostics}")
endif()
