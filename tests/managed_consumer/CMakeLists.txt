cmake_minimum_required(VERSION 3.25)
project(ParityManagedConsumer LANGUAGES CXX)

set(PARITY_CHECKOUT_DIR "" CACHE PATH "Path to the Parity Runtime source checkout")
if(NOT EXISTS "${PARITY_CHECKOUT_DIR}/include/Parity/Application/ManagedApplication.h")
    message(FATAL_ERROR "Set PARITY_CHECKOUT_DIR to the Parity Runtime source checkout.")
endif()

set(PARITY_BUILD_TESTS OFF)
set(PARITY_BUILD_EXAMPLES OFF)
set(PARITY_BUILD_ACTION_BAKER OFF)
set(PARITY_ENABLE_MCP OFF)
add_subdirectory("${PARITY_CHECKOUT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/parity" EXCLUDE_FROM_ALL)

add_executable(parity_managed_consumer Main.cpp)
target_link_libraries(parity_managed_consumer PRIVATE Parity::ManagedApp)
set_target_properties(parity_managed_consumer PROPERTIES FOLDER Tests)

enable_testing()
add_test(NAME parity.integration.managed_source_consumer COMMAND parity_managed_consumer)
set_tests_properties(parity.integration.managed_source_consumer PROPERTIES
    LABELS integration TIMEOUT 10)
if(WIN32 AND PARITY_BUILD_SHARED)
    add_custom_command(TARGET parity_managed_consumer POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            $<TARGET_RUNTIME_DLLS:parity_managed_consumer> $<TARGET_FILE_DIR:parity_managed_consumer>
        COMMAND_EXPAND_LISTS VERBATIM)
endif()
