add_executable(parity_core_tests
    Main.cpp DelegateEventTests.cpp DelegateEventTests.h ManagedEventTests.cpp ObjectManagerTests.cpp ObjectManagerTests.h
    ObjectRegistryTests.cpp ObjectRegistryTests.h Test.h
)
parity_configure_target(parity_core_tests)
target_link_libraries(parity_core_tests PRIVATE Parity::Core)
set_target_properties(parity_core_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

foreach(test_case IN ITEMS
        metadata result_values result_errors logging assertions_enabled
        delegate event_arguments event_connections event_dispatch event_retirement
        managed_event_lifetime managed_event_dispatch
        object_handles object_refs object_registry_reuse object_registry_capacity
        object_registry_identity_and_types
        type_registry managed_object_resolution
        object_manager_lifecycle object_manager_reparent object_manager_teardown
        deferred_destruction deferred_shutdown deep_deferred_destruction
        borrowed_generation_retirement deferred_generation_retirement
        object_registry_teardown_diagnostics)
    add_test(NAME "parity.unit.${test_case}" COMMAND parity_core_tests "${test_case}")
    set_tests_properties("parity.unit.${test_case}" PROPERTIES LABELS "unit")
endforeach()

add_executable(parity_event_model EventModel.cpp Test.h)
parity_configure_target(parity_event_model)
target_link_libraries(parity_event_model PRIVATE Parity::Core)
set_target_properties(parity_event_model PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
add_test(NAME parity.unit.event_mutation_model COMMAND parity_event_model)
set_tests_properties(parity.unit.event_mutation_model PROPERTIES LABELS unit TIMEOUT 15)

foreach(test_case IN ITEMS object_registry_wrong_thread type_registry_wrong_thread object_manager_wrong_thread
        event_wrong_thread)
    add_test(NAME "parity.unit.${test_case}"
        COMMAND parity_core_tests "${test_case}"
        CONFIGURATIONS Release RelWithDebInfo MinSizeRel
    )
    set_tests_properties("parity.unit.${test_case}" PROPERTIES LABELS "unit")
endforeach()
