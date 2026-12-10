cmake_minimum_required(VERSION 3.25)
project(Parity VERSION 0.1.0 LANGUAGES CXX)

if(PROJECT_IS_TOP_LEVEL)
    set_property(GLOBAL PROPERTY USE_FOLDERS ON)
    set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "Build Utilities")
endif()

set(PARITY_VERSION_PRERELEASE "alpha")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PARITY_BUILD_TESTS "Enable Parity test registration" ON)
option(PARITY_BUILD_SCALE_BENCHMARKS "Build the opt-in Runtime scale benchmarks" OFF)
option(PARITY_BUILD_EXAMPLES "Build the Parity examples" OFF)
option(PARITY_BUILD_VAULT "Build the Windows Parity Vault business example" OFF)
option(PARITY_BUILD_ACTION_BAKER "Build the native Counter ActionBaker and manifest" OFF)
option(PARITY_BUILD_MCP_FUZZER "Build the local Clang MCP parser fuzz target" OFF)
option(PARITY_BUILD_SHARED "Build Parity libraries as shared libraries" OFF)
option(PARITY_INSTALL_SDK "Enable the Windows x64 MSVC SDK install rules" OFF)
option(PARITY_ENABLE_CLI "Build the native action CLI adapter" OFF)
option(PARITY_ENABLE_MCP "Build the MCP adapter" OFF)
option(PARITY_INSTALL_SDK_RESOURCE_GRANTS "Include local Windows NTFS resource grants in the Runtime SDK" OFF)
option(PARITY_INSTALL_SDK_VAULT_EXAMPLE "Stage the private Vault SDK example sources and fixture" OFF)
if(TARGET Parity::Core OR TARGET Parity::Runtime)
    message(FATAL_ERROR "A Parity Runtime source tree or SDK is already present in this build.")
endif()

if(PROJECT_IS_TOP_LEVEL)
    set(PARITY_BUILD_PROFILE "Runtime" CACHE STRING "Parity Runtime source profile")
    if(NOT PARITY_BUILD_PROFILE STREQUAL "Runtime")
        message(FATAL_ERROR "This checkout supports only PARITY_BUILD_PROFILE=Runtime.")
    endif()
    foreach(option IN ITEMS PARITY_ENABLE_GUI PARITY_ENABLE_TEXT PARITY_ENABLE_VULKAN
            PARITY_ENABLE_D3D12 PARITY_ENABLE_SDL3 PARITY_BUILD_MARKUP_TOOLS
            PARITY_BUILD_MARKUP_FUZZERS PARITY_MARKUP_HOST_EXECUTABLE PARITY_LIBXML2_ARCHIVE
            PARITY_VULKAN_SDK_ROOT PARITY_VULKAN_SOFTWARE_ICD)
        if(${option})
            message(FATAL_ERROR "The Runtime source profile does not support ${option}.")
        endif()
    endforeach()
else()
    set(PARITY_BUILD_PROFILE "Runtime")
endif()

if(PARITY_BUILD_TESTS)
    enable_testing()
endif()

if(PARITY_BUILD_MCP_FUZZER AND (NOT PARITY_ENABLE_MCP OR NOT PARITY_BUILD_TESTS))
    message(FATAL_ERROR "PARITY_BUILD_MCP_FUZZER requires PARITY_ENABLE_MCP and PARITY_BUILD_TESTS.")
endif()
include(cmake/ParityTargets.cmake)
if(PARITY_BUILD_SCALE_BENCHMARKS AND
   (NOT PARITY_BUILD_TESTS OR NOT PARITY_SANITIZER STREQUAL "none"))
    message(FATAL_ERROR "Scale benchmarks require tests and an unsanitized build.")
endif()
if(PROJECT_IS_TOP_LEVEL)
    include(cmake/ParityFormatting.cmake)
endif()
include(cmake/ParityDependencies.cmake)
parity_add_spdlog()
set(parity_generated_include_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/include")
configure_file(
    include/Parity/Core/Version.h.in
    "${parity_generated_include_dir}/Parity/Core/Version.h"
    @ONLY
)

set(parity_core_headers
    include/Parity/Parity.h
    include/Parity/Core/Assert.h
    include/Parity/Core/Compiler.h
    include/Parity/Core/Delegate.h
    include/Parity/Core/Detail/OwnerThread.h
    include/Parity/Core/Detail/TypeKey.h
    include/Parity/Core/Detail/Utf8.h
    include/Parity/Core/Event.h
    include/Parity/Core/Export.h
    include/Parity/Core/Log.h
    include/Parity/Core/Object.h
    include/Parity/Core/ObjectHandle.h
    include/Parity/Core/ObjectManager.h
    include/Parity/Core/ObjectRef.h
    include/Parity/Core/ObjectRegistry.h
    include/Parity/Core/Platform.h
    include/Parity/Core/Result.h
    include/Parity/Core/SchedulingClock.h
    include/Parity/Core/TypeInfo.h
    include/Parity/Core/TypeRegistry.h
)

if(PARITY_BUILD_SHARED)
    add_library(parity_core SHARED src/core/Log.cpp)
    target_compile_definitions(parity_core PUBLIC PARITY_CORE_SHARED PRIVATE PARITY_CORE_BUILDING_LIBRARY)
    set_target_properties(parity_core PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_core STATIC src/core/Log.cpp)
endif()
target_sources(parity_core PRIVATE
    src/core/Object.cpp
    src/core/ObjectManager.cpp
    src/core/ObjectRegistry.cpp
    src/core/Result.cpp
    src/core/TypeRegistry.cpp
    ${parity_core_headers}
)
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/include" PREFIX "Header Files"
    FILES ${parity_core_headers}
)
add_library(Parity::Core ALIAS parity_core)
parity_configure_library(parity_core)
target_link_libraries(parity_core PRIVATE spdlog::spdlog)
target_include_directories(parity_core PUBLIC
    "$<BUILD_INTERFACE:${parity_generated_include_dir}>"
)

set(parity_actions_headers
    include/Parity/Actions/ActionBindings.h
    include/Parity/Actions/ActionCodec.h
    include/Parity/Actions/ActionAuthority.h
    include/Parity/Actions/ActionAudit.h
    include/Parity/Actions/Detail/NamedActionCodec.h
    include/Parity/Actions/ActionCodecSchema.h
    include/Parity/Actions/ActionDescriptor.h
    include/Parity/Actions/ActionDeclaration.h
    include/Parity/Actions/ActionDefinition.h
    include/Parity/Actions/ActionEventBinding.h
    include/Parity/Actions/ActionId.h
    include/Parity/Actions/ActionQuery.h
    include/Parity/Actions/ActionRef.h
    include/Parity/Actions/ActionRegistry.h
    include/Parity/Actions/ActionValue.h
    include/Parity/Actions/CommandDispatcher.h
    include/Parity/Actions/Export.h
    include/Parity/Actions/InvocationContext.h
    include/Parity/Actions/InvocationLedger.h
    include/Parity/Actions/ActionRuntime.h
)
set(parity_actions_sources
    src/actions/ActionCodec.cpp
    src/actions/ActionDescriptor.cpp
    src/actions/ActionId.cpp
    src/actions/ActionRegistry.cpp
    src/actions/ActionAuthority.cpp
    src/actions/ActionAudit.cpp
    src/actions/ActionProgress.cpp
    src/actions/CommandDispatcher.cpp
    src/actions/InvocationLedger.cpp
    src/actions/ActionRuntime.cpp
    src/actions/ActionRuntimeCodec.cpp
    src/actions/ActionRuntimeCodec.h
)
find_package(Threads REQUIRED)
if(PARITY_BUILD_SHARED)
    add_library(parity_actions SHARED ${parity_actions_sources} ${parity_actions_headers})
    target_compile_definitions(parity_actions PUBLIC PARITY_ACTIONS_SHARED
        PRIVATE PARITY_ACTIONS_BUILDING_LIBRARY)
    set_target_properties(parity_actions PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_actions STATIC ${parity_actions_sources} ${parity_actions_headers})
endif()
add_library(Parity::Actions ALIAS parity_actions)
parity_configure_library(parity_actions)
target_link_libraries(parity_actions PUBLIC Parity::Core Threads::Threads)

set(parity_state_headers
    include/Parity/State/CollectionPage.h
    include/Parity/State/Export.h
    include/Parity/State/StateDomain.h
    include/Parity/State/StateEntity.h
    include/Parity/State/Property.h
    include/Parity/State/TelemetryMailbox.h
    include/Parity/State/Detail/StateDomainData.h
)
set(parity_state_sources src/state/StateDomain.cpp src/state/StateEntity.cpp)
if(PARITY_BUILD_SHARED)
    add_library(parity_state SHARED ${parity_state_sources} ${parity_state_headers})
    target_compile_definitions(parity_state PUBLIC PARITY_STATE_SHARED
        PRIVATE PARITY_STATE_BUILDING_LIBRARY)
    set_target_properties(parity_state PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_state STATIC ${parity_state_sources} ${parity_state_headers})
endif()
add_library(Parity::State ALIAS parity_state)
parity_configure_library(parity_state)
target_link_libraries(parity_state PUBLIC Parity::Core)

set(parity_app_headers
    include/Parity/Application/Application.h
    include/Parity/Application/Export.h
)
if(PARITY_BUILD_SHARED)
    add_library(parity_app SHARED src/application/Application.cpp src/application/ApplicationSetup.h ${parity_app_headers})
    target_compile_definitions(parity_app PUBLIC PARITY_APP_SHARED PRIVATE PARITY_APP_BUILDING_LIBRARY)
    set_target_properties(parity_app PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_app STATIC src/application/Application.cpp src/application/ApplicationSetup.h ${parity_app_headers})
endif()
add_library(Parity::App ALIAS parity_app)
parity_configure_library(parity_app)
target_link_libraries(parity_app PUBLIC Parity::Core PRIVATE Threads::Threads)

set(parity_managed_app_headers
    include/Parity/Application/ManagedApplication.h
    include/Parity/Application/ManagedExport.h
)
if(PARITY_BUILD_SHARED)
    add_library(parity_managed_app SHARED src/application/ManagedApplication.cpp src/application/ManagedActions.h ${parity_managed_app_headers})
    target_compile_definitions(parity_managed_app PUBLIC PARITY_MANAGED_APP_SHARED
        PRIVATE PARITY_MANAGED_APP_BUILDING_LIBRARY)
    set_target_properties(parity_managed_app PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_managed_app STATIC src/application/ManagedApplication.cpp src/application/ManagedActions.h ${parity_managed_app_headers})
endif()
add_library(Parity::ManagedApp ALIAS parity_managed_app)
parity_configure_library(parity_managed_app)
target_link_libraries(parity_managed_app PUBLIC Parity::App Parity::Actions Parity::State)

add_library(parity_runtime INTERFACE include/Parity/Runtime.h)
add_library(Parity::Runtime ALIAS parity_runtime)
target_link_libraries(parity_runtime INTERFACE Parity::ManagedApp)
set_target_properties(parity_runtime PROPERTIES FOLDER Framework)

add_library(parity_entry STATIC src/application/EntryArguments.h
    src/application/EntryPoint.cpp include/Parity/Application/EntryPoint.h
    src/application/EntryShutdown.cpp src/application/EntryShutdown.h)
add_library(Parity::Entry ALIAS parity_entry)
parity_configure_library(parity_entry)
target_link_libraries(parity_entry PUBLIC Parity::App PRIVATE Threads::Threads)
if(WIN32)
    target_compile_definitions(parity_entry PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(parity_entry PRIVATE shell32)
endif()

add_subdirectory(src/files)
set_target_properties(parity_core parity_actions parity_state parity_app parity_managed_app parity_entry
    PROPERTIES FOLDER Framework)

if(PARITY_BUILD_VAULT AND NOT WIN32)
    message(FATAL_ERROR "Parity Vault currently requires the approved Windows NTFS profile.")
endif()
if(PARITY_ENABLE_CLI OR PARITY_ENABLE_MCP OR PARITY_BUILD_VAULT)
    parity_add_nlohmann_json()
endif()
if(PARITY_ENABLE_CLI)
    add_subdirectory(src/cli)
endif()
if(PARITY_ENABLE_MCP)
    parity_add_httplib()
    add_subdirectory(src/mcp)
endif()

if(PARITY_BUILD_EXAMPLES)
    add_subdirectory(examples/hello_world)
endif()

if(PARITY_BUILD_EXAMPLES OR PARITY_BUILD_TESTS)
    add_subdirectory(examples/background_jobs)
    add_subdirectory(examples/integration)
endif()

if(PARITY_BUILD_ACTION_BAKER OR (PARITY_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING))
    if(CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "PARITY_BUILD_ACTION_BAKER requires a separate native host build.")
    endif()
    include(cmake/ParityActionManifest.cmake)
    add_subdirectory(tools/action_baker)
endif()

if(PARITY_INSTALL_SDK)
    include(cmake/ParityInstall.cmake)
endif()

if(PARITY_BUILD_VAULT)
    add_subdirectory(examples/vault)
endif()

if(PARITY_BUILD_EXAMPLES OR PARITY_BUILD_TESTS OR TARGET parity_action_baker_entry)
    add_subdirectory(examples/counter)
endif()

if(PARITY_BUILD_TESTS)
    block(SCOPE_FOR VARIABLES)
        set(CMAKE_FOLDER Tests)
        if(TARGET parity_action_baker_entry)
            add_subdirectory(tests/action_baker)
        endif()
        add_subdirectory(tests/actions)
        add_subdirectory(tests/application)
        add_subdirectory(tests/core_checks)
        add_subdirectory(tests/examples)
        add_subdirectory(tests/files)
        add_subdirectory(tests/smoke)
        add_subdirectory(tests/state)
        add_subdirectory(tests/stress)
        add_subdirectory(tests/unit)
        if(PARITY_ENABLE_CLI)
            add_subdirectory(tests/cli)
        endif()
        if(PARITY_ENABLE_MCP)
            add_subdirectory(tests/mcp)
        endif()
    endblock()
endif()
