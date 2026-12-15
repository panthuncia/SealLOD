# ExampleContributor: a surface contributor outside the materials module (OP8.4; BasicRenderer's
# docs/material/Materials_Overhaul_Plan.md §11.4): analytic spheres a compute pass ray casts and writes into the canonical
# surface with a material program, storing a full surface (closures under a coat, with a record) where the program gives one.
# See include/ExampleContributor/ExampleContributor.h.
#
# Target ORGExampleContributor::ExampleContributor: the pass (MakeExtension). Its C++ includes OpenRenderGraph, ORGModuleServices
# and its own headers; it links no materials library (the host compiles the programs). A host stages the shaders with
# example_contributor_stage_shaders and registers the folder as the "ExampleContributorShaders/" include prefix before its first
# shader compiles, and implements the module's view interface (example.contributor.view) under "ExampleContributorHost/".
add_library(ORGExampleContributor STATIC
    include/ExampleContributor/ExampleContributor.h
    src/ExampleContributor.cpp)
add_library(ORGExampleContributor::ExampleContributor ALIAS ORGExampleContributor)
set_target_properties(ORGExampleContributor PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(ORGExampleContributor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ORGExampleContributor PUBLIC OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(ORGExampleContributor PRIVATE /Zc:preprocessor /EHsc)
endif()

set(EXAMPLE_CONTRIBUTOR_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/exampleContributor.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/exampleContributorProgramHost.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/exampleContributorView.hlsli")
target_sources(ORGExampleContributor PRIVATE ${EXAMPLE_CONTRIBUTOR_SHADER_FILES})
set_source_files_properties(${EXAMPLE_CONTRIBUTOR_SHADER_FILES} PROPERTIES HEADER_FILE_ONLY ON)
set_property(GLOBAL PROPERTY EXAMPLE_CONTRIBUTOR_SHADER_FILES ${EXAMPLE_CONTRIBUTOR_SHADER_FILES})

# example_contributor_stage_shaders(<target> <stage dir>): stages the shaders into <stage dir> before <target> builds.
function(example_contributor_stage_shaders target stage_dir)
    get_property(_files GLOBAL PROPERTY EXAMPLE_CONTRIBUTOR_SHADER_FILES)
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_ExampleContributorShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_files} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${_files}
        COMMENT "Staging the example contributor's shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_ExampleContributorShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_ExampleContributorShaders)
endfunction()

# The boundary: nothing here includes a host's or another module's headers or names a host resource.
add_test(NAME ExampleContributorModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}" "-DEXAMPLE_CONTRIBUTOR_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_DIR}/cmake/ExampleContributorModuleBoundaryAudit.cmake")
