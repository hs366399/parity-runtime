if(TARGET parity_hello_world)
    add_test(NAME parity.smoke.hello_world_headless
        COMMAND "${CMAKE_COMMAND}" "-Dexample=$<TARGET_FILE:parity_hello_world>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckHelloWorldHeadless.cmake")
    set_tests_properties(parity.smoke.hello_world_headless PROPERTIES LABELS smoke TIMEOUT 10)

    add_test(NAME parity.smoke.hello_world_console_default
        COMMAND "${CMAKE_COMMAND}" "-Dexample=$<TARGET_FILE:parity_hello_world>" -Dconsole_default=ON
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckHelloWorldHeadless.cmake")
    set_tests_properties(parity.smoke.hello_world_console_default PROPERTIES LABELS smoke TIMEOUT 10)
endif()

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
add_test(NAME parity.unit.example_launcher
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/LauncherTests.py")
set_tests_properties(parity.unit.example_launcher PROPERTIES LABELS unit TIMEOUT 30)

foreach(example IN ITEMS custom_main host_loop)
    add_test(NAME "parity.smoke.integration_${example}"
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/IntegrationExampleTests.py"
            "${example}" $<TARGET_FILE:parity_integration_${example}>)
    set_tests_properties("parity.smoke.integration_${example}" PROPERTIES LABELS smoke TIMEOUT 20)
endforeach()

add_executable(parity_background_job_tests BackgroundJobTests.cpp ../unit/Test.h)
parity_configure_target(parity_background_job_tests)
target_include_directories(parity_background_job_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_background_job_tests PRIVATE parity_background_jobs_service
    Parity::ManagedApp Threads::Threads)
set_target_properties(parity_background_job_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
foreach(test_case IN ITEMS retention shutdown cancel_active)
    add_test(NAME "parity.integration.background_job_${test_case}"
        COMMAND parity_background_job_tests "${test_case}")
    set_tests_properties("parity.integration.background_job_${test_case}" PROPERTIES
        LABELS integration TIMEOUT 15)
endforeach()

if(TARGET parity_background_jobs)
    add_test(NAME parity.smoke.background_jobs COMMAND parity_background_jobs --headless)
    set_tests_properties(parity.smoke.background_jobs PROPERTIES LABELS smoke TIMEOUT 10)
endif()
