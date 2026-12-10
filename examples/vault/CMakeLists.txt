add_library(parity_vault STATIC JobService.cpp JobService.h Repository.cpp Repository.h)
parity_configure_library(parity_vault)
target_include_directories(parity_vault PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(parity_vault PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(parity_vault PUBLIC Parity::ResourceGrants Parity::App
    PRIVATE parity_json bcrypt Threads::Threads)
set_target_properties(parity_vault PROPERTIES FOLDER Examples)

if(TARGET Parity::CliEntry OR TARGET Parity::ActionBakerEntry)
    add_library(parity_vault_surface STATIC VaultSurface.cpp VaultSurface.h VaultWire.h)
    parity_configure_library(parity_vault_surface)
    target_compile_definitions(parity_vault_surface PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(parity_vault_surface PUBLIC parity_vault PRIVATE parity_json)
    set_target_properties(parity_vault_surface PROPERTIES FOLDER Examples)
endif()

if(TARGET Parity::CliEntry)
    add_executable(parity_vault_cli VaultMain.cpp)
    parity_configure_target(parity_vault_cli)
    target_compile_definitions(parity_vault_cli PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(parity_vault_cli PRIVATE parity_vault_surface Parity::ManagedApp
        Parity::CliEntry parity_json)
    if(TARGET Parity::ManagedMcp)
        target_link_libraries(parity_vault_cli PRIVATE Parity::ManagedMcp)
        target_compile_definitions(parity_vault_cli PRIVATE PARITY_VAULT_MCP)
    endif()
    set_target_properties(parity_vault_cli PROPERTIES FOLDER Examples
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
endif()

if(TARGET Parity::ActionBakerEntry)
    add_executable(parity_vault_baker ManifestProvider.cpp)
    parity_configure_target(parity_vault_baker)
    target_link_libraries(parity_vault_baker PRIVATE Parity::ActionBakerEntry parity_vault_surface)
    set_target_properties(parity_vault_baker PROPERTIES FOLDER Tools
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
    if(COMMAND parity_add_action_manifest)
        parity_add_action_manifest(parity_vault_manifest EXPORTER parity_vault_baker)
    endif()
endif()

if(PARITY_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_executable(parity_vault_tests RepositoryTests.cpp ManagedFixture.cpp ManagedFixture.h
        "${Parity_SOURCE_DIR}/tests/unit/Test.h")
    parity_configure_target(parity_vault_tests)
    target_include_directories(parity_vault_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
    target_compile_definitions(parity_vault_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(parity_vault_tests PRIVATE parity_vault Parity::ManagedApp)
    set_target_properties(parity_vault_tests PROPERTIES FOLDER Tests
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
    add_test(NAME parity.integration.vault_repository
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/RepositoryTests.py"
            "$<TARGET_FILE:parity_vault_tests>")
    set_tests_properties(parity.integration.vault_repository PROPERTIES
        LABELS integration TIMEOUT 60)
    if(TARGET parity_vault_cli AND TARGET Parity::ManagedMcp AND TARGET parity_vault_manifest)
        get_target_property(vault_manifest parity_vault_manifest PARITY_MANIFEST_OUTPUT)
        add_executable(parity_vault_held_fixture VaultMain.cpp)
        parity_configure_target(parity_vault_held_fixture)
        target_compile_definitions(parity_vault_held_fixture PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
            PARITY_VAULT_MCP PARITY_VAULT_HOLD_FIXTURE)
        target_link_libraries(parity_vault_held_fixture PRIVATE parity_vault_surface Parity::ManagedApp
            Parity::CliEntry Parity::ManagedMcp parity_json)
        set_target_properties(parity_vault_held_fixture PROPERTIES FOLDER Tests
            RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
        add_test(NAME parity.integration.vault_reference
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/ReferenceTests.py"
                "$<TARGET_FILE:parity_vault_cli>" --manifest "${vault_manifest}"
                --held-fixture "$<TARGET_FILE:parity_vault_held_fixture>")
        set_tests_properties(parity.integration.vault_reference PROPERTIES
            LABELS integration TIMEOUT 120)
    endif()
endif()
