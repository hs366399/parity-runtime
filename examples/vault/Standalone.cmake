cmake_minimum_required(VERSION 3.25)
project(ParityVaultExample LANGUAGES CXX)

find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ManagedApp CliEntry ManagedMcp ResourceGrants ActionBaker)
find_package(Threads REQUIRED)
include("${ParityRuntime_ACTION_MANIFEST_CMAKE}")

set(PARITY_BUILD_TESTS OFF)
set(Parity_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}")
add_library(parity_json INTERFACE)
target_include_directories(parity_json SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor")
set_target_properties(parity_json PROPERTIES FOLDER "Third Party")

function(parity_configure_target target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_options(${target} PRIVATE /utf-8)
    get_target_property(kind ${target} TYPE)
    if(kind STREQUAL "EXECUTABLE" AND ParityRuntime_LINKAGE STREQUAL "shared")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                $<TARGET_RUNTIME_DLLS:${target}> $<TARGET_FILE_DIR:${target}>
            COMMAND_EXPAND_LISTS VERBATIM)
    endif()
endfunction()

function(parity_configure_library target)
    parity_configure_target(${target})
endfunction()

add_subdirectory(code)

install(TARGETS parity_vault_cli RUNTIME DESTINATION bin)
if(ParityRuntime_LINKAGE STREQUAL "shared")
    install(FILES $<TARGET_RUNTIME_DLLS:parity_vault_cli> DESTINATION bin)
endif()
get_target_property(vault_manifest parity_vault_manifest PARITY_MANIFEST_OUTPUT)
get_target_property(vault_reference parity_vault_manifest PARITY_MANIFEST_REFERENCE)
install(FILES "${vault_manifest}" "${vault_reference}" "${CMAKE_CURRENT_SOURCE_DIR}/ReferenceTests.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/vault-policy.example.json"
    DESTINATION share)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/PackageGuide.md" DESTINATION share RENAME README.md)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/nlohmann-json-LICENSE.MIT" DESTINATION share/licenses)
