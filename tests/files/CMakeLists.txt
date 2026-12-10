if(WIN32 AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    add_executable(parity_resource_grant_tests LocalResourceTests.cpp ../unit/Test.h)
    parity_configure_target(parity_resource_grant_tests)
    target_include_directories(parity_resource_grant_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
    target_link_libraries(parity_resource_grant_tests PRIVATE Parity::ResourceGrants)
    set_target_properties(parity_resource_grant_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
    add_test(NAME parity.integration.local_resource_grants
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/ResourceTests.py"
            "$<TARGET_FILE:parity_resource_grant_tests>")
    set_tests_properties(parity.integration.local_resource_grants PROPERTIES
        LABELS integration TIMEOUT 30)
endif()
