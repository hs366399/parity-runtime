cmake_minimum_required(VERSION 3.25)
project(ParityEntryApp LANGUAGES CXX)

find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ManagedApp Entry)
add_executable(parity_entry_app Main.cpp)
set_target_properties(parity_entry_app PROPERTIES FOLDER Examples)
target_link_libraries(parity_entry_app PRIVATE Parity::ManagedApp Parity::Entry)
if(ParityRuntime_LINKAGE STREQUAL "shared")
    add_custom_command(TARGET parity_entry_app POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            $<TARGET_RUNTIME_DLLS:parity_entry_app> $<TARGET_FILE_DIR:parity_entry_app>
        COMMAND_EXPAND_LISTS VERBATIM)
endif()
