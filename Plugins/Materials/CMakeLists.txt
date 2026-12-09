# ORGMaterials: the materials module (docs/material/Materials_Module_Plan.md in BasicRenderer). It builds as a subdirectory of a
# host (BasicRenderer adds it) or on its own.
#
# SlabCore (SlabCore/): the slab material language's CPU side: graph, validation, compiler, kinds and their CPU twins, the f64
# reference, the storage encoding and the lookup tables. No renderer, no GPU.
#
# Target ORGMaterials::Materials (include/Materials/): what a host links: the module's names (shader and host prefixes, resource
# names) and the lookup tables it uploads. Its C++ includes SlabCore and its own headers; its shaders (shaders/) include each
# other through the "MaterialsShaders/" prefix, the module ABI (ORGModuleServices/) and the host's interface implementations
# ("MaterialsHost/").
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(ORGMaterials LANGUAGES C CXX)
    enable_testing()
    # Standalone, OpenRenderGraph and ORGModuleServices come from source trees: by default the in-tree copies beside Plugins/
    # (the module lives in BasicRenderer's repository until it gets its own), and SlabCore's openpbr-bsdf likewise.
    set(ORGMATERIALS_OPENRENDERGRAPH_DIR "${CMAKE_CURRENT_LIST_DIR}/../../OpenRenderGraph" CACHE PATH "OpenRenderGraph source tree")
    set(ORGMATERIALS_MODULE_SERVICES_DIR "${CMAKE_CURRENT_LIST_DIR}/../../ORGModuleServices" CACHE PATH "ORGModuleServices source tree")
    if(NOT TARGET OpenRenderGraph::OpenRenderGraph)
        add_subdirectory("${ORGMATERIALS_OPENRENDERGRAPH_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/OpenRenderGraph")
    endif()
    if(NOT TARGET ORGModuleServices::ORGModuleServices)
        add_subdirectory("${ORGMATERIALS_MODULE_SERVICES_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/ORGModuleServices")
    endif()
endif()

add_subdirectory(SlabCore)

add_library(ORGMaterials STATIC
    include/Materials/ClosureLighting.h
    include/Materials/MaterialBindingSpans.h
    include/Materials/MaterialEvaluation.h
    include/Materials/MaterialKinds.h
    include/Materials/MaterialPrograms.h
    include/Materials/Materials.h
    include/Materials/SlabProgramRegistry.h
    include/Materials/SurfaceContract.h
    src/MaterialBindingSpans.cpp
    src/MaterialEvaluation.cpp
    src/MaterialKinds.cpp
    src/MaterialPrograms.cpp
    src/Materials.cpp
    src/SlabProgramRegistry.cpp
    src/SurfaceContract.cpp)
add_library(ORGMaterials::Materials ALIAS ORGMaterials)
set_target_properties(ORGMaterials PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(ORGMaterials PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ORGMaterials PUBLIC SlabCore PRIVATE SlabTablesBaked)
# The surface contract and the closure-lighting declarations create and declare graph resources (OpenRenderGraph) and register
# the contributor interface (ORGModuleServices). A host adds both before the module.
if(NOT TARGET OpenRenderGraph::OpenRenderGraph OR NOT TARGET ORGModuleServices::ORGModuleServices)
    message(FATAL_ERROR "ORGMaterials needs OpenRenderGraph::OpenRenderGraph and ORGModuleServices::ORGModuleServices")
endif()
target_link_libraries(ORGMaterials PUBLIC OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(ORGMaterials PRIVATE /Zc:preprocessor /EHsc)
endif()

# The shaders. A host compiles them at run time from the folder materials_stage_module_shaders stages them into, registered as the
# "MaterialsShaders/" include prefix:
#   <dir>/include/   the closure and surface headers (slab*.hlsli), material input evaluation and the surface built from it (materialInputs, materialSurface), the host interfaces (materialTextures, materialDebug, materialGeometry), MaterialGpuTypes.h (shared with the C++)
set(MATERIALS_SHADER_INCLUDE_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialClassification.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialDebug.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialEvaluation.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialGeometry.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialInputs.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialPrefixScan.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialSurface.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialSurfaceWrite.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/materialTextures.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabBindingSpan.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabClosureEval.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabClosureFuzz.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabClosureSlab.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabCompose.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabCoverDielectric.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabCoverFuzz.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabGlint.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabKinds.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabStorage.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabSurface.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabTableLoads.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabTables.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabTemplateIds.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabTemplates.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabTypes.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/slabVariantGlint.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/include/Materials/MaterialGpuTypes.h")
# The module's own shaders (its passes' entry points), staged at the root of the shader folder.
set(MATERIALS_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/materialClassify.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/materialEvaluate.hlsl")
# The registered kinds' dispatch with none registered (P5b.5; SlabCore's GenerateRegisteredKindsHlsl, which SlabSurfaceTests checks
# it against): staged beside the module's shader folder in MaterialsKinds/, the kKindsShaderPrefix root a host registers when no
# module registered a kind (MaterialKinds.h).
set(MATERIALS_KINDS_STUB_FILES "${CMAKE_CURRENT_LIST_DIR}/shaders/kinds/slabRegisteredKinds.hlsli")
target_sources(ORGMaterials PRIVATE ${MATERIALS_SHADER_INCLUDE_FILES} ${MATERIALS_SHADER_FILES} ${MATERIALS_KINDS_STUB_FILES})
set_source_files_properties(${MATERIALS_SHADER_INCLUDE_FILES} ${MATERIALS_SHADER_FILES} ${MATERIALS_KINDS_STUB_FILES} PROPERTIES HEADER_FILE_ONLY ON)
# Global properties, because hosts call materials_stage_module_shaders from their own directories.
set_property(GLOBAL PROPERTY MATERIALS_SHADER_INCLUDE_FILES ${MATERIALS_SHADER_INCLUDE_FILES})
set_property(GLOBAL PROPERTY MATERIALS_SHADER_FILES ${MATERIALS_SHADER_FILES})
set_property(GLOBAL PROPERTY MATERIALS_KINDS_STUB_FILES ${MATERIALS_KINDS_STUB_FILES})

# materials_stage_module_shaders(<target> <stage dir>): stages the shaders into <stage dir> before <target> builds, and the
# registered kinds' stub into MaterialsKinds/ beside it.
function(materials_stage_module_shaders target stage_dir)
    get_property(MATERIALS_SHADER_INCLUDE_FILES GLOBAL PROPERTY MATERIALS_SHADER_INCLUDE_FILES)
    get_property(MATERIALS_SHADER_FILES GLOBAL PROPERTY MATERIALS_SHADER_FILES)
    get_property(MATERIALS_KINDS_STUB_FILES GLOBAL PROPERTY MATERIALS_KINDS_STUB_FILES)
    get_filename_component(_root "${stage_dir}" DIRECTORY)
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_MaterialsShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/include"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MATERIALS_SHADER_INCLUDE_FILES} "${stage_dir}/include"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MATERIALS_SHADER_FILES} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_root}/MaterialsKinds"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${MATERIALS_KINDS_STUB_FILES} "${_root}/MaterialsKinds"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${MATERIALS_SHADER_INCLUDE_FILES} ${MATERIALS_SHADER_FILES} ${MATERIALS_KINDS_STUB_FILES}
        COMMENT "Staging the materials module's shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_MaterialsShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_MaterialsShaders)
endfunction()

# The program model's CPU tests: no device and no host. They compile the sources they test, so they do not link the graph-facing
# library.
add_executable(SlabProgramRegistryTests tests/SlabProgramRegistryTests.cpp src/SlabProgramRegistry.cpp)
add_executable(MaterialBindingSpanTests tests/MaterialBindingSpanTests.cpp src/MaterialBindingSpans.cpp)
foreach(_test SlabProgramRegistryTests MaterialBindingSpanTests)
    target_include_directories(${_test} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    set_target_properties(${_test} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    if(MSVC)
        target_compile_options(${_test} PRIVATE /EHsc)
    endif()
    add_test(NAME ${_test} COMMAND ${_test})
endforeach()

# The boundary: nothing here includes a host's headers or names a host resource.
add_test(NAME MaterialsModuleOwnBoundaryAudit
    COMMAND "${CMAKE_COMMAND}" "-DMATERIALS_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_DIR}/cmake/MaterialsModuleOwnBoundaryAudit.cmake")

# MaterialX, import side only (docs/material/Materials_Overhaul_Plan.md §3.0, OD14): brlib (libraries/brlib/), the surface node
# library as MaterialX node definitions, the fixture documents (fixtures/mtlx/) and MaterialsMtlxValidate, which loads MaterialX's
# data libraries, brlib and a document and runs MaterialX's validate(). Needs the MaterialXFormat target, which a host provides
# (BasicRenderer: BASICRENDERER_WITH_MATERIALX, cmake/MaterialX.cmake); without it these are skipped. SlabCore and ORGMaterials
# never link MaterialX: the check below fails the configure if either names it.
set(MATERIALS_BRLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libraries/brlib")
set(MATERIALS_BRLIB_FILES "${MATERIALS_BRLIB_DIR}/brlib_defs.mtlx")
if(TARGET MaterialXFormat)
    get_target_property(_materials_mtlx_libraries MaterialXCore MATERIALX_LIBRARIES_DIR)
    add_executable(MaterialsMtlxValidate tools/MaterialsMtlxValidate.cpp)
    target_link_libraries(MaterialsMtlxValidate PRIVATE MaterialXFormat)
    target_sources(MaterialsMtlxValidate PRIVATE ${MATERIALS_BRLIB_FILES})
    set_source_files_properties(${MATERIALS_BRLIB_FILES} PROPERTIES HEADER_FILE_ONLY ON)
    set_target_properties(MaterialsMtlxValidate PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(MSVC)
        target_compile_options(MaterialsMtlxValidate PRIVATE /EHsc)
    endif()

    # The fixture set (fixtures/mtlx/README.md): one capability per document, and the standard surface shaders.
    set(MATERIALS_MTLX_FIXTURES
        mix3_kinds.mtlx
        layer_over_mix.mtlx
        computed_uvs.mtlx
        vertex_color_routing.mtlx
        blended_normal.mtlx
        programmable_coverage.mtlx
        custom_node.mtlx
        field_surface.mtlx
        over_budget.mtlx
        runtime_mixover.mtlx
        runtime_layerover.mtlx
        std_open_pbr_surface.mtlx
        std_standard_surface.mtlx
        std_gltf_pbr.mtlx
        std_usd_preview_surface.mtlx
        mapping_input_classes.mtlx
        mapping_uv_orientation.mtlx
        mapping_colorspaces.mtlx
        mapping_units.mtlx
        mapping_geomprops.mtlx
        mapping_filenames.mtlx
        mapping_versions.mtlx
        mapping_upgrade_138.mtlx
        numeric_edges.mtlx
        derivative_rules.mtlx
        pom_texture_handle.mtlx)
    list(TRANSFORM MATERIALS_MTLX_FIXTURES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mtlx/")
    set(_materials_mtlx_args --mtlx-libraries "${_materials_mtlx_libraries}" --brlib "${MATERIALS_BRLIB_DIR}")
    add_test(NAME MaterialsMtlxFixtureTests COMMAND MaterialsMtlxValidate ${_materials_mtlx_args} ${MATERIALS_MTLX_FIXTURES})
    # The validator must reject broken documents, or the test above proves nothing: one test per document, each expected to fail.
    foreach(_invalid unknown_node type_mismatch)
        add_test(NAME MaterialsMtlxRejects_${_invalid}
            COMMAND MaterialsMtlxValidate ${_materials_mtlx_args} "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mtlx/invalid/${_invalid}.mtlx")
        set_tests_properties(MaterialsMtlxRejects_${_invalid} PROPERTIES WILL_FAIL TRUE)
    endforeach()

    # The loader (docs/material/Materials_Graph_IR.md §10): a MaterialX document to one MaterialGraph per material. Import side:
    # it links MaterialX; SlabCore and ORGMaterials do not.
    add_library(ORGMaterialsMtlx STATIC
        include/Materials/MaterialsMtlx.h
        src/mtlx/MaterialsMtlxLoader.cpp)
    add_library(ORGMaterials::MaterialsMtlx ALIAS ORGMaterialsMtlx)
    target_include_directories(ORGMaterialsMtlx PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(ORGMaterialsMtlx PUBLIC SlabCore PRIVATE MaterialXFormat)
    set_target_properties(ORGMaterialsMtlx PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    # Every fixture loads, validates, links and evaluates in the reference; the mapping rows; the invalid documents. With
    # --testsuite: MaterialX's own stdlib test documents, every value output evaluated.
    add_executable(MaterialsMtlxLoadTests tests/MaterialsMtlxLoadTests.cpp)
    target_link_libraries(MaterialsMtlxLoadTests PRIVATE ORGMaterialsMtlx SlabTablesBaked)
    set_target_properties(MaterialsMtlxLoadTests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    # The compiler on the fixtures and MaterialX's test suite (docs/material/Materials_Compiler.md): every material and value
    # graph compiles, and its program with its instance data evaluates as the source does.
    add_executable(MaterialCompilerFixtureTests tests/MaterialCompilerFixtureTests.cpp)
    target_link_libraries(MaterialCompilerFixtureTests PRIVATE ORGMaterialsMtlx SlabTablesBaked)
    set_target_properties(MaterialCompilerFixtureTests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    # Compiles documents and prints each program's report, as text or JSON (docs/material/Materials_Compiler.md §10).
    add_executable(MaterialsCompileReport tools/MaterialsCompileReport.cpp)
    target_link_libraries(MaterialsCompileReport PRIVATE ORGMaterialsMtlx SlabTablesBaked)
    set_target_properties(MaterialsCompileReport PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    foreach(_target ORGMaterialsMtlx MaterialsMtlxLoadTests MaterialCompilerFixtureTests MaterialsCompileReport)
        target_compile_definitions(${_target} PRIVATE NOMINMAX)
        if(MSVC)
            target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc)
        endif()
    endforeach()
    add_test(NAME MaterialsMtlxLoadTests
        COMMAND MaterialsMtlxLoadTests ${_materials_mtlx_args} --invalid "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mtlx/invalid" ${MATERIALS_MTLX_FIXTURES})
    get_filename_component(_materials_mtlx_root "${_materials_mtlx_libraries}" DIRECTORY)
    add_test(NAME MaterialsMtlxTestSuite
        COMMAND MaterialsMtlxLoadTests ${_materials_mtlx_args} --testsuite "${_materials_mtlx_root}/resources/Materials/TestSuite/stdlib")
    add_test(NAME MaterialCompilerFixtureTests COMMAND MaterialCompilerFixtureTests ${_materials_mtlx_args} ${MATERIALS_MTLX_FIXTURES})
    add_test(NAME MaterialsCompileReportSmoke
        COMMAND MaterialsCompileReport ${_materials_mtlx_args} --json "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mtlx/over_budget.mtlx")
    add_test(NAME MaterialCompilerTestSuite
        COMMAND MaterialCompilerFixtureTests ${_materials_mtlx_args} --testsuite "${_materials_mtlx_root}/resources/Materials/TestSuite/stdlib")
endif()
foreach(_target SlabCore ORGMaterials)
    get_target_property(_links ${_target} LINK_LIBRARIES)
    if(_links MATCHES "MaterialX")
        message(FATAL_ERROR "${_target} links MaterialX (${_links}); MaterialX is an import-side dependency only (OD14)")
    endif()
endforeach()
