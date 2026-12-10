if(NOT console_default)
    set(args --headless)
endif()
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=PARITY_HEADLESS -- "${example}" ${args}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE diagnostics
    OUTPUT_STRIP_TRAILING_WHITESPACE
    TIMEOUT 8)
if(NOT result STREQUAL "0" OR NOT output STREQUAL "Hello from Parity HelloWorld (headless)" OR
        NOT diagnostics STREQUAL "")
    message(FATAL_ERROR "Expected the headless greeting and clean exit (${result})\n${output}\n${diagnostics}")
endif()
