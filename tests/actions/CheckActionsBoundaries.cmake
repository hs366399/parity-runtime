cmake_minimum_required(VERSION 3.25)

include("${link_graph}")
set(expected_interface "Parity::Core;Threads::Threads")
if(NOT direct_links STREQUAL "Parity::Core;Threads::Threads"
        OR NOT public_links STREQUAL expected_interface OR NOT injected_links STREQUAL "")
    message(FATAL_ERROR
        "Actions must depend only on Core and system threads. Found direct '${direct_links}', public '${public_links}', injected '${injected_links}'.")
endif()
if(NOT counter_service_links STREQUAL "Parity::Actions"
        OR NOT counter_service_public_links STREQUAL "Parity::Actions"
        OR NOT counter_service_injected_links STREQUAL ""
        OR NOT counter_tests_links STREQUAL "parity_counter_service")
    message(FATAL_ERROR "Counter service and its low-level tests must depend only on Actions.")
endif()
if(counter_console_enabled AND
        NOT counter_console_links STREQUAL "parity_counter_service;Parity::ManagedApp;Parity::Entry")
    message(FATAL_ERROR "The Counter executable must use the Actions-only service with managed composition and Entry.")
endif()

set(include_dir "${source_dir}/include")
file(GLOB_RECURSE headers LIST_DIRECTORIES FALSE "${include_dir}/Parity/Actions/*.h")
foreach(header IN LISTS headers)
    cmake_path(RELATIVE_PATH header BASE_DIRECTORY "${include_dir}" OUTPUT_VARIABLE include_name)
    if(NOT include_name IN_LIST probed_headers)
        message(SEND_ERROR "Actions header lacks a standalone compile probe: ${include_name}")
    endif()
endforeach()

file(GLOB_RECURSE sources LIST_DIRECTORIES FALSE
    "${source_dir}/src/actions/*.h" "${source_dir}/src/actions/*.cpp")
set(allowed_includes algorithm array atomic bit charconv chrono cmath concepts cstddef cstdint cstring filesystem functional future limits memory mutex new optional
    span stdexcept stop_token string string_view thread tuple type_traits typeindex typeinfo unordered_map utility
    variant vector Parity/Core/Assert.h Parity/Core/Delegate.h Parity/Core/Detail/OwnerThread.h
    Parity/Core/Event.h
    Parity/Core/Detail/Utf8.h
    Parity/Core/Log.h Parity/Core/Result.h ActionRuntimeCodec.h ${probed_headers})
foreach(source IN LISTS headers sources)
    file(STRINGS "${source}" includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")
    foreach(directive IN LISTS includes)
        string(REGEX MATCH "[<\"]([^>\"]+)[>\"]" include_match "${directive}")
        if(NOT CMAKE_MATCH_1 IN_LIST allowed_includes)
            message(SEND_ERROR "${source} has an unexpected include: ${include_match}")
        endif()
    endforeach()
endforeach()
