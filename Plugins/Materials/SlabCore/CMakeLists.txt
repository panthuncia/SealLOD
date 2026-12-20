# SlabCore (in the materials module, Plugins/Materials): the slab material language's CPU side: the authored graph, validation, program identity and the
# double-precision reference model the GPU evaluator is tested against. No renderer, no GPU.
# See docs/material/Slab_Implementation_Plan.md.

cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED PROJECT_NAME)
    # Standalone configure, for quick iteration: cmake -S SlabCore -B <dir>
    project(SlabCore LANGUAGES CXX)
    enable_testing()
endif()

add_library(SlabCore STATIC
    "include/SlabCore/MaterialCompiler.h"
    "include/SlabCore/MaterialCoverage.h"
    "include/SlabCore/MaterialDerivatives.h"
    "include/SlabCore/MaterialFeedback.h"
    "include/SlabCore/MaterialFold.h"
    "include/SlabCore/MaterialGraph.h"
    "include/SlabCore/MaterialGraphSerial.h"
    "include/SlabCore/MaterialHlsl.h"
    "include/SlabCore/MaterialLibrary.h"
    "include/SlabCore/MaterialLibraryFunctions.h"
    "include/SlabCore/MaterialNodeImport.h"
    "include/SlabCore/MaterialNodeDefs.h"
    "include/SlabCore/MaterialProcedurals.h"
    "include/SlabCore/MaterialSurfaceShaders.h"
    "include/SlabCore/MaterialProgram.h"
    "include/SlabCore/MaterialProviders.h"
    "include/SlabCore/MaterialReference.h"
    "include/SlabCore/MaterialReport.h"
    "include/SlabCore/MaterialRow.h"
    "include/SlabCore/MaterialTypes.h"
    "include/SlabCore/MaterialValidate.h"
    "include/SlabCore/ParallelFor.h"
    "include/SlabCore/SlabCompiler.h"
    "include/SlabCore/SlabCompose.h"
    "include/SlabCore/SlabDielectric.h"
    "include/SlabCore/SlabFit.h"
    "include/SlabCore/SlabGlint.h"
    "include/SlabCore/SlabGraph.h"
    "include/SlabCore/SlabKindIds.h"
    "include/SlabCore/SlabKinds.h"
    "include/SlabCore/SlabMath.h"
    "include/SlabCore/SlabNormalForm.h"
    "include/SlabCore/SlabProgram.h"
    "include/SlabCore/SlabRecord.h"
    "include/SlabCore/SlabReference.h"
    "include/SlabCore/SlabStorage.h"
    "include/SlabCore/SlabSurface.h"
    "include/SlabCore/SlabTables.h"
    "include/SlabCore/SlabSubsurface.h"
    "include/SlabCore/SlabThinMedium.h"
    "include/SlabCore/SlabValidate.h"
    "src/MaterialCompiler.cpp"
    "src/MaterialCoverage.cpp"
    "src/MaterialDerivatives.cpp"
    "src/MaterialFeedback.cpp"
    "src/MaterialFitCompile.cpp"
    "src/MaterialFold.cpp"
    "src/MaterialGraph.cpp"
    "src/MaterialGraphSerial.cpp"
    "src/MaterialHlsl.cpp"
    "src/MaterialHlslTypes.h"
    "src/MaterialLibrary.cpp"
    "src/MaterialLibraryFunctions.cpp"
    "src/MaterialLibraryFunctions.inc"
    "src/MaterialNodeImport.cpp"
    "src/MaterialNodeImport.inc"
    "src/MaterialNodeDefs.cpp"
    "src/MaterialNodeDefs.inc"
    "src/MaterialProcedurals.cpp"
    "src/MaterialSurfaceShaders.cpp"
    "src/MaterialProgram.cpp"
    "src/MaterialProviders.cpp"
    "src/MaterialReference.cpp"
    "src/MaterialReport.cpp"
    "src/MaterialRow.cpp"
    "src/MaterialTypes.cpp"
    "src/MaterialValidate.cpp"
    "src/SlabCompiler.cpp"
    "src/SlabCompose.cpp"
    "src/SlabDielectric.cpp"
    "src/SlabDielectricTablesBaked.inc"
    "src/SlabExtensionsGltf.cpp"
    "src/SlabFit.cpp"
    "src/SlabGlint.cpp"
    "src/SlabGraph.cpp"
    "src/SlabKindMath.h"
    "src/SlabKinds.cpp"
    "src/SlabNormalForm.cpp"
    "src/SlabProgram.cpp"
    "src/SlabRecord.cpp"
    "src/SlabReference.cpp"
    "src/SlabStorage.cpp"
    "src/SlabSurface.cpp"
    "src/SlabTables.cpp"
    "src/SlabSubsurface.cpp"
    "src/SlabThinMedium.cpp"
    "src/SlabThinMediumTableBaked.inc"
    "src/SlabTablesBaked.cpp"
    "src/SlabTablesBaked.inc"
    "src/SlabValidate.cpp"
)
target_include_directories(SlabCore PUBLIC "${CMAKE_CURRENT_LIST_DIR}/include")
# OpenPBR's published sheen LTC table (openpbr-bsdf impl/data/openpbr_ltc_data.h), which SlabTables.cpp builds the fuzz table from.
# BasicRenderer vendors openpbr-bsdf at its root; a standalone build points this at its own copy.
set(SLABCORE_OPENPBR_BSDF_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../openpbr-bsdf" CACHE PATH "openpbr-bsdf source tree (its impl/data/ LTC table)")
if(NOT EXISTS "${SLABCORE_OPENPBR_BSDF_DIR}/impl/data/openpbr_ltc_data.h")
    message(FATAL_ERROR "SlabCore needs openpbr-bsdf's impl/data/openpbr_ltc_data.h: set SLABCORE_OPENPBR_BSDF_DIR")
endif()
target_include_directories(SlabCore PRIVATE "${SLABCORE_OPENPBR_BSDF_DIR}")
# The imported MaterialX node functions (OP3; tools/MaterialsNodeImport.py): MaterialNodeImport.cpp compiles the module's generated
# HLSL library (shaders/include/mxStdlib.hlsli and its dispatch) as C++, the float32 CPU twins. Integer arithmetic in the
# imported hashes wraps, as HLSL's does.
target_include_directories(SlabCore PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../shaders/include")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set_source_files_properties("src/MaterialNodeImport.cpp" PROPERTIES COMPILE_OPTIONS "/clang:-fwrapv")
    else()
        set_source_files_properties("src/MaterialNodeImport.cpp" PROPERTIES COMPILE_OPTIONS "-fwrapv")
    endif()
endif()

add_executable(SlabCoreTests "tests/SlabCoreTests.cpp")
target_link_libraries(SlabCoreTests PRIVATE SlabCore)

add_executable(SlabComposeTests "tests/SlabComposeTests.cpp")
target_link_libraries(SlabComposeTests PRIVATE SlabCore)

add_executable(SlabCompilerTests "tests/SlabCompilerTests.cpp")
target_link_libraries(SlabCompilerTests PRIVATE SlabCore)

add_executable(SlabNormalFormTests "tests/SlabNormalFormTests.cpp")
target_link_libraries(SlabNormalFormTests PRIVATE SlabCore)

# The fit reads the baked tables, the ones the GPU reads.
add_executable(SlabFitTests "tests/SlabFitTests.cpp")
target_link_libraries(SlabFitTests PRIVATE SlabCore)

# Storage layout 7: the record encoder and decoder (docs/material/Materials_Storage_Layout.md).
add_executable(SlabRecordTests "tests/SlabRecordTests.cpp")
target_link_libraries(SlabRecordTests PRIVATE SlabCore)

add_executable(SlabGlintTests "tests/SlabGlintTests.cpp")
target_link_libraries(SlabGlintTests PRIVATE SlabCore)

# The thin scattering medium (OP10.5): the slab random walk, its 4D table and the Kubelka-Munk tier.
add_executable(SlabThinMediumTests "tests/SlabThinMediumTests.cpp")
target_link_libraries(SlabThinMediumTests PRIVATE SlabCore)
# D139: the renderer's thin-medium table, baked by this test into src/SlabThinMediumTableBaked.inc under
# SLAB_WRITE_THIN_MEDIUM_TABLE=1.
target_compile_definitions(SlabThinMediumTests PRIVATE "SLAB_THIN_MEDIUM_BAKED_PATH=\"${CMAKE_CURRENT_LIST_DIR}/src/SlabThinMediumTableBaked.inc\"")
# Subsurface (OP10.6): OpenPBR's albedo conversion and medium, Burley's profile and the semi-infinite random walk.
add_executable(SlabSubsurfaceTests "tests/SlabSubsurfaceTests.cpp")
target_link_libraries(SlabSubsurfaceTests PRIVATE SlabCore)

# The rough dielectric interface (OP10.9): the BTDF, its sampler and the albedo tables E_R, E_T per side, which it also bakes
# into src/SlabDielectricTablesBaked.inc under SLAB_WRITE_DIELECTRIC_TABLES=1.
add_executable(SlabDielectricTests "tests/SlabDielectricTests.cpp")
target_link_libraries(SlabDielectricTests PRIVATE SlabCore)
target_compile_definitions(SlabDielectricTests PRIVATE "SLAB_DIELECTRIC_BAKED_PATH=\"${CMAKE_CURRENT_LIST_DIR}/src/SlabDielectricTablesBaked.inc\"")

add_executable(SlabSurfaceTests "tests/SlabSurfaceTests.cpp")
target_link_libraries(SlabSurfaceTests PRIVATE SlabCore)
# The generated kinds file SlabSurfaceTests checks against GenerateKindsHlsl (and rewrites under SLAB_WRITE_KINDS_HLSL=1).
target_compile_definitions(SlabSurfaceTests PRIVATE
    "SLAB_KINDS_HLSL_PATH=\"${CMAKE_CURRENT_LIST_DIR}/../shaders/include/slabKinds.hlsli\""
    "SLAB_REGISTERED_KINDS_HLSL_PATH=\"${CMAKE_CURRENT_LIST_DIR}/../shaders/kinds/slabRegisteredKinds.hlsli\"")

# The material graph IR (Materials_Overhaul_Plan.md OP1; docs/material/Materials_Graph_IR.md): construction, validation and
# the provider link; the reference interpreter, which links the baked tables for Parameter-mode mixes (the fit's merge).
add_executable(MaterialGraphTests "tests/MaterialGraphTests.cpp")
target_link_libraries(MaterialGraphTests PRIVATE SlabCore)
add_executable(MaterialReferenceTests "tests/MaterialReferenceTests.cpp")
target_link_libraries(MaterialReferenceTests PRIVATE SlabCore)
# The compiler's front half (OP2 stage 1; docs/material/Materials_Compiler.md): identity, layouts, instances, slices, coverage
# classes, families and the compile-evaluate check on purpose-built graphs. The fixtures and MaterialX's test suite run in
# MaterialCompilerFixtureTests (Plugins/Materials), which links the loader.
add_executable(MaterialCompilerTests "tests/MaterialCompilerTests.cpp")
target_link_libraries(MaterialCompilerTests PRIVATE SlabCore)
target_compile_definitions(MaterialCompilerTests PRIVATE
    "SLAB_INPUT_IDS_HLSL_PATH=\"${CMAKE_CURRENT_LIST_DIR}/../shaders/include/materialInputIds.hlsli\"")
# OP2 stage 2: forward-mode derivatives against central finite differences, and the compiler's budget fit (plans per preset,
# SurfaceLite, overlay plans, the fit error table per kind pair, the report).
add_executable(MaterialDerivativeTests "tests/MaterialDerivativeTests.cpp")
target_link_libraries(MaterialDerivativeTests PRIVATE SlabCore)
add_executable(MaterialFitCompileTests "tests/MaterialFitCompileTests.cpp")
target_link_libraries(MaterialFitCompileTests PRIVATE SlabCore)
# The library's br_openpbr_surface (OP5 stage 1; docs/material/Materials_Cutover.md): variants compile and evaluate as their
# source, the family coalesces, class 1 coverage, and the UV transform, normal decode and occlusion against written formulas.
add_executable(MaterialLibraryTests "tests/MaterialLibraryTests.cpp")
target_link_libraries(MaterialLibraryTests PRIVATE SlabCore)

# The f64 reference for scripts (furnace predictions and the like).
add_executable(SlabReferenceTool "tools/SlabReferenceTool.cpp")
target_link_libraries(SlabReferenceTool PRIVATE SlabCore)

# The slab tables the renderer uploads are baked by SlabTablesBake into src/SlabTablesBaked.inc (slab::BakedSlabTables), which
# SlabCore compiles: its own reference reads the tables the GPU reads. The bake tool writes the
# file from BuildSlabTables and never reads it.
add_executable(SlabTablesBake "tools/SlabTablesBake.cpp")
target_link_libraries(SlabTablesBake PRIVATE SlabCore)

foreach(_slab_target SlabCore MaterialGraphTests MaterialReferenceTests MaterialCompilerTests MaterialDerivativeTests MaterialFitCompileTests MaterialLibraryTests SlabCoreTests SlabComposeTests SlabCompilerTests SlabNormalFormTests SlabFitTests SlabRecordTests SlabGlintTests SlabThinMediumTests SlabSubsurfaceTests SlabDielectricTests SlabSurfaceTests SlabReferenceTool SlabTablesBake)
    set_target_properties(${_slab_target} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    target_compile_definitions(${_slab_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_slab_target} PRIVATE /Zc:preprocessor /EHsc)
    endif()
endforeach()

add_test(NAME SlabCoreTests COMMAND SlabCoreTests)
add_test(NAME SlabComposeTests COMMAND SlabComposeTests)
add_test(NAME SlabCompilerTests COMMAND SlabCompilerTests)
add_test(NAME SlabNormalFormTests COMMAND SlabNormalFormTests)
add_test(NAME SlabFitTests COMMAND SlabFitTests)
add_test(NAME SlabRecordTests COMMAND SlabRecordTests)
add_test(NAME SlabGlintTests COMMAND SlabGlintTests)
add_test(NAME SlabThinMediumTests COMMAND SlabThinMediumTests)
add_test(NAME SlabSubsurfaceTests COMMAND SlabSubsurfaceTests)
add_test(NAME SlabDielectricTests COMMAND SlabDielectricTests)
add_test(NAME SlabSurfaceTests COMMAND SlabSurfaceTests)
add_test(NAME MaterialGraphTests COMMAND MaterialGraphTests)
add_test(NAME MaterialReferenceTests COMMAND MaterialReferenceTests)
add_test(NAME MaterialCompilerTests COMMAND MaterialCompilerTests)
add_test(NAME MaterialDerivativeTests COMMAND MaterialDerivativeTests)
add_test(NAME MaterialFitCompileTests COMMAND MaterialFitCompileTests)
add_test(NAME MaterialLibraryTests COMMAND MaterialLibraryTests)
