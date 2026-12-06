# ORGTransparency: order-independent transparency for OpenRenderGraph hosts. This directory is to become the root of the
# ORG-Transparency repository; it builds as a subdirectory of a host (BasicRenderer adds it) or on its own.
#
# Targets:
#   ORGTransparency::Contract   (INTERFACE) what a geometry provider draws its transparent fragments through (include/OIT/):
#                               the phases its raster passes go between (OitAnchors.h), the resources it declares by name and
#                               the host resources the module imports (OitResourceNames.h), the shader interface ids
#                               (OitShaderInterfaces.h) and the AVBOIT GPU layouts (OitAvboitTypes.h). Standard library only.
#   ORGTransparency::Avboit     the AVBOIT extension (OIT/OitAvboitExtension.h): its resources, and the screen-space passes
#                               around a provider's transparent raster (src/AVBOIT).
#   ORGTransparency::Samples    a sample provider that is not CLod (OIT/Samples/OitSampleSpheres.h).
#
# The module names nothing of a host or a geometry provider (OitModuleBoundaryAudit): its C++ includes OpenRenderGraph,
# ORGModuleServices and its own headers; its shaders include each other and the host's interfaces (host/oit_view.hlsli,
# host/oit_shading.hlsli). What it asks of the host at run time comes through its options: a module host (pipelines), the
# render size, the primary view's depth range, and where its phases go in the host's frame.
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(ORGTransparency LANGUAGES C CXX)
    enable_testing()
    # Standalone, OpenRenderGraph and ORGModuleServices come from source trees (the repository's submodules by default).
    set(ORGTRANSPARENCY_OPENRENDERGRAPH_DIR "${CMAKE_CURRENT_LIST_DIR}/external/OpenRenderGraph" CACHE PATH "OpenRenderGraph source tree")
    set(ORGTRANSPARENCY_MODULE_SERVICES_DIR "${CMAKE_CURRENT_LIST_DIR}/external/ORGModuleServices" CACHE PATH "ORGModuleServices source tree")
    if(NOT TARGET OpenRenderGraph::OpenRenderGraph)
        add_subdirectory("${ORGTRANSPARENCY_OPENRENDERGRAPH_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/OpenRenderGraph")
    endif()
    if(NOT TARGET ORGModuleServices::ORGModuleServices)
        add_subdirectory("${ORGTRANSPARENCY_MODULE_SERVICES_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/ORGModuleServices")
    endif()
endif()

add_library(ORGTransparencyContract INTERFACE)
add_library(ORGTransparency::Contract ALIAS ORGTransparencyContract)
target_sources(ORGTransparencyContract INTERFACE
    FILE_SET HEADERS
    BASE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
    FILES
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitAnchors.h"
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitAvboitTypes.h"
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitResourceNames.h"
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitShaderInterfaces.h")
target_include_directories(ORGTransparencyContract INTERFACE "${CMAKE_CURRENT_LIST_DIR}/include")
target_compile_features(ORGTransparencyContract INTERFACE cxx_std_17)

# The pass constant headers, shared by the passes (C++, through OIT/OitRootConstants.h) and the shaders.
set(OIT_SHADER_ROOT_CONSTANT_HEADERS
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitAdaptiveFitRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitDepthWarpRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitEarlyDepthBuildRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitEarlyDepthRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitIntegrateRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitOccupancyHistogramRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/OIT/RootConstants/avboitResolveRootConstants.h")

add_library(OitAvboit STATIC
    include/OIT/OitAvboitExtension.h
    include/OIT/OitRootConstants.h
    ${OIT_SHADER_ROOT_CONSTANT_HEADERS}
    src/OitAvboitExtension.cpp
    src/AVBOIT/AVBOITAdaptiveFitPass.cpp
    src/AVBOIT/AVBOITAdaptiveFitPass.h
    src/AVBOIT/AVBOITAdaptiveFitUpdatePass.cpp
    src/AVBOIT/AVBOITAdaptiveFitUpdatePass.h
    src/AVBOIT/AVBOITDepthWarpPass.cpp
    src/AVBOIT/AVBOITDepthWarpPass.h
    src/AVBOIT/AVBOITEarlyDepthBuildPass.cpp
    src/AVBOIT/AVBOITEarlyDepthBuildPass.h
    src/AVBOIT/AVBOITEarlyDepthPass.cpp
    src/AVBOIT/AVBOITEarlyDepthPass.h
    src/AVBOIT/AVBOITIntegratePass.cpp
    src/AVBOIT/AVBOITIntegratePass.h
    src/AVBOIT/AVBOITOccupancyHistogramPass.cpp
    src/AVBOIT/AVBOITOccupancyHistogramPass.h
    src/AVBOIT/AVBOITOccupancyRemapPass.cpp
    src/AVBOIT/AVBOITOccupancyRemapPass.h
    src/AVBOIT/AVBOITResolvePass.cpp
    src/AVBOIT/AVBOITResolvePass.h
    src/AVBOIT/AVBOITSetupPass.cpp
    src/AVBOIT/AVBOITSetupPass.h
    src/AVBOIT/AVBOITSparseClearPass.cpp
    src/AVBOIT/AVBOITSparseClearPass.h)
add_library(ORGTransparency::Avboit ALIAS OitAvboit)
set_target_properties(OitAvboit PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(OitAvboit PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(OitAvboit PUBLIC ORGTransparencyContract OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(OitAvboit PRIVATE /Zc:preprocessor /EHsc)
endif()

add_library(OitSamples STATIC
    samples/include/OIT/Samples/OitSampleSpheres.h
    samples/include/OIT/Samples/oitSampleSpheresRootConstants.h
    samples/src/OitSampleSpheres.cpp)
add_library(ORGTransparency::Samples ALIAS OitSamples)
set_target_properties(OitSamples PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(OitSamples PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/samples/include")
target_link_libraries(OitSamples PUBLIC OitAvboit)
if(MSVC)
    target_compile_options(OitSamples PRIVATE /Zc:preprocessor /EHsc)
endif()

# The shaders. A host compiles them at run time from the folder oit_stage_module_shaders stages them into, registered as the
# "OitShaders/" include prefix; every include between them is spelled through it:
#   <dir>/                      the AVBOIT screen-space shaders (shaders/*.hlsl; pipelines name them OitShaders/<file>)
#   <dir>/include/              the provider-facing shaders: the AVBOIT types, the helpers that read the module's resources
#                               through the host's view interface, and oit.fragment.v1 (oitFragment.hlsli)
#   <dir>/OIT/RootConstants/    the pass constant headers (include/OIT/RootConstants)
#   <dir>/samples/              the sample provider's shader, <dir>/OIT/Samples/ its constant header
set(OIT_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITAdaptiveFit.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITDepthWarp.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITEarlyDepth.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITEarlyDepthBuild.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITIntegrate.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITOccupancyHistogram.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITOccupancyRemap.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITResolve.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/AVBOITSparseClear.hlsl")
set(OIT_SHADER_INCLUDE_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/avboitCommon.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/avboitTypes.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/oitFragment.hlsli")
set(OIT_SAMPLE_SHADER_FILES "${CMAKE_CURRENT_LIST_DIR}/samples/shaders/oitSampleSpheres.hlsl")
set(OIT_SAMPLE_ROOT_CONSTANT_HEADERS "${CMAKE_CURRENT_LIST_DIR}/samples/include/OIT/Samples/oitSampleSpheresRootConstants.h")
target_sources(OitAvboit PRIVATE ${OIT_SHADER_FILES} ${OIT_SHADER_INCLUDE_FILES})
target_sources(OitSamples PRIVATE ${OIT_SAMPLE_SHADER_FILES})
set_source_files_properties(${OIT_SHADER_FILES} ${OIT_SHADER_INCLUDE_FILES} ${OIT_SAMPLE_SHADER_FILES} PROPERTIES HEADER_FILE_ONLY ON)

# Global properties, because hosts call oit_stage_module_shaders from their own directories.
set(_oitShaderLists OIT_SHADER_FILES OIT_SHADER_INCLUDE_FILES OIT_SHADER_ROOT_CONSTANT_HEADERS OIT_SAMPLE_SHADER_FILES
    OIT_SAMPLE_ROOT_CONSTANT_HEADERS)
foreach(_oitList IN LISTS _oitShaderLists)
    set_property(GLOBAL PROPERTY ${_oitList} ${${_oitList}})
endforeach()

# oit_stage_module_shaders(<target> <stage dir>): stages the shaders into <stage dir> before <target> builds.
function(oit_stage_module_shaders target stage_dir)
    foreach(_oitList OIT_SHADER_FILES OIT_SHADER_INCLUDE_FILES OIT_SHADER_ROOT_CONSTANT_HEADERS OIT_SAMPLE_SHADER_FILES
        OIT_SAMPLE_ROOT_CONSTANT_HEADERS)
        get_property(${_oitList} GLOBAL PROPERTY ${_oitList})
    endforeach()
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_OitShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/include" "${stage_dir}/OIT/RootConstants" "${stage_dir}/samples"
            "${stage_dir}/OIT/Samples"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OIT_SHADER_FILES} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OIT_SHADER_INCLUDE_FILES} "${stage_dir}/include"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OIT_SHADER_ROOT_CONSTANT_HEADERS} "${stage_dir}/OIT/RootConstants"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OIT_SAMPLE_SHADER_FILES} "${stage_dir}/samples"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${OIT_SAMPLE_ROOT_CONSTANT_HEADERS} "${stage_dir}/OIT/Samples"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${OIT_SHADER_FILES} ${OIT_SHADER_INCLUDE_FILES} ${OIT_SHADER_ROOT_CONSTANT_HEADERS} ${OIT_SAMPLE_SHADER_FILES}
            ${OIT_SAMPLE_ROOT_CONSTANT_HEADERS}
        COMMENT "Staging the transparency module's shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_OitShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_OitShaders)
endfunction()

# The boundary: nothing here includes a host's or a geometry provider's headers, or names a host resource.
add_test(NAME OitModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}" "-DOIT_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_DIR}/cmake/OitModuleBoundaryAudit.cmake")
