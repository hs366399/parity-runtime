set(PARITY_SANITIZER "none" CACHE STRING "Linux Clang sanitizer mode")
set_property(CACHE PARITY_SANITIZER PROPERTY STRINGS none address-undefined thread)
option(PARITY_ENABLE_STATIC_ANALYSIS "Run report-only analysis on owned C++ targets" OFF)

if(NOT PARITY_SANITIZER STREQUAL "none")
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "PARITY_SANITIZER requires Clang on Linux.")
    endif()
    if(PARITY_SANITIZER STREQUAL "address-undefined")
        set(parity_sanitizer_flag "-fsanitize=address,undefined")
        set(parity_sanitizer_compile_flags "-fno-sanitize-recover=undefined")
    elseif(PARITY_SANITIZER STREQUAL "thread")
        set(parity_sanitizer_flag "-fsanitize=thread")
    else()
        message(FATAL_ERROR "Unknown PARITY_SANITIZER: ${PARITY_SANITIZER}")
    endif()
endif()

if(PARITY_ENABLE_STATIC_ANALYSIS)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(PARITY_CLANG_TIDY_EXECUTABLE NAMES clang-tidy-18 REQUIRED)
        string(REGEX REPLACE [=[([][+.*()^$?|\\])]=] [=[\\\1]=]
            parity_analysis_source_root "${Parity_SOURCE_DIR}"
        )
    elseif(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        message(FATAL_ERROR "Report-only analysis requires MSVC or Clang on Linux with clang-tidy-18.")
    endif()
endif()

function(parity_configure_sanitizer target)
    if(NOT PARITY_SANITIZER STREQUAL "none")
        target_compile_options("${target}" PRIVATE
            "${parity_sanitizer_flag}"
            -fno-omit-frame-pointer
            ${parity_sanitizer_compile_flags}
        )
        target_link_options("${target}" PUBLIC "${parity_sanitizer_flag}")
    endif()
endfunction()

function(parity_configure_target target)
    set_target_properties("${target}" PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )

    if(MSVC)
        target_compile_options("${target}" PRIVATE /W4)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
        target_compile_options("${target}" PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    parity_configure_sanitizer("${target}")
    if(PARITY_ENABLE_STATIC_ANALYSIS)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            target_compile_options("${target}" PRIVATE /analyze /analyze:WX- /analyze:external-)
        else()
            set_property(TARGET "${target}" PROPERTY CXX_CLANG_TIDY
                "${PARITY_CLANG_TIDY_EXECUTABLE}"
                "--checks=-*,clang-analyzer-*"
                "--warnings-as-errors="
                "--header-filter=^${parity_analysis_source_root}/(include/Parity|src|tests|tools|examples)/"
            )
        endif()
    endif()
endfunction()

function(parity_configure_library target)
    parity_configure_target("${target}")
    target_compile_features("${target}" PUBLIC cxx_std_20)
    target_include_directories("${target}" PUBLIC
        "$<BUILD_INTERFACE:${Parity_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:include>"
    )
endfunction()
