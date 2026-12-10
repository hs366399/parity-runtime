find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

if(PARITY_BUILD_SCALE_BENCHMARKS AND NOT PARITY_BUILD_SHARED AND PARITY_SANITIZER STREQUAL "none")
    add_executable(parity_runtime_cli_benchmark EXCLUDE_FROM_ALL RuntimeCliBenchmark.cpp
        ../../src/cli/CliLines.h ../stress/ScalarAllocations.cpp ../stress/ScalarAllocations.h
        ../unit/Test.h)
    parity_configure_target(parity_runtime_cli_benchmark)
    target_include_directories(parity_runtime_cli_benchmark PRIVATE
        "${Parity_SOURCE_DIR}/src/cli" "${Parity_SOURCE_DIR}/tests/stress"
        "${Parity_SOURCE_DIR}/tests/unit")
    target_link_libraries(parity_runtime_cli_benchmark PRIVATE Parity::CliEntry parity_counter_service)
    set_target_properties(parity_runtime_cli_benchmark PROPERTIES FOLDER Tests
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
endif()

add_executable(parity_cli_arguments_tests CliArgumentsTests.cpp CliFixture.h ../unit/Test.h)
add_executable(parity_cli_dispatch_tests CliDispatchTests.cpp CliFixture.h RevisionFixture.h ../unit/Test.h)
add_executable(parity_cli_presentation_tests CliPresentationTests.cpp CliFixture.h ../unit/Test.h)
foreach(target IN ITEMS parity_cli_arguments_tests parity_cli_dispatch_tests parity_cli_presentation_tests)
    parity_configure_target(${target})
    target_include_directories(${target} PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
    target_link_libraries(${target} PRIVATE Parity::Cli)
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
endforeach()

if(TARGET parity_cli_counter AND TARGET parity_cli_background_jobs AND
        (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    add_test(NAME parity.integration.cli_examples COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/CliExampleTests.py" "$<TARGET_FILE:parity_cli_counter>"
        "$<TARGET_FILE:parity_cli_background_jobs>")
    set_tests_properties(parity.integration.cli_examples PROPERTIES LABELS integration TIMEOUT 20)
endif()

if(TARGET parity_console_close_tests)
    add_test(NAME parity.integration.cli_entry_interactive_console
        COMMAND parity_console_close_tests "$<TARGET_FILE:parity_cli_entry_fixture>" interactive)
    add_test(NAME parity.integration.cli_entry_interactive_console_pressure
        COMMAND parity_console_close_tests "$<TARGET_FILE:parity_cli_entry_fixture>" interactive_pressure)
    set_tests_properties(parity.integration.cli_entry_interactive_console
        parity.integration.cli_entry_interactive_console_pressure PROPERTIES
        LABELS integration TIMEOUT 25 RUN_SERIAL TRUE)
endif()
target_link_libraries(parity_cli_dispatch_tests PRIVATE Parity::ManagedApp parity_counter_service)
target_link_libraries(parity_cli_presentation_tests PRIVATE parity_counter_service)

add_executable(parity_cli_entry_fixture CliEntryFixture.cpp RevisionFixture.h)
parity_configure_target(parity_cli_entry_fixture)
target_link_libraries(parity_cli_entry_fixture PRIVATE Parity::CliEntry parity_counter_service
    parity_background_jobs_service)
if(TARGET Parity::ManagedMcp)
    target_link_libraries(parity_cli_entry_fixture PRIVATE Parity::ManagedMcp)
    target_compile_definitions(parity_cli_entry_fixture PRIVATE PARITY_CLI_TEST_MCP)
    if(WIN32)
        target_sources(parity_cli_entry_fixture PRIVATE ResourceFixture.h)
        target_link_libraries(parity_cli_entry_fixture PRIVATE Parity::ResourceGrants)
    endif()
endif()
if(WIN32)
    target_compile_definitions(parity_cli_entry_fixture PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
set_target_properties(parity_cli_entry_fixture PROPERTIES FOLDER Tests
    RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
set(entry_cases commands routes closed_output)
if(WIN32 OR UNIX)
    list(APPEND entry_cases signals)
endif()
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND entry_cases interactive_commands interactive_stop interactive_pressure interactive_jobs)
endif()
foreach(case IN LISTS entry_cases)
    add_test(NAME "parity.integration.cli_entry_${case}" COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/CliEntryTests.py" "$<TARGET_FILE:parity_cli_entry_fixture>" "${case}")
    set_tests_properties("parity.integration.cli_entry_${case}" PROPERTIES LABELS integration TIMEOUT 30)
endforeach()

foreach(case IN ITEMS scalars json bounds)
    add_test(NAME "parity.integration.cli_${case}" COMMAND parity_cli_arguments_tests "${case}")
    set_tests_properties("parity.integration.cli_${case}" PROPERTIES LABELS integration TIMEOUT 20)
endforeach()
foreach(case IN ITEMS output output_bounds help)
    add_test(NAME "parity.integration.cli_${case}" COMMAND parity_cli_presentation_tests "${case}")
    set_tests_properties("parity.integration.cli_${case}" PROPERTIES LABELS integration TIMEOUT 20)
endforeach()
foreach(case IN ITEMS policy queue managed revision)
    add_test(NAME "parity.integration.cli_${case}" COMMAND parity_cli_dispatch_tests "${case}")
    set_tests_properties("parity.integration.cli_${case}" PROPERTIES LABELS integration TIMEOUT 20)
endforeach()
