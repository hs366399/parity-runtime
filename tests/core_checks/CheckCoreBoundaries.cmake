cmake_minimum_required(VERSION 3.25)

include("${PARITY_LINK_GRAPH}")

function(check_links target property allowed)
    foreach(link IN LISTS ARGN)
        if(NOT link IN_LIST allowed)
            message(SEND_ERROR "${target} ${property} has an unexpected Core dependency: ${link}")
        endif()
    endforeach()
endfunction()

if(NOT spdlog_target STREQUAL "spdlog")
    message(SEND_ERROR "spdlog::spdlog must resolve to the pinned spdlog target")
endif()
check_links(parity_core LINK_LIBRARIES "spdlog;spdlog::spdlog" ${core_direct})
check_links(parity_core INTERFACE_LINK_LIBRARIES
    "$<LINK_ONLY:spdlog>;$<LINK_ONLY:spdlog::spdlog>" ${core_interface}
)
check_links(parity_core INTERFACE_LINK_LIBRARIES_DIRECT "" ${core_injected})

set(spdlog_links Threads::Threads)
if(is_android)
    list(APPEND spdlog_links log)
endif()
check_links(spdlog LINK_LIBRARIES "${spdlog_links}" ${spdlog_direct})
check_links(spdlog INTERFACE_LINK_LIBRARIES "${spdlog_links}" ${spdlog_interface})
check_links(spdlog INTERFACE_LINK_LIBRARIES_DIRECT "" ${spdlog_injected})

set(include_dir "${PARITY_SOURCE_DIR}/include")
file(GLOB_RECURSE public_headers LIST_DIRECTORIES FALSE "${include_dir}/Parity/Core/*.h")
list(APPEND public_headers "${include_dir}/Parity/Parity.h")
foreach(header IN LISTS public_headers)
    cmake_path(RELATIVE_PATH header BASE_DIRECTORY "${include_dir}")
    if(NOT header IN_LIST PARITY_PROBED_HEADERS)
        message(SEND_ERROR "Public header has no standalone compile probe: ${header}")
    endif()
endforeach()

file(GLOB_RECURSE core_sources LIST_DIRECTORIES FALSE
    "${PARITY_SOURCE_DIR}/src/core/*.h" "${PARITY_SOURCE_DIR}/src/core/*.cpp"
)

foreach(source IN LISTS public_headers core_sources PARITY_VERSION_HEADER)
    get_filename_component(source_dir "${source}" DIRECTORY)
    file(STRINGS "${source}" directives REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")
    foreach(directive IN LISTS directives)
        string(REGEX MATCH "[<\"]([^>\"]+)[>\"]" literal "${directive}")
        string(REPLACE "\\" "/" include_path "${CMAKE_MATCH_1}")
        set(probe_base "${include_dir}")
        if(literal MATCHES "^\"")
            set(probe_base "${source_dir}")
        endif()
        cmake_path(ABSOLUTE_PATH include_path BASE_DIRECTORY "${probe_base}" NORMALIZE OUTPUT_VARIABLE resolved)
        cmake_path(RELATIVE_PATH resolved BASE_DIRECTORY "${PARITY_SOURCE_DIR}")
        string(TOLOWER "${resolved}" relative_path)
        string(TOLOWER "${include_path}" include_path)

        if(include_path MATCHES "(^|/)(sdl[23]?|vulkan|directx|directxmath)(/|[._][^/]*$)"
                OR include_path MATCHES "(^|/)(windows|windef|minwindef|winbase|winuser|winsock2?|wingdi|d3d[^/]*|dxgi[^/]*|dxcore[^/]*)[.]h$"
                OR (include_path MATCHES "^parity/" AND NOT include_path MATCHES "^parity/(core/|parity[.]h$)")
                OR (relative_path MATCHES "^include/parity/" AND NOT relative_path MATCHES "^include/parity/(core/|parity[.]h$)")
                OR (relative_path MATCHES "^src/" AND NOT relative_path MATCHES "^src/core/")
                OR relative_path MATCHES "^(examples|tests|tools)/"
                OR include_path MATCHES "^fmt/"
                OR ((include_path MATCHES "^spdlog/" OR relative_path MATCHES "^third_party/")
                    AND NOT (source STREQUAL "${PARITY_SOURCE_DIR}/src/core/Log.cpp"
                        AND (include_path MATCHES "^spdlog/" OR relative_path MATCHES "^third_party/spdlog/include/spdlog/"))))
            message(SEND_ERROR "${source}: forbidden Core include ${literal}")
        endif()
    endforeach()
endforeach()
