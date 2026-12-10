add_executable(parity_hello_world Main.cpp HelloWorld.cpp HelloWorld.h)
parity_configure_target(parity_hello_world)
target_link_libraries(parity_hello_world PRIVATE Parity::ManagedApp Parity::Entry)
set_target_properties(parity_hello_world PROPERTIES
    FOLDER Examples
    RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

add_executable(parity_hello_world_custom_main CustomMain.cpp HelloWorld.cpp HelloWorld.h)
parity_configure_target(parity_hello_world_custom_main)
target_link_libraries(parity_hello_world_custom_main PRIVATE Parity::ManagedApp)
set_target_properties(parity_hello_world_custom_main PROPERTIES
    FOLDER Examples
    RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
