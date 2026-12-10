add_executable(parity_object_stress Main.cpp PeakMemory.cpp PeakMemory.h ../unit/Test.h)
parity_configure_target(parity_object_stress)
target_link_libraries(parity_object_stress PRIVATE Parity::Core)
target_include_directories(parity_object_stress PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
set_target_properties(parity_object_stress PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

if(WIN32)
    target_compile_definitions(parity_object_stress PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
if(PARITY_SANITIZER STREQUAL "none")
    target_compile_definitions(parity_object_stress PRIVATE
        "$<$<CONFIG:Release>:PARITY_OBJECT_STRESS_TIMING>"
    )
endif()

add_test(NAME parity.stress.object_lifecycle COMMAND parity_object_stress --check)
set_tests_properties(parity.stress.object_lifecycle PROPERTIES LABELS stress)

if(PARITY_BUILD_SCALE_BENCHMARKS)
    add_test(NAME parity.benchmark.object_million COMMAND parity_object_stress --benchmark 1346458185
        CONFIGURATIONS Release)
    set_tests_properties(parity.benchmark.object_million PROPERTIES
        LABELS "benchmark;stress" TIMEOUT 60)
endif()

if(PARITY_BUILD_SCALE_BENCHMARKS AND NOT PARITY_BUILD_SHARED)
    add_executable(parity_object_allocations Main.cpp PeakMemory.cpp PeakMemory.h
        ScalarAllocations.cpp ScalarAllocations.h ../unit/Test.h)
    parity_configure_target(parity_object_allocations)
    target_link_libraries(parity_object_allocations PRIVATE Parity::Core)
    target_include_directories(parity_object_allocations PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
    target_compile_definitions(parity_object_allocations PRIVATE PARITY_COUNT_SCALAR_ALLOCATIONS
        "$<$<CONFIG:Release>:PARITY_OBJECT_STRESS_TIMING>")
    if(WIN32)
        target_compile_definitions(parity_object_allocations PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    endif()
    set_target_properties(parity_object_allocations PROPERTIES FOLDER Tests
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
endif()

add_executable(parity_event_benchmark EXCLUDE_FROM_ALL
    EventBenchmark.cpp PeakMemory.cpp PeakMemory.h ../unit/Test.h)
parity_configure_target(parity_event_benchmark)
target_link_libraries(parity_event_benchmark PRIVATE Parity::Core)
target_include_directories(parity_event_benchmark PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
set_target_properties(parity_event_benchmark PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
if(WIN32)
    target_compile_definitions(parity_event_benchmark PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

add_executable(parity_object_model ObjectModel.cpp ../unit/Test.h)
parity_configure_target(parity_object_model)
target_link_libraries(parity_object_model PRIVATE Parity::Core)
target_include_directories(parity_object_model PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
set_target_properties(parity_object_model PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

add_test(NAME parity.stress.object_model COMMAND parity_object_model)
set(allow_live_console OFF)
if(WIN32 AND PARITY_BUILD_SHARED)
    # The DLL's thread-local sink can still be live during the executable's static teardown.
    set(allow_live_console ON)
endif()
add_test(NAME parity.stress.static_registry_teardown
    COMMAND "${CMAKE_COMMAND}" "-Dtest_executable=$<TARGET_FILE:parity_object_model>"
        "-Dallow_live_console=${allow_live_console}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckStaticTeardown.cmake"
)
set_tests_properties(parity.stress.object_model parity.stress.static_registry_teardown
    PROPERTIES LABELS stress)
