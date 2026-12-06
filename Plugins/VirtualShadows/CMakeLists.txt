# ORGVirtualShadows: virtual shadow maps for OpenRenderGraph hosts. This directory is the root of the ORG-VirtualShadowMaps
# repository: it builds as a subdirectory of a host (BasicRenderer adds it) or on its own against OpenRenderGraph.
#
# What lives here so far is the writer contract (include/VSM/VsmWriter.h): how a geometry system draws its casters into the
# VSM (vsm::IWriter, vsm::WriterContext), the invalidation queue, the configuration and frame state writers read
# (vsm::State) and the anchors writers order their passes against; the atlas, layout, manifest and services the page
# management uses; and the shaders (shaders/, staged by vsm_stage_module_shaders). The page management passes (src/PageManagement/)
# run in the VirtualShadows graph extension (VSM/VsmExtension.h).
#
# The VSM knows nothing of the geometry that draws into it: nothing here includes a host's or a writer's headers
# (VsmModuleBoundaryAudit, below).
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(ORGVirtualShadows LANGUAGES C CXX)
    enable_testing()
    # Standalone, OpenRenderGraph comes from a source tree (the repository's submodule by default).
    set(ORGVSM_OPENRENDERGRAPH_DIR "${CMAKE_CURRENT_LIST_DIR}/external/OpenRenderGraph" CACHE PATH "OpenRenderGraph source tree")
    if(NOT TARGET OpenRenderGraph::OpenRenderGraph)
        add_subdirectory("${ORGVSM_OPENRENDERGRAPH_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/OpenRenderGraph")
    endif()
    set(ORGVSM_MODULE_SERVICES_DIR "${CMAKE_CURRENT_LIST_DIR}/external/ORGModuleServices" CACHE PATH "ORGModuleServices source tree")
    if(NOT TARGET ORGModuleServices::ORGModuleServices)
        add_subdirectory("${ORGVSM_MODULE_SERVICES_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/ORGModuleServices")
    endif()
endif()

add_library(VsmCore STATIC
    include/VSM/VsmTypes.h
    include/VSM/VsmUpgrades.h
    include/VSM/VsmFrame.h
    include/VSM/VsmWriter.h
    include/VSM/VsmNames.h
    include/VSM/VsmLayout.h
    include/VSM/VsmSettingNames.h
    include/VSM/VsmRootConstants.h
    include/VSM/VsmServices.h
    include/VSM/VsmAtlas.h
    include/VSM/VsmBuildOptions.h
    include/VSM/VsmManifest.h
    include/VSM/VsmExtension.h
    include/VSM/RootConstants/clodVirtualShadowAdmitPagesRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowAllocateRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowApplyUpgradesRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowBuildActiveBlocksRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowBuildMarkTilesRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowBuildPageListsRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowClearDirtyBitsRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowClearRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowComposeRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowDeduplicatePredictedPagesRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowDirtyHierarchyRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowExpandPredictedPagesRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowFreeWrappedRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowGatherStatsRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowInvalidateRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowMarkBlocksRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowMarkRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowResolveMarkedBlocksRootConstants.h
    include/VSM/RootConstants/clodVirtualShadowSetupRootConstants.h
    include/VSM/RootConstants/vsmBuildDispatchArgsRootConstants.h
    include/VSM/RootConstants/vsmClearUintBufferRootConstants.h
    src/VsmWriter.cpp
    src/VsmServices.cpp
    src/VsmAtlas.cpp
    src/VsmManifest.cpp
    src/VsmExtension.cpp
    src/PageManagement/VirtualShadowMapAdmitPagesPass.cpp
    src/PageManagement/VirtualShadowMapAdmitPagesPass.h
    src/PageManagement/VirtualShadowMapAllocatePagesPass.cpp
    src/PageManagement/VirtualShadowMapAllocatePagesPass.h
    src/PageManagement/VirtualShadowMapBuildActiveBlocksPass.cpp
    src/PageManagement/VirtualShadowMapBuildActiveBlocksPass.h
    src/PageManagement/VirtualShadowMapBuildDispatchArgsPass.cpp
    src/PageManagement/VirtualShadowMapBuildDispatchArgsPass.h
    src/PageManagement/VirtualShadowMapBuildMarkTilesPass.cpp
    src/PageManagement/VirtualShadowMapBuildMarkTilesPass.h
    src/PageManagement/VirtualShadowMapBuildPageListsPass.cpp
    src/PageManagement/VirtualShadowMapBuildPageListsPass.h
    src/PageManagement/VirtualShadowMapClearDirtyBitsPass.cpp
    src/PageManagement/VirtualShadowMapClearDirtyBitsPass.h
    src/PageManagement/VirtualShadowMapClearPagesPass.cpp
    src/PageManagement/VirtualShadowMapClearPagesPass.h
    src/PageManagement/VirtualShadowMapComposePagesPass.cpp
    src/PageManagement/VirtualShadowMapComposePagesPass.h
    src/PageManagement/VirtualShadowMapDeduplicatePredictedPagesPass.cpp
    src/PageManagement/VirtualShadowMapDeduplicatePredictedPagesPass.h
    src/PageManagement/VirtualShadowMapDirtyHierarchyPass.cpp
    src/PageManagement/VirtualShadowMapDirtyHierarchyPass.h
    src/PageManagement/VirtualShadowMapExpandPredictedPagesPass.cpp
    src/PageManagement/VirtualShadowMapExpandPredictedPagesPass.h
    src/PageManagement/VirtualShadowMapFreeWrappedPagesPass.cpp
    src/PageManagement/VirtualShadowMapFreeWrappedPagesPass.h
    src/PageManagement/VirtualShadowMapGatherStatsPass.cpp
    src/PageManagement/VirtualShadowMapGatherStatsPass.h
    src/PageManagement/VirtualShadowMapInvalidatePagesPass.cpp
    src/PageManagement/VirtualShadowMapInvalidatePagesPass.h
    src/PageManagement/VirtualShadowMapMarkPagesPass.cpp
    src/PageManagement/VirtualShadowMapMarkPagesPass.h
    src/PageManagement/VirtualShadowMapResolveMarkedBlocksPass.cpp
    src/PageManagement/VirtualShadowMapResolveMarkedBlocksPass.h
    src/PageManagement/VirtualShadowMapSetupPass.cpp
    src/PageManagement/VirtualShadowMapSetupPass.h
)
add_library(ORGVirtualShadows::Core ALIAS VsmCore)
set_target_properties(VsmCore PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(VsmCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
# ORGModuleServices for the scene contracts the VSM's frame reads (VSM/VsmFrame.h: org::modules::scene::Camera).
target_link_libraries(VsmCore PUBLIC OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(VsmCore PRIVATE /Zc:preprocessor /EHsc)
endif()

# The shaders are compiled at run time by the host, from a directory it chooses and registers as the "VsmShaders/" include
# prefix; every include between them is spelled through that prefix:
#   <dir>/                             the VSM's shaders (shaders/*.hlsl, *.hlsli): page management (vsmPageManagement.hlsl) and
#                                      the writer contract writers include (vsmWriter.v1.hlsli)
#   <dir>/VSM/RootConstants/           the pass constant headers the shaders share with the passes (include/VSM/RootConstants)
#   <dir>/ORGModuleServices/Modules/   the OMS module ABI headers the shaders include
# The page management also includes the host's view interface, "host/vsm_view.hlsli", from the host's shader root
# (the contract is documented in BasicRenderer's copy, shaders/host/vsm_view.hlsli).
set(VSM_SHADER_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/shaders")
if(DEFINED ORG_MODULE_SERVICES_SHADER_DIR)
    set(VSM_ORG_MODULE_SHADER_DIR "${ORG_MODULE_SERVICES_SHADER_DIR}")
elseif(DEFINED ORGVSM_MODULE_SERVICES_DIR)
    set(VSM_ORG_MODULE_SHADER_DIR "${ORGVSM_MODULE_SERVICES_DIR}/shaders")
else()
    set(VSM_ORG_MODULE_SHADER_DIR "${CMAKE_CURRENT_LIST_DIR}/../../ORGModuleServices/shaders")
endif()
set(VSM_SHADER_FILES
    "${VSM_SHADER_SOURCE_DIR}/vsmClipmap.hlsli"
    "${VSM_SHADER_SOURCE_DIR}/vsmDepth.hlsli"
    "${VSM_SHADER_SOURCE_DIR}/vsmPageManagement.hlsl"
    "${VSM_SHADER_SOURCE_DIR}/vsmPageManagement.hlsli"
    "${VSM_SHADER_SOURCE_DIR}/vsmWave.hlsli"
    "${VSM_SHADER_SOURCE_DIR}/vsmWriter.v1.hlsli")
set(VSM_SHADER_ROOT_CONSTANT_HEADERS
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowAdmitPagesRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowAllocateRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowApplyUpgradesRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowBuildActiveBlocksRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowBuildMarkTilesRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowBuildPageListsRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowClearDirtyBitsRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowClearRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowComposeRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowDeduplicatePredictedPagesRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowDirtyHierarchyRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowExpandPredictedPagesRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowFreeWrappedRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowGatherStatsRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowInvalidateRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowMarkBlocksRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowMarkRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowResolveMarkedBlocksRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/clodVirtualShadowSetupRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/vsmBuildDispatchArgsRootConstants.h"
    "${CMAKE_CURRENT_LIST_DIR}/include/VSM/RootConstants/vsmClearUintBufferRootConstants.h")
set(VSM_SHADER_ORG_MODULE_FILES
    "${VSM_ORG_MODULE_SHADER_DIR}/Modules/orgModuleAbi.hlsli"
    "${VSM_ORG_MODULE_SHADER_DIR}/Modules/orgSceneContracts.hlsli"
    "${VSM_ORG_MODULE_SHADER_DIR}/Modules/orgLoadingUtils.hlsli"
    "${VSM_ORG_MODULE_SHADER_DIR}/Modules/orgWaveIntrinsics.hlsli"
    "${VSM_ORG_MODULE_SHADER_DIR}/Modules/orgRtasArgs.hlsli")
target_sources(VsmCore PRIVATE ${VSM_SHADER_FILES})
set_source_files_properties(${VSM_SHADER_FILES} PROPERTIES HEADER_FILE_ONLY ON)

# The lists are kept as global properties, because hosts call vsm_stage_module_shaders from their own directories.
foreach(_vsmList VSM_SHADER_FILES VSM_SHADER_ROOT_CONSTANT_HEADERS VSM_SHADER_ORG_MODULE_FILES)
    set_property(GLOBAL PROPERTY ${_vsmList} ${${_vsmList}})
endforeach()

# vsm_stage_module_shaders(<target> <stage dir>): stages the VSM's shaders into <stage dir> before <target> builds.
function(vsm_stage_module_shaders target stage_dir)
    foreach(_vsmList VSM_SHADER_FILES VSM_SHADER_ROOT_CONSTANT_HEADERS VSM_SHADER_ORG_MODULE_FILES)
        get_property(${_vsmList} GLOBAL PROPERTY ${_vsmList})
    endforeach()
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_VsmShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/VSM/RootConstants"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/ORGModuleServices/Modules"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${VSM_SHADER_FILES} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${VSM_SHADER_ROOT_CONSTANT_HEADERS} "${stage_dir}/VSM/RootConstants"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${VSM_SHADER_ORG_MODULE_FILES} "${stage_dir}/ORGModuleServices/Modules"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${VSM_SHADER_FILES} ${VSM_SHADER_ROOT_CONSTANT_HEADERS} ${VSM_SHADER_ORG_MODULE_FILES}
        COMMENT "Staging the virtual shadow map shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_VsmShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_VsmShaders)
endfunction()

# The boundary: nothing here includes a host's headers (BasicRenderer/...) or a writer's (CLod/..., Hair/...), or names a
# host resource (cmake/VsmModuleBoundaryAudit.cmake).
# add_test splits ";" lists, so the pending paths travel "|"-separated.
string(REPLACE ";" "|" _vsmPendingPaths "${VSM_PENDING_DIRS}")
add_test(NAME VsmModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DVSM_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DVSM_PENDING_DIRS=${_vsmPendingPaths}"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/VsmModuleBoundaryAudit.cmake")
