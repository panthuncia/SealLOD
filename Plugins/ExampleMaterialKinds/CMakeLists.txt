# ExampleMaterialKinds: slab kinds defined outside the materials module and registered with it (P5b.5, OP8.1;
# docs/material/Materials_Module_Plan.md stage 11 and Materials_Overhaul_Plan.md §11.4 in BasicRenderer): the closure kinds
# EXTERNAL_DIFFUSE (Fujii Oren-Nayar, 16-byte record) and EXTERNAL_TWO_TONE (a two-colour diffuse, 32-byte record) and the
# Distribution extension EXAMPLE_BRUSH, each a CPU twin (src/) and HLSL (shaders/, included as "ExampleKindsShaders/...").
# SlabKindGenericTests runs the generic kind checks over every kind with them registered. A host stages the shaders with
# example_material_kinds_stage_shaders and calls example_kinds::RegisterExampleKinds (ExampleKinds.h) before its first shader
# compiles; BasicRenderer's demo does at startup.
add_library(ORGExampleMaterialKinds STATIC
    include/ExampleMaterialKinds/ExampleKinds.h
    include/ExampleMaterialKinds/ExternalDiffuse.h
    src/ExampleKinds.cpp
    src/ExternalDiffuse.cpp)
add_library(ORGExampleMaterialKinds::ExampleMaterialKinds ALIAS ORGExampleMaterialKinds)
set_target_properties(ORGExampleMaterialKinds PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(ORGExampleMaterialKinds PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ORGExampleMaterialKinds PUBLIC SlabCore PRIVATE ORGMaterials::Materials)
if(MSVC)
    target_compile_options(ORGExampleMaterialKinds PRIVATE /EHsc)
endif()

set(EXAMPLE_MATERIAL_KINDS_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/exampleBrush.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/externalDiffuse.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/externalTwoTone.hlsli")
target_sources(ORGExampleMaterialKinds PRIVATE ${EXAMPLE_MATERIAL_KINDS_SHADER_FILES})
set_source_files_properties(${EXAMPLE_MATERIAL_KINDS_SHADER_FILES} PROPERTIES HEADER_FILE_ONLY ON)
set_property(GLOBAL PROPERTY EXAMPLE_MATERIAL_KINDS_SHADER_FILES ${EXAMPLE_MATERIAL_KINDS_SHADER_FILES})
set_property(GLOBAL PROPERTY EXAMPLE_MATERIAL_KINDS_SHADER_DIR "${CMAKE_CURRENT_LIST_DIR}/shaders")

# example_material_kinds_stage_shaders(<target> <stage dir>): stages the kind's HLSL into <stage dir> before <target> builds.
function(example_material_kinds_stage_shaders target stage_dir)
    get_property(_files GLOBAL PROPERTY EXAMPLE_MATERIAL_KINDS_SHADER_FILES)
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_ExampleKindsShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_files} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${_files}
        COMMENT "Staging the example material kinds' shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_ExampleKindsShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_ExampleKindsShaders)
endfunction()

# The generic kind checks over every kind, the example kinds and the test kinds (tests/TestKinds.h, their HLSL in tests/TestKinds/)
# registered (CPU; BasicRenderer's SlabKindGenericGpuTests compares the HLSL twins on WARP).
add_executable(SlabKindGenericTests tests/SlabKindGenericTests.cpp tests/TestKinds.h)
target_link_libraries(SlabKindGenericTests PRIVATE ORGExampleMaterialKinds SlabTablesBaked)
set_target_properties(SlabKindGenericTests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
if(MSVC)
    target_compile_options(SlabKindGenericTests PRIVATE /EHsc)
endif()
add_test(NAME SlabKindGenericTests COMMAND SlabKindGenericTests)
