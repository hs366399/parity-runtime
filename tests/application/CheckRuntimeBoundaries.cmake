cmake_minimum_required(VERSION 3.25)

include("${link_graph}")

if(build_profile STREQUAL "Runtime" AND configured_graphics_targets)
    message(FATAL_ERROR "Runtime source profile configured graphical targets: ${configured_graphics_targets}")
endif()

# The static library propagates its private system thread link at link time only.
list(REMOVE_ITEM app_links "$<LINK_ONLY:Threads::Threads>")
if(NOT app_links STREQUAL "Parity::Core" OR
   NOT app_direct STREQUAL "Parity::Core;Threads::Threads" OR app_injected OR
   NOT runtime_links STREQUAL "Parity::ManagedApp" OR runtime_injected OR
   NOT managed_links STREQUAL "Parity::App;Parity::Actions;Parity::State" OR managed_injected)
    message(FATAL_ERROR
        "Unexpected Runtime links: App '${app_direct}' / '${app_links}' / '${app_injected}', "
        "Runtime '${runtime_links}' / '${runtime_injected}', "
        "ManagedApp '${managed_links}' / '${managed_injected}'")
endif()

file(GLOB_RECURSE runtime_headers LIST_DIRECTORIES FALSE
    "${include_dir}/Application/*.h" "${include_dir}/Core/*.h" "${include_dir}/Actions/*.h"
    "${include_dir}/State/*.h")
list(APPEND runtime_headers "${include_dir}/Runtime.h" "${include_dir}/Parity.h")
foreach(header IN LISTS runtime_headers)
    file(STRINGS "${header}" graphics_includes REGEX
        "^[ \t]*#[ \t]*include[ \t]*[<\"](Parity/(Platform|Gui|Rendering|Text|Sdl3|Vulkan|D3D12|Markup)/|SDL[0-9]*/|vulkan/|d3d12\\.h)")
    if(graphics_includes)
        message(SEND_ERROR "Graphics include in Runtime header ${header}: ${graphics_includes}")
    endif()
endforeach()
