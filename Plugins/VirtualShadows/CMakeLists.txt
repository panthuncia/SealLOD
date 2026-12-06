# ORGVirtualShadows: virtual shadow maps for OpenRenderGraph hosts. This directory is the root of the ORG-VirtualShadowMaps
# repository: it builds as a subdirectory of a host (BasicRenderer adds it) or on its own against OpenRenderGraph.
#
# What lives here so far is the writer contract (include/VSM/VsmWriter.h): how a geometry system draws its casters into the
# VSM (vsm::IWriter, vsm::WriterContext), the invalidation queue, the configuration and frame state writers read
# (vsm::State) and the anchors writers order their passes against. The page tables, atlases and page management follow.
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
    src/VsmWriter.cpp
    src/VsmServices.cpp
    src/VsmAtlas.cpp
    src/VsmManifest.cpp
)
add_library(ORGVirtualShadows::Core ALIAS VsmCore)
set_target_properties(VsmCore PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(VsmCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# ORGModuleServices for the scene contracts the VSM's frame reads (VSM/VsmFrame.h: org::modules::scene::Camera).
target_link_libraries(VsmCore PUBLIC OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(VsmCore PRIVATE /Zc:preprocessor /EHsc)
endif()

# The boundary: nothing here includes a host's headers (BasicRenderer/...) or a writer's (CLod/..., Hair/...), or names a
# host resource (cmake/VsmModuleBoundaryAudit.cmake).
# add_test splits ";" lists, so the pending paths travel "|"-separated.
string(REPLACE ";" "|" _vsmPendingPaths "${VSM_PENDING_DIRS}")
add_test(NAME VsmModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DVSM_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DVSM_PENDING_DIRS=${_vsmPendingPaths}"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/VsmModuleBoundaryAudit.cmake")
