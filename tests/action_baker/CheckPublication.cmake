cmake_minimum_required(VERSION 3.25)

file(MAKE_DIRECTORY "${scratch}")
set(output "${scratch}/manifest café.json")
file(WRITE "${output}" "previous manifest\n")

execute_process(COMMAND "${reject}" --output "${output}"
    RESULT_VARIABLE rejected ERROR_VARIABLE diagnostic)
file(READ "${output}" previous)
if(rejected STREQUAL "0" OR NOT diagnostic MATCHES "Duplicate manifest action ID" OR
   NOT previous STREQUAL "previous manifest\n")
    message(FATAL_ERROR "Rejected inventory changed the existing output or lost its diagnostic: ${diagnostic}")
endif()

execute_process(COMMAND "${fixture}" --invalid "${output}"
    RESULT_VARIABLE bad_cli ERROR_VARIABLE usage)
file(READ "${output}" previous)
if(bad_cli STREQUAL "0" OR NOT usage MATCHES "Usage" OR NOT previous STREQUAL "previous manifest\n")
    message(FATAL_ERROR "The exporter accepted an invalid command line: ${usage}")
endif()

execute_process(COMMAND "${fixture}" --output "${output}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${expected}" "${output}"
    COMMAND_ERROR_IS_FATAL ANY)
file(READ "${output}" manifest)
string(JSON count LENGTH "${manifest}" actions)
if(NOT count EQUAL 4 OR manifest MATCHES "\r")
    message(FATAL_ERROR "The published file did not contain a valid LF-only fixture manifest")
endif()

set(blocked "${scratch}/existing-directory")
file(MAKE_DIRECTORY "${blocked}")
file(WRITE "${blocked}/sentinel" "untouched\n")
execute_process(COMMAND "${fixture}" --output "${blocked}"
    RESULT_VARIABLE io_failure ERROR_VARIABLE io_diagnostic)
file(READ "${blocked}/sentinel" sentinel)
if(io_failure STREQUAL "0" OR NOT io_diagnostic MATCHES "Could not publish" OR
   NOT sentinel STREQUAL "untouched\n")
    message(FATAL_ERROR "Output replacement failed to preserve the existing directory: ${io_diagnostic}")
endif()

file(GLOB staged "${scratch}/.parity-bake-*")
if(staged)
    message(FATAL_ERROR "ActionBaker left temporary output: ${staged}")
endif()
