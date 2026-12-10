if(NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" OR CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "PARITY_INSTALL_SDK requires native Windows x64 MSVC.")
endif()
set(parity_sdk_default_crt "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
if(DEFINED CMAKE_MSVC_RUNTIME_LIBRARY AND
   NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL parity_sdk_default_crt)
    message(FATAL_ERROR "The Windows SDK profile requires the default MSVC DLL CRT.")
endif()
if(PARITY_BUILD_SHARED)
    set(parity_sdk_linkage "shared")
else()
    set(parity_sdk_linkage "static")
endif()

include(CMakePackageConfigHelpers)

set(runtime_targets parity_core parity_app parity_managed_app parity_entry
    parity_actions parity_state parity_files parity_runtime)
set(runtime_components Core App ManagedApp Entry Actions State Files Runtime)
set(runtime_optional_headers)
if(PARITY_ENABLE_CLI)
    list(APPEND runtime_targets parity_cli parity_cli_entry)
    list(APPEND runtime_components Cli CliEntry)
    list(APPEND runtime_optional_headers "${Parity_SOURCE_DIR}/include/Parity/Cli")
endif()
if(PARITY_ENABLE_MCP)
    list(APPEND runtime_targets parity_mcp parity_managed_mcp)
    list(APPEND runtime_components Mcp ManagedMcp)
    list(APPEND runtime_optional_headers "${Parity_SOURCE_DIR}/include/Parity/Mcp")
endif()
if(PARITY_INSTALL_SDK_RESOURCE_GRANTS)
    list(APPEND runtime_targets parity_resource_grants)
    list(APPEND runtime_components ResourceGrants)
    list(APPEND runtime_optional_headers "${Parity_SOURCE_DIR}/include/Parity/Resources")
endif()
foreach(target component IN ZIP_LISTS runtime_targets runtime_components)
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${component})
endforeach()

if(PARITY_BUILD_ACTION_BAKER)
    add_library(parity_sdk_action_baker_entry STATIC $<TARGET_OBJECTS:parity_action_baker_entry>
        tools/action_baker/Provider.h)
    target_link_libraries(parity_sdk_action_baker_entry PUBLIC parity_action_baker_support)
    # The MSVC linker cannot infer the wide console startup from wmain inside an archive.
    target_link_options(parity_sdk_action_baker_entry INTERFACE /ENTRY:wmainCRTStartup)
    set_target_properties(parity_sdk_action_baker_entry PROPERTIES
        EXPORT_NAME ActionBakerEntry FOLDER Tools)
    set_target_properties(parity_action_baker_support PROPERTIES EXPORT_NAME detail_ActionBakerSupport)
    list(APPEND runtime_targets parity_sdk_action_baker_entry parity_action_baker_support)
    list(APPEND runtime_components ActionBaker)
    install(FILES "${Parity_SOURCE_DIR}/tools/action_baker/Provider.h"
        DESTINATION include/Parity/Tools/ActionBaker COMPONENT Runtime)
    install(FILES "${Parity_SOURCE_DIR}/cmake/ParityActionManifest.cmake"
        DESTINATION share/Parity/cmake COMPONENT Runtime)
endif()

function(parity_install_sdk_export package component)
    install(TARGETS ${ARGN} EXPORT ${package}Targets
        RUNTIME DESTINATION bin COMPONENT ${component}
        LIBRARY DESTINATION lib COMPONENT ${component}
        ARCHIVE DESTINATION lib COMPONENT ${component})
    install(EXPORT ${package}Targets NAMESPACE Parity::
        DESTINATION "lib/cmake/${package}" COMPONENT ${component})
endfunction()
parity_install_sdk_export(ParityRuntime Runtime ${runtime_targets})

# Export the actual pinned static targets so their link-only Windows dependencies travel
# with the package. Their upstream install rules are disabled in source builds.
if(NOT PARITY_BUILD_SHARED)
    set_target_properties(spdlog PROPERTIES EXPORT_NAME detail_spdlog)
    install(TARGETS spdlog EXPORT ParityRuntimeTargets
        ARCHIVE DESTINATION lib/parity/private COMPONENT Runtime)
endif()

install(DIRECTORY "${Parity_SOURCE_DIR}/include/Parity/Core"
    "${Parity_SOURCE_DIR}/include/Parity/Application" "${Parity_SOURCE_DIR}/include/Parity/Actions"
    "${Parity_SOURCE_DIR}/include/Parity/State" "${Parity_SOURCE_DIR}/include/Parity/Files"
    ${runtime_optional_headers}
    DESTINATION include/Parity COMPONENT Runtime FILES_MATCHING PATTERN "*.h")
install(FILES "${Parity_SOURCE_DIR}/include/Parity/Parity.h"
    "${Parity_SOURCE_DIR}/include/Parity/Runtime.h" DESTINATION include/Parity COMPONENT Runtime)
install(FILES "${parity_generated_include_dir}/Parity/Core/Version.h"
    DESTINATION include/Parity/Core COMPONENT Runtime)
install(DIRECTORY "${Parity_SOURCE_DIR}/examples/installed_sdk/entry/"
    DESTINATION share/Parity/templates/entry COMPONENT Runtime)
install(DIRECTORY "${Parity_SOURCE_DIR}/examples/installed_sdk/quickstart/"
    DESTINATION share/Parity/examples COMPONENT Runtime)
foreach(example IN ITEMS hello_world counter background_jobs)
    install(DIRECTORY "${Parity_SOURCE_DIR}/examples/${example}"
        DESTINATION share/Parity/examples COMPONENT Runtime FILES_MATCHING
        PATTERN "*.h" PATTERN "*.cpp" PATTERN "CMakeLists.txt"
        PATTERN "CounterHost.cpp" EXCLUDE PATTERN "CliMain.cpp" EXCLUDE
        PATTERN "ManifestProvider.cpp" EXCLUDE)
endforeach()
if(PARITY_ENABLE_CLI)
    foreach(example IN ITEMS counter background_jobs)
        install(FILES "${Parity_SOURCE_DIR}/examples/${example}/CliMain.cpp"
            DESTINATION "share/Parity/examples/${example}" COMPONENT Runtime)
    endforeach()
endif()
if(PARITY_BUILD_ACTION_BAKER)
    install(FILES "${Parity_SOURCE_DIR}/examples/counter/ManifestProvider.cpp"
        DESTINATION share/Parity/examples/counter COMPONENT Runtime)
endif()
install(FILES "${Parity_SOURCE_DIR}/tools/action_baker/action_manifest.py"
    DESTINATION share/Parity/tools/action_baker COMPONENT Runtime)

if(PARITY_INSTALL_SDK_VAULT_EXAMPLE)
    if(NOT (PARITY_ENABLE_CLI AND PARITY_ENABLE_MCP AND PARITY_INSTALL_SDK_RESOURCE_GRANTS
            AND PARITY_BUILD_ACTION_BAKER))
        message(FATAL_ERROR
            "The private Vault bundle requires CLI, MCP, ResourceGrants and ActionBaker in the SDK.")
    endif()
    set(vault_example "${Parity_SOURCE_DIR}/examples/vault")
    set(vault_destination "share/Parity/examples/vault")
    install(FILES "${vault_example}/Standalone.cmake"
        DESTINATION "${vault_destination}" RENAME CMakeLists.txt COMPONENT VaultExample)
    foreach(file IN ITEMS CMakeLists.txt JobService.cpp JobService.h Repository.cpp Repository.h
            VaultSurface.cpp VaultSurface.h VaultWire.h VaultMain.cpp ManifestProvider.cpp)
        install(FILES "${vault_example}/${file}"
            DESTINATION "${vault_destination}/code" COMPONENT VaultExample)
    endforeach()
    install(FILES "${vault_example}/ReferenceTests.py" "${vault_example}/PackageGuide.md"
        "${vault_example}/vault-policy.example.json" "${Parity_SOURCE_DIR}/LICENSE"
        "${Parity_SOURCE_DIR}/third_party/NOTICE.md"
        DESTINATION "${vault_destination}" COMPONENT VaultExample)
    install(FILES "${Parity_SOURCE_DIR}/third_party/nlohmann-json/single_include/nlohmann/json.hpp"
        DESTINATION "${vault_destination}/vendor/nlohmann" COMPONENT VaultExample)
    install(FILES "${Parity_SOURCE_DIR}/third_party/nlohmann-json/LICENSE.MIT"
        DESTINATION "${vault_destination}/vendor" RENAME nlohmann-json-LICENSE.MIT
        COMPONENT VaultExample)
endif()
install(FILES "${Parity_SOURCE_DIR}/LICENSE" "${Parity_SOURCE_DIR}/third_party/NOTICE.md"
    DESTINATION share/Parity/licenses COMPONENT Runtime)
function(parity_sdk_artifacts output)
    set(artifacts)
    foreach(target IN LISTS ARGN)
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "STATIC_LIBRARY" OR type STREQUAL "SHARED_LIBRARY")
            list(APPEND artifacts "lib/$<TARGET_LINKER_FILE_NAME:${target}>")
        endif()
        if(type STREQUAL "SHARED_LIBRARY")
            list(APPEND artifacts "bin/$<TARGET_FILE_NAME:${target}>")
        endif()
    endforeach()
    set(${output} "${artifacts}" PARENT_SCOPE)
endfunction()
parity_sdk_artifacts(runtime_artifacts ${runtime_targets})
list(PREPEND runtime_artifacts include/Parity/Core/Version.h)
if(NOT PARITY_BUILD_SHARED)
    list(APPEND runtime_artifacts "lib/parity/private/$<TARGET_FILE_NAME:spdlog>")
endif()

function(parity_install_sdk_config name component components receipt_count)
    set(parity_package_name "${name}")
    set(parity_package_components "${components}")
    set(parity_package_receipt_count "${receipt_count}")
    set(package_dir "lib/cmake/${name}")
    configure_package_config_file("${Parity_SOURCE_DIR}/cmake/ParityConfig.cmake.in"
        "${Parity_BINARY_DIR}/${name}Config.cmake" INSTALL_DESTINATION "${package_dir}")
    write_basic_package_version_file("${Parity_BINARY_DIR}/${name}ConfigVersion.cmake"
        VERSION "${Parity_VERSION}" COMPATIBILITY ExactVersion)
    install(FILES "${Parity_BINARY_DIR}/${name}Config.cmake"
        "${Parity_BINARY_DIR}/${name}ConfigVersion.cmake" DESTINATION "${package_dir}"
        COMPONENT "${component}")
    install(CODE "
        set(_parity_sdk_artifacts [==[${ARGN}]==])
        set(_parity_sdk_package_dir [==[${package_dir}]==])
        include([==[${Parity_SOURCE_DIR}/cmake/ParityWriteSdkReceipt.cmake]==])
    " COMPONENT "${component}")
endfunction()
list(LENGTH runtime_artifacts runtime_receipt_count)
parity_install_sdk_config(ParityRuntime Runtime "${runtime_components}" ${runtime_receipt_count} ${runtime_artifacts})
parity_install_sdk_config(Parity Unspecified "${runtime_components}" ${runtime_receipt_count} ${runtime_artifacts})
