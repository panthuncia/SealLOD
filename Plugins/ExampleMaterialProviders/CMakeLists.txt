# ExampleMaterialProviders: material providers supplied from outside the materials module (OP8.3; BasicRenderer's
# docs/material/Materials_Overhaul_Plan.md §11.4): a Function provider (example.ripple), a world-planar resource view written by
# the module's own compute pass (example.wetness) and a named geometry stream (example.mask), declared in a provider library
# (shaders/example_providers.mtlx) a host registers with its materials registry. See include/ExampleMaterialProviders/ExampleProviders.h.
#
# Target ORGExampleMaterialProviders::ExampleMaterialProviders: the wetness pass and its exports (MakeExtension), the CPU twins.
# Its C++ includes OpenRenderGraph, ORGModuleServices and its own headers; it links no materials library. A host stages the
# shaders and the library with example_providers_stage_shaders and registers the folder as the "ExampleProvidersShaders/"
# include prefix before its first shader compiles; BasicRenderer's demo does at startup.
add_library(ORGExampleMaterialProviders STATIC
    include/ExampleMaterialProviders/ExampleProviderTwins.h
    include/ExampleMaterialProviders/ExampleProviders.h
    src/ExampleProviders.cpp)
add_library(ORGExampleMaterialProviders::ExampleMaterialProviders ALIAS ORGExampleMaterialProviders)
set_target_properties(ORGExampleMaterialProviders PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(ORGExampleMaterialProviders PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ORGExampleMaterialProviders PUBLIC OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(ORGExampleMaterialProviders PRIVATE /Zc:preprocessor /EHsc)
endif()

set(EXAMPLE_PROVIDERS_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/exampleProviders.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/exampleWetness.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/example_providers.mtlx"
    # Its serialized form, which a host without MaterialX reads (the materials module's MaterialsProviderLibraries writes it).
    "${CMAKE_CURRENT_LIST_DIR}/shaders/example_providers.mtlx.bin")
target_sources(ORGExampleMaterialProviders PRIVATE ${EXAMPLE_PROVIDERS_SHADER_FILES})
set_source_files_properties(${EXAMPLE_PROVIDERS_SHADER_FILES} PROPERTIES HEADER_FILE_ONLY ON)
set_property(GLOBAL PROPERTY EXAMPLE_PROVIDERS_SHADER_FILES ${EXAMPLE_PROVIDERS_SHADER_FILES})

# example_providers_stage_shaders(<target> <stage dir>): stages the shaders and the provider library into <stage dir> before
# <target> builds.
function(example_providers_stage_shaders target stage_dir)
    get_property(_files GLOBAL PROPERTY EXAMPLE_PROVIDERS_SHADER_FILES)
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_ExampleProvidersShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_files} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${_files}
        COMMENT "Staging the example material providers' shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_ExampleProvidersShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_ExampleProvidersShaders)
endfunction()

# The library reads as the module declares it, and the CPU twins (ExampleProviderTwins.h; the test reads the library through the
# materials module, as a host does).
add_executable(ExampleProvidersTests tests/ExampleProvidersTests.cpp include/ExampleMaterialProviders/ExampleProviderTwins.h)
target_include_directories(ExampleProvidersTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ExampleProvidersTests PRIVATE ORGMaterials::Materials SlabCore)
set_target_properties(ExampleProvidersTests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
if(MSVC)
    target_compile_options(ExampleProvidersTests PRIVATE /EHsc)
endif()
add_test(NAME ExampleProvidersTests COMMAND ExampleProvidersTests "${CMAKE_CURRENT_LIST_DIR}/shaders/example_providers.mtlx")

# The boundary: nothing here includes a host's or another module's headers or names a host resource.
add_test(NAME ExampleProvidersModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}" "-DEXAMPLE_PROVIDERS_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_DIR}/cmake/ExampleProvidersModuleBoundaryAudit.cmake")
