set(cli_sources Cli.cpp CliHelp.cpp CliHelp.h CliInput.cpp CliInput.h CliInvocation.h CliJson.cpp CliOutput.cpp CliOutput.h
    "${Parity_SOURCE_DIR}/include/Parity/Cli/Cli.h"
    "${Parity_SOURCE_DIR}/include/Parity/Cli/Export.h"
    "${Parity_SOURCE_DIR}/include/Parity/Cli/Help.h"
    "${Parity_SOURCE_DIR}/include/Parity/Cli/Output.h")
if(PARITY_BUILD_SHARED)
    add_library(parity_cli SHARED ${cli_sources})
    target_compile_definitions(parity_cli PUBLIC PARITY_CLI_SHARED PRIVATE PARITY_CLI_BUILDING_LIBRARY)
    set_target_properties(parity_cli PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_cli STATIC ${cli_sources})
endif()
add_library(Parity::Cli ALIAS parity_cli)
parity_configure_library(parity_cli)
target_link_libraries(parity_cli PUBLIC Parity::Actions PRIVATE Parity::App "$<BUILD_INTERFACE:parity_json>")
set_target_properties(parity_cli PROPERTIES FOLDER Framework RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

add_library(parity_cli_entry STATIC CliEntry.cpp CliInteractive.cpp CliInteractive.h
    CliInteractiveIo.cpp CliInteractiveIo.h CliLines.cpp CliLines.h
    "${Parity_SOURCE_DIR}/include/Parity/Cli/Entry.h"
    "${Parity_SOURCE_DIR}/src/application/ApplicationSetup.h"
    "${Parity_SOURCE_DIR}/src/application/EntryArguments.h"
    "${Parity_SOURCE_DIR}/src/application/EntryPoint.cpp"
    "${Parity_SOURCE_DIR}/src/application/EntryShutdown.h"
    "${Parity_SOURCE_DIR}/src/application/EntryShutdown.cpp"
    "${Parity_SOURCE_DIR}/src/application/ManagedActions.h")
add_library(Parity::CliEntry ALIAS parity_cli_entry)
parity_configure_library(parity_cli_entry)
target_link_libraries(parity_cli_entry PUBLIC Parity::Cli Parity::ManagedApp PRIVATE Threads::Threads)
target_compile_definitions(parity_cli_entry PRIVATE PARITY_CLI_ENTRY)
if(WIN32)
    target_compile_definitions(parity_cli_entry PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(parity_cli_entry PRIVATE shell32)
endif()
set_target_properties(parity_cli_entry PROPERTIES FOLDER Framework)
