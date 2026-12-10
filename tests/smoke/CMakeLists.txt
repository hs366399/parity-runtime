find_package(Threads REQUIRED)

add_executable(parity_smoke Main.cpp)
parity_configure_target(parity_smoke)
target_link_libraries(parity_smoke PRIVATE Parity::Core Threads::Threads)
set_target_properties(parity_smoke PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

add_test(NAME parity.smoke COMMAND parity_smoke)
set_tests_properties(parity.smoke PROPERTIES LABELS smoke)
