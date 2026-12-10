include_guard(GLOBAL)

# The exporter is a native executable linked to one application's descriptor provider.
# The target publishes its build-tree file through the PARITY_MANIFEST_OUTPUT property.
function(parity_add_action_manifest target)
    cmake_parse_arguments(PARSE_ARGV 1 manifest "" "EXPORTER" "DEPENDS")
    if(manifest_UNPARSED_ARGUMENTS OR manifest_KEYWORDS_MISSING_VALUES OR NOT manifest_EXPORTER)
        message(FATAL_ERROR "parity_add_action_manifest requires EXPORTER and supports optional DEPENDS")
    endif()
    if(CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "ActionBaker requires a separate native host build of the descriptor provider.")
    endif()
    if(NOT TARGET "${manifest_EXPORTER}")
        message(FATAL_ERROR "Unknown ActionBaker exporter target '${manifest_EXPORTER}'")
    endif()
    get_target_property(exporter_type "${manifest_EXPORTER}" TYPE)
    if(NOT exporter_type STREQUAL "EXECUTABLE")
        message(FATAL_ERROR "ActionBaker exporter '${manifest_EXPORTER}' must be an executable")
    endif()

    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    set(finalizer "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/action_baker/action_manifest.py")
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/manifests/$<CONFIG>")
    set(output "${directory}/${target}.json")
    set(payload "${directory}/${target}.payload.json")
    set(reference "${directory}/${target}.md")
    add_custom_command(OUTPUT "${output}" "${reference}" "${payload}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${directory}"
        COMMAND "$<TARGET_FILE:${manifest_EXPORTER}>" --output "${payload}"
        COMMAND "${Python3_EXECUTABLE}" "${finalizer}" finalize
            "${payload}" "${output}" "${reference}"
        DEPENDS "${manifest_EXPORTER}" "${finalizer}" ${manifest_DEPENDS}
        VERBATIM)
    add_custom_target("${target}" ALL DEPENDS "${output}" "${reference}" "${payload}")
    set_target_properties("${target}" PROPERTIES
        FOLDER "Build Utilities"
        PARITY_MANIFEST_OUTPUT "${output}"
        PARITY_MANIFEST_PAYLOAD "${payload}"
        PARITY_MANIFEST_REFERENCE "${reference}")
endfunction()
