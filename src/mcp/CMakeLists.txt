set(headers
    "${Parity_SOURCE_DIR}/include/Parity/Mcp/Export.h"
    "${Parity_SOURCE_DIR}/include/Parity/Mcp/LoopbackHttp.h"
    "${Parity_SOURCE_DIR}/include/Parity/Mcp/Protocol.h"
    "${Parity_SOURCE_DIR}/include/Parity/Mcp/Server.h"
    DeadlineHttp.h Rpc.h)
set(sources DeadlineHttp.cpp LoopbackHttp.cpp Rpc.cpp Server.cpp)
if(PARITY_BUILD_SHARED)
    add_library(parity_mcp SHARED ${sources} ${headers})
    target_compile_definitions(parity_mcp PUBLIC PARITY_MCP_SHARED PRIVATE PARITY_MCP_BUILDING_LIBRARY)
    set_target_properties(parity_mcp PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(parity_mcp STATIC ${sources} ${headers})
endif()
add_library(Parity::Mcp ALIAS parity_mcp)
parity_configure_library(parity_mcp)
target_link_libraries(parity_mcp PUBLIC Parity::Actions
    PRIVATE "$<BUILD_INTERFACE:httplib::httplib;parity_json>"
        "$<INSTALL_INTERFACE:Threads::Threads;$<$<PLATFORM_ID:Windows>:ws2_32;crypt32>>")
set_target_properties(parity_mcp PROPERTIES FOLDER Framework
    RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

add_library(parity_managed_mcp STATIC ManagedServer.cpp
    "${Parity_SOURCE_DIR}/include/Parity/Mcp/ManagedServer.h")
add_library(Parity::ManagedMcp ALIAS parity_managed_mcp)
parity_configure_library(parity_managed_mcp)
target_link_libraries(parity_managed_mcp PUBLIC Parity::Mcp Parity::ManagedApp)
set_target_properties(parity_managed_mcp PROPERTIES FOLDER Framework)
