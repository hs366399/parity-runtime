add_executable(parity_application_tests LifecycleTests.cpp ../unit/Test.h)
parity_configure_target(parity_application_tests)
target_include_directories(parity_application_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_application_tests PRIVATE Parity::App)

foreach(test_case IN ITEMS success scope_exit startup_failure composition_failure factory_failure invalid_factory run_once)
    add_test(NAME "parity.unit.application_${test_case}"
        COMMAND parity_application_tests "${test_case}")
    set_tests_properties("parity.unit.application_${test_case}" PROPERTIES LABELS unit)
endforeach()

get_property(app_links TARGET parity_app PROPERTY INTERFACE_LINK_LIBRARIES)
get_property(app_direct TARGET parity_app PROPERTY LINK_LIBRARIES)
get_property(app_injected TARGET parity_app PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT)
get_property(runtime_links TARGET parity_runtime PROPERTY INTERFACE_LINK_LIBRARIES)
get_property(runtime_injected TARGET parity_runtime PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT)
get_property(managed_links TARGET parity_managed_app PROPERTY INTERFACE_LINK_LIBRARIES)
get_property(managed_injected TARGET parity_managed_app PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT)
set(configured_graphics_targets)
foreach(target IN ITEMS parity_platform parity_draw parity_gui parity_text parity_sdl3
        parity_vk parity_d3d12 parity_markup_compiler)
    if(TARGET ${target})
        list(APPEND configured_graphics_targets "${target}")
    endif()
endforeach()
set(runtime_link_graph "${CMAKE_CURRENT_BINARY_DIR}/runtime-link-graph.cmake")
file(CONFIGURE OUTPUT "${runtime_link_graph}" CONTENT [=[
set(build_profile [==[@PARITY_BUILD_PROFILE@]==])
set(configured_graphics_targets [==[@configured_graphics_targets@]==])
set(app_links [==[@app_links@]==])
set(app_direct [==[@app_direct@]==])
set(app_injected [==[@app_injected@]==])
set(runtime_links [==[@runtime_links@]==])
set(runtime_injected [==[@runtime_injected@]==])
set(managed_links [==[@managed_links@]==])
set(managed_injected [==[@managed_injected@]==])
]=] @ONLY)
add_test(NAME parity.integration.runtime_boundaries
    COMMAND "${CMAKE_COMMAND}"
        "-Dinclude_dir=${Parity_SOURCE_DIR}/include/Parity"
        "-Dlink_graph=${runtime_link_graph}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckRuntimeBoundaries.cmake")
set_tests_properties(parity.integration.runtime_boundaries PROPERTIES LABELS integration)

add_executable(parity_managed_application_tests ManagedApplicationTests.cpp ../unit/Test.h)
parity_configure_target(parity_managed_application_tests)
target_include_directories(parity_managed_application_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_managed_application_tests PRIVATE Parity::ManagedApp Threads::Threads)
set_target_properties(parity_managed_application_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
foreach(test_case IN ITEMS host rollback stop_and_new_work publication)
    add_test(NAME "parity.integration.managed_application_${test_case}"
        COMMAND parity_managed_application_tests "${test_case}")
    set_tests_properties("parity.integration.managed_application_${test_case}"
        PROPERTIES LABELS integration TIMEOUT 20)
endforeach()

add_executable(parity_application_loop_tests LoopTests.cpp LoopFixture.h ../unit/Test.h)
parity_configure_target(parity_application_loop_tests)
target_include_directories(parity_application_loop_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_application_loop_tests PRIVATE Parity::Runtime Threads::Threads)
foreach(test_case IN ITEMS early_wake worker_wake stop_token timers arguments)
    add_test(NAME "parity.unit.application_loop_${test_case}"
        COMMAND parity_application_loop_tests "${test_case}")
    set_tests_properties("parity.unit.application_loop_${test_case}" PROPERTIES LABELS unit TIMEOUT 10)
endforeach()

add_executable(parity_application_smoke ApplicationSmoke.cpp)
add_executable(parity_application_failure_smoke ApplicationSmoke.cpp)
add_executable(parity_headless_smoke HeadlessSmoke.cpp)
target_compile_definitions(parity_application_failure_smoke PRIVATE PARITY_APP_SMOKE_FAILURE)
foreach(target IN ITEMS parity_application_smoke parity_application_failure_smoke)
    parity_configure_target("${target}")
    target_link_libraries("${target}" PRIVATE Parity::Entry)
endforeach()

set_target_properties(parity_application_tests parity_application_loop_tests parity_application_smoke parity_application_failure_smoke
    PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

parity_configure_target(parity_headless_smoke)
target_link_libraries(parity_headless_smoke PRIVATE Parity::Entry Threads::Threads)
set_target_properties(parity_headless_smoke PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
foreach(test_case IN ITEMS headless default help unknown repeated mixed positional attached_value limit long
        hostile_cli forwarded forwarded_oversize forwarded_count env_on env_off env_cli_override
        env_empty env_long env_wrong env_space env_cli_invalid env_help)
    add_test(NAME "parity.smoke.launch_${test_case}"
        COMMAND "${CMAKE_COMMAND}" "-Dtest_executable=$<TARGET_FILE:parity_headless_smoke>"
            "-Dtest_case=${test_case}" -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckHeadlessLaunch.cmake")
    set_tests_properties("parity.smoke.launch_${test_case}" PROPERTIES LABELS smoke TIMEOUT 12)
endforeach()

if(WIN32 OR UNIX)
    add_executable(parity_headless_signal_smoke SignalSmoke.cpp)
    parity_configure_target(parity_headless_signal_smoke)
    target_link_libraries(parity_headless_signal_smoke PRIVATE Parity::Entry Threads::Threads)
    set_target_properties(parity_headless_signal_smoke PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
endif()

if(WIN32)
    add_executable(parity_console_close_tests SignalWindowsCloseTests.cpp ../unit/Test.h)
    parity_configure_target(parity_console_close_tests)
    target_compile_definitions(parity_console_close_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(parity_console_close_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
    add_test(NAME parity.manual.headless_console_close
        COMMAND parity_console_close_tests "$<TARGET_FILE:parity_headless_signal_smoke>")
    set_tests_properties(parity.manual.headless_console_close PROPERTIES
        ENVIRONMENT_MODIFICATION "PARITY_HEADLESS=unset:" LABELS "integration;manual" TIMEOUT 22)
elseif(UNIX)
    add_executable(parity_headless_signal_tests SignalPosixTests.cpp ../unit/Test.h)
    parity_configure_target(parity_headless_signal_tests)
    target_include_directories(parity_headless_signal_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
    foreach(signal IN ITEMS SIGINT SIGTERM)
        add_test(NAME "parity.integration.headless_${signal}"
            COMMAND parity_headless_signal_tests "$<TARGET_FILE:parity_headless_signal_smoke>" "${signal}")
        set_tests_properties("parity.integration.headless_${signal}" PROPERTIES
            ENVIRONMENT_MODIFICATION "PARITY_HEADLESS=unset:" LABELS integration TIMEOUT 18)
    endforeach()
endif()

add_test(NAME parity.smoke.application
    COMMAND "${CMAKE_COMMAND}"
        "-Dtest_executable=$<TARGET_FILE:parity_application_smoke>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckApplicationSmoke.cmake")
add_test(NAME parity.smoke.application_failure
    COMMAND "${CMAKE_COMMAND}"
        "-Dtest_executable=$<TARGET_FILE:parity_application_failure_smoke>"
        -Dexpect_startup_failure=ON
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckApplicationSmoke.cmake")
set_tests_properties(parity.smoke.application parity.smoke.application_failure PROPERTIES LABELS smoke)
