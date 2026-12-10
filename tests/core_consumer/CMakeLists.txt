cmake_minimum_required(VERSION 3.25)
project(ParityCoreConsumer LANGUAGES CXX)

set(PARITY_CHECKOUT_DIR "" CACHE PATH "Path to a Parity source checkout")
if(NOT EXISTS "${PARITY_CHECKOUT_DIR}/include/Parity/Parity.h")
    message(FATAL_ERROR "Set PARITY_CHECKOUT_DIR to the Parity source checkout")
endif()

set(PARITY_BUILD_TESTS OFF)
add_subdirectory("${PARITY_CHECKOUT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/parity" EXCLUDE_FROM_ALL)

add_executable(parity_core_consumer Main.cpp)
target_link_libraries(parity_core_consumer PRIVATE Parity::Core)

enable_testing()
add_test(NAME parity.integration.core_consumer COMMAND parity_core_consumer)
set_tests_properties(parity.integration.core_consumer PROPERTIES LABELS integration)
if(WIN32 AND PARITY_BUILD_SHARED)
    set_tests_properties(parity.integration.core_consumer PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Parity::Core>"
    )
endif()
