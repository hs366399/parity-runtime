function(parity_check_action_definition_compile case_name diagnostic)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(definition)
    if(NOT case_name STREQUAL "VALID")
        set(definition COMPILE_DEFINITIONS "-DPARITY_ACTION_PROBE_${case_name}")
    endif()
    try_compile(compiled
        SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ActionDefinitionCompile.cpp"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${Parity_SOURCE_DIR}/include"
        ${definition}
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO
        NO_CACHE OUTPUT_VARIABLE output)
    if(diagnostic STREQUAL "")
        if(NOT compiled)
            message(FATAL_ERROR "The valid typed action control failed to compile:\n${output}")
        endif()
    elseif(compiled OR NOT output MATCHES "${diagnostic}")
        message(FATAL_ERROR "Typed action probe ${case_name} did not emit '${diagnostic}':\n${output}")
    endif()
    message(STATUS "Typed action compile probe ${case_name} passed")
endfunction()

parity_check_action_definition_compile(VALID "")
parity_check_action_definition_compile(UNSUPPORTED "Unsupported action argument codec")
parity_check_action_definition_compile(WRONG_NUMBER "Action handler must match the declared signature")
parity_check_action_definition_compile(MUTABLE_REFERENCE "Action handler must match the declared signature")
parity_check_action_definition_compile(WRONG_CONTEXT "Context action handler must match the declared signature")
parity_check_action_definition_compile(WRONG_RECEIVER_ARGUMENT "Action binding handler must match the declared signature and receiver")
parity_check_action_definition_compile(WRONG_RECEIVER_CONTEXT "Action binding handler must match the declared signature and receiver")
