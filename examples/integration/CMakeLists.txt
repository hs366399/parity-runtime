cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(ParityIntegrationExamples LANGUAGES CXX)
    find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ManagedApp)
endif()

add_executable(parity_integration_custom_main CustomMain.cpp)
add_executable(parity_integration_host_loop HostLoop.cpp)

foreach(target IN ITEMS parity_integration_custom_main parity_integration_host_loop)
    target_link_libraries(${target} PRIVATE Parity::ManagedApp)
    set_target_properties(${target} PROPERTIES FOLDER Examples)

    if(COMMAND parity_configure_target)
        parity_configure_target(${target})
        set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
    elseif(ParityRuntime_LINKAGE STREQUAL "shared")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                $<TARGET_RUNTIME_DLLS:${target}> $<TARGET_FILE_DIR:${target}>
            COMMAND_EXPAND_LISTS VERBATIM)
    endif()
endforeach()
