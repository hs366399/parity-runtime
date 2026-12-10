cmake_minimum_required(VERSION 3.25)

set(required_version "22.1.3")
if(NOT EXISTS "${PARITY_CLANG_FORMAT_EXECUTABLE}")
    message(FATAL_ERROR
        "clang-format ${required_version} was not found. "
        "Configure with -DPARITY_CLANG_FORMAT_EXECUTABLE=<path-to-clang-format>.")
endif()

execute_process(
    COMMAND "${PARITY_CLANG_FORMAT_EXECUTABLE}" --version
    RESULT_VARIABLE version_result
    OUTPUT_VARIABLE version_output
    ERROR_VARIABLE version_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT version_result STREQUAL "0")
    message(FATAL_ERROR "Could not run clang-format --version (${version_result}): ${version_error}")
endif()
string(REGEX MATCH "clang-format version ([0-9]+\\.[0-9]+\\.[0-9]+)([ \t\r\n]|$)" version_match "${version_output}")
if(NOT CMAKE_MATCH_1 STREQUAL required_version)
    message(FATAL_ERROR "Expected clang-format ${required_version}, got: ${version_output}")
endif()

# Build targets list their sources explicitly. This scan is only for formatting.
set(owned_sources)
foreach(source_dir IN ITEMS include src tools examples tests)
    set(root "${PARITY_FORMAT_SOURCE_DIR}/${source_dir}")
    file(GLOB_RECURSE sources LIST_DIRECTORIES FALSE RELATIVE "${PARITY_FORMAT_SOURCE_DIR}"
        "${root}/*.h" "${root}/*.hh" "${root}/*.hpp" "${root}/*.hxx"
        "${root}/*.cc" "${root}/*.cpp" "${root}/*.cxx"
    )
    list(APPEND owned_sources ${sources})
endforeach()
list(FILTER owned_sources EXCLUDE REGEX "(^|/)(build|generated|third_party|vendor|vendored)/")
if(NOT owned_sources)
    message(STATUS "No owned C++ files to process.")
    return()
endif()

list(JOIN owned_sources "\n" file_list)
file(WRITE "${PARITY_FORMAT_FILE_LIST}" "${file_list}\n")

if(PARITY_FORMAT_TARGET STREQUAL "parity_format_check")
    set(format_args --dry-run --Werror)
else()
    set(format_args -i)
endif()

execute_process(
    COMMAND "${PARITY_CLANG_FORMAT_EXECUTABLE}" ${format_args}
        "--style=file:${PARITY_FORMAT_SOURCE_DIR}/.clang-format" "--files=${PARITY_FORMAT_FILE_LIST}"
    WORKING_DIRECTORY "${PARITY_FORMAT_SOURCE_DIR}"
    COMMAND_ERROR_IS_FATAL ANY
)
