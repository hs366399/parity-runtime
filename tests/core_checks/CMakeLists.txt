set(core_include_dir "${Parity_SOURCE_DIR}/include")
set(core_public_headers)
foreach(header IN LISTS parity_core_headers)
    set(header_path "${Parity_SOURCE_DIR}/${header}")
    cmake_path(RELATIVE_PATH header_path BASE_DIRECTORY "${core_include_dir}")
    list(APPEND core_public_headers "${header_path}")
endforeach()
list(APPEND core_public_headers Parity/Core/Version.h)

set(probes)
foreach(header IN LISTS core_public_headers)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.cpp")
    file(GENERATE OUTPUT "${probe}" CONTENT "#include <${header}>\n")
    list(APPEND probes "${probe}")
endforeach()
if(WIN32)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/headers/WindowsFirst.cpp")
    file(GENERATE OUTPUT "${probe}" CONTENT "#include <windows.h>\n#include <Parity/Parity.h>\n")
    list(APPEND probes "${probe}")
endif()

add_library(parity_core_header_checks OBJECT ${probes})
target_link_libraries(parity_core_header_checks PRIVATE Parity::Core)
set_target_properties(parity_core_header_checks PROPERTIES
    CXX_EXTENSIONS OFF
    UNITY_BUILD OFF
    DISABLE_PRECOMPILE_HEADERS ON
)

# Snapshot the actual raw properties. Generator evaluation would hide the
# difference between a public dependency and a static library's LINK_ONLY edge.
get_property(core_direct TARGET parity_core PROPERTY LINK_LIBRARIES)
get_property(core_interface TARGET parity_core PROPERTY INTERFACE_LINK_LIBRARIES)
get_property(core_injected TARGET parity_core PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT)
get_target_property(spdlog_target spdlog::spdlog ALIASED_TARGET)
get_property(spdlog_direct TARGET "${spdlog_target}" PROPERTY LINK_LIBRARIES)
get_property(spdlog_interface TARGET "${spdlog_target}" PROPERTY INTERFACE_LINK_LIBRARIES)
get_property(spdlog_injected TARGET "${spdlog_target}" PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT)

set(graph "${CMAKE_CURRENT_BINARY_DIR}/link-graph.cmake")
file(CONFIGURE OUTPUT "${graph}" CONTENT [=[
set(core_direct [==[@core_direct@]==])
set(core_interface [==[@core_interface@]==])
set(core_injected [==[@core_injected@]==])
set(spdlog_target [==[@spdlog_target@]==])
set(spdlog_direct [==[@spdlog_direct@]==])
set(spdlog_interface [==[@spdlog_interface@]==])
set(spdlog_injected [==[@spdlog_injected@]==])
set(is_android "@ANDROID@")
]=] @ONLY)

add_test(NAME parity.integration.core_boundaries
    COMMAND "${CMAKE_COMMAND}"
        "-DPARITY_SOURCE_DIR=${Parity_SOURCE_DIR}"
        "-DPARITY_LINK_GRAPH=${graph}"
        "-DPARITY_VERSION_HEADER=${parity_generated_include_dir}/Parity/Core/Version.h"
        "-DPARITY_PROBED_HEADERS=${core_public_headers}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckCoreBoundaries.cmake"
)
set_tests_properties(parity.integration.core_boundaries PROPERTIES LABELS integration)
