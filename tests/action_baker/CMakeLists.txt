add_executable(parity_manifest_tests ManifestTests.cpp FixtureProvider.cpp ../unit/Test.h)
parity_configure_target(parity_manifest_tests)
target_include_directories(parity_manifest_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_manifest_tests PRIVATE parity_action_baker_support)

add_executable(parity_fixture_baker FixtureProvider.cpp)
add_executable(parity_reject_baker FixtureProvider.cpp)
foreach(target IN ITEMS parity_fixture_baker parity_reject_baker)
    parity_configure_target(${target})
    target_link_libraries(${target} PRIVATE parity_action_baker_entry)
endforeach()
target_compile_definitions(parity_reject_baker PRIVATE PARITY_BAKE_DUPLICATE_FIXTURE)
foreach(target IN ITEMS parity_manifest_tests parity_fixture_baker parity_reject_baker)
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
endforeach()

parity_add_action_manifest(parity_fixture_manifest EXPORTER parity_fixture_baker)
add_executable(parity_view_fixture_baker ViewFixtureProvider.cpp ViewFixtureDefinition.h)
parity_configure_target(parity_view_fixture_baker)
target_link_libraries(parity_view_fixture_baker PRIVATE parity_action_baker_entry)
set_target_properties(parity_view_fixture_baker PROPERTIES FOLDER Tools
    RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
parity_add_action_manifest(parity_view_fixture_manifest EXPORTER parity_view_fixture_baker)
get_target_property(counter_manifest parity_counter_manifest PARITY_MANIFEST_PAYLOAD)
get_target_property(fixture_manifest parity_fixture_manifest PARITY_MANIFEST_PAYLOAD)
get_target_property(versioned_counter parity_counter_manifest PARITY_MANIFEST_OUTPUT)
get_target_property(fixture_reference parity_fixture_manifest PARITY_MANIFEST_REFERENCE)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(manifest_tool "${Parity_SOURCE_DIR}/tools/action_baker/action_manifest.py")
add_test(NAME parity.unit.action_baker_schema COMMAND parity_manifest_tests)
set_tests_properties(parity.unit.action_baker_schema PROPERTIES LABELS unit TIMEOUT 20)

add_test(NAME parity.integration.action_baker_counter_golden
    COMMAND "${CMAKE_COMMAND}" -E compare_files
        "${CMAKE_CURRENT_SOURCE_DIR}/golden/counter.json" "${counter_manifest}")
add_test(NAME parity.integration.action_baker_fixture_golden
    COMMAND "${CMAKE_COMMAND}" -E compare_files
        "${CMAKE_CURRENT_SOURCE_DIR}/golden/structured.json" "${fixture_manifest}")
add_test(NAME parity.integration.action_baker_publication
    COMMAND "${CMAKE_COMMAND}" "-Dfixture=$<TARGET_FILE:parity_fixture_baker>"
        "-Dreject=$<TARGET_FILE:parity_reject_baker>" "-Dexpected=${fixture_manifest}"
        "-Dscratch=${CMAKE_CURRENT_BINARY_DIR}/publication/$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckPublication.cmake")
add_test(NAME parity.integration.action_baker_rebuild
    COMMAND "${CMAKE_COMMAND}" "-Dexporter=$<TARGET_FILE:parity_fixture_baker>"
        "-Druntime_dlls=$<TARGET_RUNTIME_DLLS:parity_fixture_baker>"
        "-Dgenerator=${CMAKE_GENERATOR}" "-Dconfig=$<CONFIG>"
        "-Dmake_program=${CMAKE_MAKE_PROGRAM}" "-Dgenerator_platform=${CMAKE_GENERATOR_PLATFORM}"
        "-Dgenerator_toolset=${CMAKE_GENERATOR_TOOLSET}" "-Dgenerator_instance=${CMAKE_GENERATOR_INSTANCE}"
        "-Dpython=${Python3_EXECUTABLE}"
        "-Dhelper=${Parity_SOURCE_DIR}/cmake/ParityActionManifest.cmake"
        "-Dscratch=${CMAKE_CURRENT_BINARY_DIR}/rebuild/$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckRebuild.cmake")
set_tests_properties(parity.integration.action_baker_counter_golden
    parity.integration.action_baker_fixture_golden parity.integration.action_baker_publication
    parity.integration.action_baker_rebuild PROPERTIES LABELS integration TIMEOUT 45)

add_test(NAME parity.unit.action_manifest_canonical
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/ManifestCompatibilityTests.py"
        "${manifest_tool}" "${fixture_reference}")
set_tests_properties(parity.unit.action_manifest_canonical PROPERTIES LABELS unit TIMEOUT 20)
add_test(NAME parity.integration.action_manifest_compatibility
    COMMAND "${Python3_EXECUTABLE}" "${manifest_tool}" diff
        "${CMAKE_CURRENT_SOURCE_DIR}/baseline/counter-v1.json" "${versioned_counter}")
set_tests_properties(parity.integration.action_manifest_compatibility PROPERTIES LABELS integration TIMEOUT 20)

set(counter_tool_docs "${Parity_SOURCE_DIR}/examples/counter/ToolDocumentation.json")
set(tool_definition_lint "${Parity_SOURCE_DIR}/tools/action_baker/tool_definition_lint.py")
add_test(NAME parity.integration.action_manifest_lint
    COMMAND "${Python3_EXECUTABLE}" -B "${tool_definition_lint}"
        "${versioned_counter}" "${counter_tool_docs}")
add_test(NAME parity.unit.action_manifest_lint_rules
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/ToolLintTests.py"
        "${Parity_SOURCE_DIR}/tools/action_baker" "${versioned_counter}" "${counter_tool_docs}")
set_tests_properties(parity.integration.action_manifest_lint parity.unit.action_manifest_lint_rules
    PROPERTIES TIMEOUT 20)
set_tests_properties(parity.integration.action_manifest_lint PROPERTIES LABELS integration)
set_tests_properties(parity.unit.action_manifest_lint_rules PROPERTIES LABELS unit)
