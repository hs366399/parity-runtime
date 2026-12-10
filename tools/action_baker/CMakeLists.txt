add_library(parity_action_baker_support STATIC Manifest.cpp Manifest.h)
parity_configure_target(parity_action_baker_support)
target_include_directories(parity_action_baker_support PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>"
    "$<INSTALL_INTERFACE:include/Parity/Tools/ActionBaker>")
target_link_libraries(parity_action_baker_support PUBLIC Parity::Actions)
set_target_properties(parity_action_baker_support PROPERTIES FOLDER Tools)

add_library(parity_action_baker_entry OBJECT Main.cpp Provider.h)
add_library(Parity::ActionBakerEntry ALIAS parity_action_baker_entry)
parity_configure_target(parity_action_baker_entry)
target_link_libraries(parity_action_baker_entry PUBLIC parity_action_baker_support)
set_target_properties(parity_action_baker_entry PROPERTIES FOLDER Tools)
if(MINGW)
    target_link_options(parity_action_baker_entry INTERFACE -municode)
endif()
