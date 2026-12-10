set(parity_clang_format_hints)
if(CMAKE_GENERATOR MATCHES "^Visual Studio" AND CMAKE_GENERATOR_INSTANCE)
    list(APPEND parity_clang_format_hints "${CMAKE_GENERATOR_INSTANCE}/VC/Tools/Llvm/x64/bin")
endif()

find_program(PARITY_CLANG_FORMAT_EXECUTABLE
    NAMES clang-format-22 clang-format
    HINTS ${parity_clang_format_hints}
    DOC "Path to the approved clang-format 22.1.3 executable"
)

foreach(format_target IN ITEMS parity_format parity_format_check)
    add_custom_target("${format_target}"
        COMMAND "${CMAKE_COMMAND}"
            "-DPARITY_CLANG_FORMAT_EXECUTABLE=${PARITY_CLANG_FORMAT_EXECUTABLE}"
            "-DPARITY_FORMAT_TARGET=${format_target}"
            "-DPARITY_FORMAT_FILE_LIST=${PROJECT_BINARY_DIR}/${format_target}-files.txt"
            "-DPARITY_FORMAT_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_LIST_DIR}/RunClangFormat.cmake"
        VERBATIM
    )
    set_property(TARGET "${format_target}" PROPERTY FOLDER "Build Utilities")
endforeach()
