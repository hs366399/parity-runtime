execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=PARITY_HEADLESS -- "${test_executable}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE diagnostics
)
if(expect_startup_failure)
    if(NOT result MATCHES "^[1-9][0-9]*$" OR NOT diagnostics MATCHES "Application smoke rejected startup")
        message(FATAL_ERROR "Expected a reported startup failure (${result})\n${output}\n${diagnostics}")
    endif()
elseif(NOT result STREQUAL "0" OR NOT output MATCHES "service started[\r\n]+Parity application tick ran[\r\n]+Parity application service stopped")
    message(FATAL_ERROR "Expected startup, a loop tick, and shutdown (${result})\n${output}\n${diagnostics}")
endif()
