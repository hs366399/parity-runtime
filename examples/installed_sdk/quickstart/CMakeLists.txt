cmake_minimum_required(VERSION 3.25)
project(ParityRuntimeQuickstart LANGUAGES CXX)

find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ManagedApp Entry)
if(TARGET Parity::ActionBakerEntry)
    include("${ParityRuntime_ACTION_MANIFEST_CMAKE}")
endif()

set(PARITY_BUILD_EXAMPLES ON)
set(Parity_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}")

# The same example target definitions also run inside Parity's source build.
function(parity_configure_target target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    get_target_property(kind ${target} TYPE)
    if(kind STREQUAL "EXECUTABLE" AND ParityRuntime_LINKAGE STREQUAL "shared")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                $<TARGET_RUNTIME_DLLS:${target}> $<TARGET_FILE_DIR:${target}>
            COMMAND_EXPAND_LISTS VERBATIM)
    endif()
endfunction()

add_subdirectory(hello_world)
add_subdirectory(counter)
add_subdirectory(background_jobs)
