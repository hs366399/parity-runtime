add_executable(parity_mcp_loopback_tests LoopbackHttpTests.cpp ../unit/Test.h)
parity_configure_target(parity_mcp_loopback_tests)
target_include_directories(parity_mcp_loopback_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_mcp_loopback_tests PRIVATE Parity::Mcp httplib::httplib)
set_target_properties(parity_mcp_loopback_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

foreach(case_name IN ITEMS admissions lifecycle)
    add_test(NAME "parity.integration.mcp_http_${case_name}" COMMAND parity_mcp_loopback_tests "${case_name}")
    set_tests_properties("parity.integration.mcp_http_${case_name}" PROPERTIES LABELS integration TIMEOUT 20)
endforeach()

add_executable(parity_mcp_server_tests ServerTests.cpp ../unit/Test.h)
parity_configure_target(parity_mcp_server_tests)
target_include_directories(parity_mcp_server_tests PRIVATE "${Parity_SOURCE_DIR}/tests/unit")
target_link_libraries(parity_mcp_server_tests PRIVATE Parity::ManagedMcp parity_counter_service
    httplib::httplib parity_json)
set_target_properties(parity_mcp_server_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
foreach(case_name IN ITEMS protocol discovery dispatch policy native_queue managed_lifecycle)
    add_test(NAME "parity.integration.mcp_${case_name}" COMMAND parity_mcp_server_tests "${case_name}")
    set_tests_properties("parity.integration.mcp_${case_name}" PROPERTIES LABELS integration TIMEOUT 25)
endforeach()

add_executable(parity_mcp_parser_corpus ParserCorpus.cpp ../unit/Test.h
    ../../src/mcp/Rpc.h ../../src/mcp/Rpc.cpp)
parity_configure_target(parity_mcp_parser_corpus)
target_include_directories(parity_mcp_parser_corpus PRIVATE
    "${Parity_SOURCE_DIR}/tests/unit" "${Parity_SOURCE_DIR}/src/mcp")
target_link_libraries(parity_mcp_parser_corpus PRIVATE Parity::Actions parity_json)
set_target_properties(parity_mcp_parser_corpus PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")
add_test(NAME parity.integration.mcp_parser_corpus COMMAND parity_mcp_parser_corpus)
set_tests_properties(parity.integration.mcp_parser_corpus PROPERTIES LABELS integration TIMEOUT 20)

if(PARITY_BUILD_MCP_FUZZER)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
       OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU"
       OR CMAKE_CROSSCOMPILING OR NOT PARITY_SANITIZER STREQUAL "none")
        message(FATAL_ERROR "MCP fuzzing requires a separate native Clang GNU-driver build.")
    endif()
    if(WIN32 AND (PARITY_BUILD_SHARED OR NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL "MultiThreaded"))
        message(FATAL_ERROR
            "Windows libFuzzer requires static Parity and -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded.")
    endif()
    add_executable(parity_mcp_parser_fuzzer ParserFuzzer.cpp ../../src/mcp/Rpc.h ../../src/mcp/Rpc.cpp)
    parity_configure_target(parity_mcp_parser_fuzzer)
    target_include_directories(parity_mcp_parser_fuzzer PRIVATE "${Parity_SOURCE_DIR}/src/mcp")
    target_link_libraries(parity_mcp_parser_fuzzer PRIVATE Parity::Actions parity_json)
    target_compile_options(parity_mcp_parser_fuzzer PRIVATE
        -fsanitize=fuzzer,address -fno-omit-frame-pointer)
    target_link_options(parity_mcp_parser_fuzzer PRIVATE -fsanitize=fuzzer,address)
    if(WIN32)
        # Match the STL annotation ABI of the shipped libFuzzer and linked static libraries.
        target_compile_definitions(parity_mcp_parser_fuzzer PRIVATE
            _DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION _DISABLE_OPTIONAL_ANNOTATION)
    endif()
    set_target_properties(parity_mcp_parser_fuzzer PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${Parity_BINARY_DIR}")

    set(parser_corpus "${CMAKE_CURRENT_BINARY_DIR}/fuzz-corpus")
    configure_file(ParserSeed.json "${parser_corpus}/initialize.json" COPYONLY)
    add_test(NAME parity.integration.mcp_parser_fuzzer
        COMMAND parity_mcp_parser_fuzzer -runs=10000 -max_len=65536 -seed=1610
            "-artifact_prefix=${CMAKE_CURRENT_BINARY_DIR}/" "${parser_corpus}")
    set_tests_properties(parity.integration.mcp_parser_fuzzer PROPERTIES LABELS integration TIMEOUT 60)
endif()

if(NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    foreach(case_name IN ITEMS limits conformance counter slow_header)
        add_test(NAME "parity.integration.mcp_independent_${case_name}"
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/CounterClient.py"
                "$<TARGET_FILE:parity_mcp_counter_host>" "${case_name}")
        set_tests_properties("parity.integration.mcp_independent_${case_name}"
            PROPERTIES LABELS integration TIMEOUT 30)
    endforeach()
    if(TARGET parity_cli_counter AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        foreach(case_name IN ITEMS combined service)
            add_test(NAME "parity.integration.mcp_managed_${case_name}"
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/ManagedCounterClient.py"
                    "$<TARGET_FILE:parity_cli_counter>" "${case_name}")
            set_tests_properties("parity.integration.mcp_managed_${case_name}"
                PROPERTIES LABELS integration TIMEOUT 35)
        endforeach()
    endif()
    if(TARGET parity_cli_entry_fixture AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        set(governed_cases revision jobs agent_fixture)
        if(WIN32)
            list(APPEND governed_cases resources)
        endif()
        foreach(case_name IN LISTS governed_cases)
            add_test(NAME "parity.integration.mcp_governed_${case_name}"
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/GovernedClient.py"
                    "$<TARGET_FILE:parity_cli_entry_fixture>" "${case_name}")
            set_tests_properties("parity.integration.mcp_governed_${case_name}" PROPERTIES
                LABELS integration TIMEOUT 35)
        endforeach()
    endif()
endif()

set(probes)
set(windows_first "#include <windows.h>\n")
foreach(header IN ITEMS Export LoopbackHttp ManagedServer Protocol Server)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.cpp")
    file(GENERATE OUTPUT "${probe}" CONTENT "#include <Parity/Mcp/${header}.h>\n")
    list(APPEND probes "${probe}")
    string(APPEND windows_first "#include <Parity/Mcp/${header}.h>\n")
endforeach()
if(WIN32)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/headers/WindowsFirst.cpp")
    file(GENERATE OUTPUT "${probe}" CONTENT "${windows_first}")
    list(APPEND probes "${probe}")
endif()
add_library(parity_mcp_header_checks OBJECT ${probes})
parity_configure_target(parity_mcp_header_checks)
target_link_libraries(parity_mcp_header_checks PRIVATE Parity::Mcp)
set_target_properties(parity_mcp_header_checks PROPERTIES UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
