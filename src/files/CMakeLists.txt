set(files_sources FileBrowser.cpp RootedFiles.cpp)
set(files_headers
    "${Parity_SOURCE_DIR}/include/Parity/Files/Export.h"
    "${Parity_SOURCE_DIR}/include/Parity/Files/FileBrowser.h"
    "${Parity_SOURCE_DIR}/include/Parity/Files/RootedFiles.h")
if(PARITY_BUILD_SHARED)
    add_library(parity_files SHARED ${files_sources} ${files_headers})
    target_compile_definitions(parity_files PUBLIC PARITY_FILES_SHARED PRIVATE PARITY_FILES_BUILDING_LIBRARY)
    set_target_properties(parity_files PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_files STATIC ${files_sources} ${files_headers})
endif()
add_library(Parity::Files ALIAS parity_files)
parity_configure_library(parity_files)
target_link_libraries(parity_files PUBLIC Parity::Core PRIVATE Threads::Threads)
set_target_properties(parity_files PROPERTIES FOLDER Framework RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

add_library(parity_resource_grants STATIC LocalResourceGrants.cpp
    "${Parity_SOURCE_DIR}/include/Parity/Resources/LocalResourceGrants.h")
add_library(Parity::ResourceGrants ALIAS parity_resource_grants)
parity_configure_library(parity_resource_grants)
target_link_libraries(parity_resource_grants PUBLIC Parity::Files Parity::Actions)
set_target_properties(parity_resource_grants PROPERTIES FOLDER Framework)
