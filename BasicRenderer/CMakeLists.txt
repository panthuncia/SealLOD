# CMakeList.txt : CMake project for BasicRenderer, include source and define
# project specific logic here.
#

if (CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16)
    project(BasicRenderer LANGUAGES CXX)
endif()

get_filename_component(BASICRENDERER_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)
get_filename_component(BASICRENDERER_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(BASICRENDERER_OUTPUT_ROOT "${CMAKE_BINARY_DIR}/BasicRenderer")

set(BASICRENDERER_ASSETS_ROOT "${BASICRENDERER_REPO_ROOT}" CACHE PATH "Root containing shared models/textures assets")
set(BASICRENDERER_USD_ROOT "${BASICRENDERER_REPO_ROOT}/ThirdParty" CACHE PATH "Root containing usd_dbg/usd_rel folders")

# Ensure project include paths take precedence over system paths.
set(CMAKE_INCLUDE_DIRECTORIES_BEFORE ON)


# Add source to this project's executable.
add_definitions(-D_UNICODE -DUNICODE)

include("${BASICRENDERER_REPO_ROOT}/cmake/RendererDependencies.cmake")
# Retain the inner entry point's fallback defaults without overriding host targets.
if(NOT TARGET BasicTelemetry::Core)
    set(BASICTELEMETRY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BASICTELEMETRY_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
endif()
# The named-slot scanner (ORGModuleServices::ShaderSlots) compiles the HLSL grammar from this repository's submodule.
set(ORG_MODULE_SERVICES_TREE_SITTER_HLSL_DIR "${BASICRENDERER_REPO_ROOT}/tree-sitter-hlsl" CACHE PATH
    "A tree-sitter-hlsl checkout: the folder holding src/parser.c and src/scanner.c")
basicrenderer_resolve_dependencies("${BASICRENDERER_REPO_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/_deps")
if(NOT TARGET ORGModuleServices::ShaderSlots)
    message(FATAL_ERROR "BasicRenderer requires ORGModuleServices::ShaderSlots (ORG_MODULE_SERVICES_SHADER_SLOTS=ON).")
endif()

if(BASICRENDERER_MSVC_ABI AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    get_filename_component(_basicrenderer_clang_bin_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(_basicrenderer_clang_root_dir "${_basicrenderer_clang_bin_dir}" DIRECTORY)
    set(_basicrenderer_clang_libomp "${_basicrenderer_clang_root_dir}/lib/libomp.lib")
    if(EXISTS "${_basicrenderer_clang_libomp}")
        if(MSVC)
            set(_basicrenderer_openmp_flag "/openmp")
        else()
            set(_basicrenderer_openmp_flag "-fopenmp")
        endif()
        set(OpenMP_C_FLAGS "${_basicrenderer_openmp_flag}" CACHE STRING "OpenMP C flags for Clang" FORCE)
        set(OpenMP_CXX_FLAGS "${_basicrenderer_openmp_flag}" CACHE STRING "OpenMP CXX flags for Clang" FORCE)
        set(OpenMP_C_LIB_NAMES "libomp" CACHE STRING "OpenMP C libraries for clang-cl" FORCE)
        set(OpenMP_CXX_LIB_NAMES "libomp" CACHE STRING "OpenMP CXX libraries for clang-cl" FORCE)
        set(OpenMP_libomp_LIBRARY "${_basicrenderer_clang_libomp}" CACHE FILEPATH "LLVM OpenMP runtime for clang-cl" FORCE)
    endif()
endif()

find_package(spdlog CONFIG REQUIRED)
find_package(directxtex CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(Microsoft.GSL CONFIG REQUIRED)
if(TARGET imgui::imgui)
    set_property(TARGET imgui::imgui PROPERTY INTERFACE_LINK_LIBRARIES "")
endif()
#find_package(meshoptimizer REQUIRED)
find_package(DirectX-Headers CONFIG REQUIRED)
find_package(flecs CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
# KTX-Software (official KTX2 reader) and zstd for per-level inflation of KTX2 textures.
find_package(Ktx CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(unofficial-tree-sitter CONFIG REQUIRED)
find_package(pxr CONFIG REQUIRED)
if(TARGET TBB::tbb AND NOT TARGET TBB::tbbmalloc)
    add_library(TBB::tbbmalloc INTERFACE IMPORTED)
endif()
find_package(embree CONFIG REQUIRED)
if(NOT TARGET TBB::tbb)
    find_package(TBB CONFIG REQUIRED)
endif()
find_package(Eigen3 CONFIG REQUIRED)
find_package(implot CONFIG REQUIRED)
find_package(Boost REQUIRED COMPONENTS container_hash interprocess)
find_package(Tracy REQUIRED CONFIG)
if(COMMAND basicrenderer_use_release_library_for_debug)
    basicrenderer_use_release_library_for_debug(fmt::fmt)
    basicrenderer_use_release_library_for_debug(polyclipping::polyclipping)
    basicrenderer_use_release_library_for_debug(poly2tri::poly2tri)
    basicrenderer_use_release_library_for_debug(unofficial::minizip::minizip)
    basicrenderer_use_release_library_for_debug(ZLIB::ZLIB)
    basicrenderer_use_release_library_for_debug(pugixml)
    basicrenderer_use_release_library_for_debug(pugixml::static)
    basicrenderer_use_release_library_for_debug(zip::zip)
    basicrenderer_use_release_library_for_debug(Tracy::TracyClient)
endif()
find_package(slang CONFIG REQUIRED)

option(BASICRENDERER_ENABLE_DIRECTSTORAGE "Enable DirectStorage integration when the SDK is available" ON)
option(BASICRENDERER_ENABLE_NVPERF "Enable NVIDIA Nsight Perf SDK startup diagnostics and future profiling hooks" OFF)
option(BASICRENDERER_BUILD_INTEROP_VALIDATION "Build the opt-in SARP interop validation policy module" OFF)
set(BASICRENDERER_DIRECTSTORAGE_SDK_ROOT "" CACHE PATH "Optional DirectStorage SDK root containing include/dstorage.h and a dstorage import library")
set(BASICRENDERER_NVPERF_SDK_ROOT "$ENV{NVPERF_SDK_ROOT}" CACHE PATH "Path to an NVIDIA Nsight Perf SDK installation")

if(WIN32 AND BASICRENDERER_ENABLE_NVPERF AND NOT TARGET NVPerf::Host)
    find_path(NVPERF_INCLUDE_DIR
        NAMES nvperf_host.h
        HINTS "${BASICRENDERER_NVPERF_SDK_ROOT}"
        PATH_SUFFIXES include
    )
    find_path(NVPERF_PLATFORM_INCLUDE_DIR
        NAMES nvperf_host_impl.h
        HINTS "${BASICRENDERER_NVPERF_SDK_ROOT}"
        PATH_SUFFIXES include/windows-desktop-x64
    )
    find_file(NVPERF_GRFX_HOST_DLL
        NAMES nvperf_grfx_host.dll
        HINTS "${BASICRENDERER_NVPERF_SDK_ROOT}"
        PATH_SUFFIXES bin/x64
    )
    find_library(NVPERF_GRFX_HOST_LIBRARY
        NAMES nvperf_grfx_host
        HINTS "${BASICRENDERER_NVPERF_SDK_ROOT}"
        PATH_SUFFIXES bin/x64
    )

    if(NVPERF_INCLUDE_DIR AND NVPERF_PLATFORM_INCLUDE_DIR AND NVPERF_GRFX_HOST_DLL AND NVPERF_GRFX_HOST_LIBRARY)
        add_library(BasicRenderer_NVPerfHost INTERFACE)
        target_include_directories(BasicRenderer_NVPerfHost INTERFACE
            "${NVPERF_INCLUDE_DIR}"
            "${NVPERF_PLATFORM_INCLUDE_DIR}"
        )
        target_link_libraries(BasicRenderer_NVPerfHost INTERFACE "${NVPERF_GRFX_HOST_LIBRARY}")
        add_library(NVPerf::Host ALIAS BasicRenderer_NVPerfHost)
        message(STATUS "BasicRenderer: NVIDIA Nsight Perf SDK enabled (${BASICRENDERER_NVPERF_SDK_ROOT})")
    else()
        message(FATAL_ERROR
            "BASICRENDERER_ENABLE_NVPERF=ON, but the NVIDIA Nsight Perf SDK was not found. "
            "Set BASICRENDERER_NVPERF_SDK_ROOT or NVPERF_SDK_ROOT to the SDK's NvPerf directory."
        )
    endif()
endif()

if(NOT TARGET BasicTelemetry::Core)
    message(FATAL_ERROR "BasicRenderer requires BasicTelemetry::Core. Install BasicTelemetry or provide it as a sibling project.")
endif()

set(BASICRENDERER_HAS_DIRECTSTORAGE FALSE)
unset(BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR CACHE)
unset(BASICRENDERER_DIRECTSTORAGE_LIBRARY CACHE)
unset(BASICRENDERER_DIRECTSTORAGE_DLL CACHE)
unset(BASICRENDERER_DIRECTSTORAGE_CORE_DLL CACHE)

if(WIN32 AND BASICRENDERER_ENABLE_DIRECTSTORAGE)
    set(_basicrenderer_directstorage_roots)
    set(_basicrenderer_directstorage_repo_root "${BASICRENDERER_SOURCE_ROOT}/ThirdParty/DirectStorage")

    if(CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64")
        set(_basicrenderer_directstorage_arch_dir "ARM64")
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(_basicrenderer_directstorage_arch_dir "x64")
    else()
        set(_basicrenderer_directstorage_arch_dir "x86")
    endif()

    if(EXISTS "${BASICRENDERER_SOURCE_ROOT}/include/ThirdParty/DirectStorage/dstorage.h")
        set(BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR "${BASICRENDERER_SOURCE_ROOT}/include/ThirdParty/DirectStorage")
    endif()

    if(EXISTS "${_basicrenderer_directstorage_repo_root}/lib/${_basicrenderer_directstorage_arch_dir}/dstorage.lib")
        set(BASICRENDERER_DIRECTSTORAGE_LIBRARY "${_basicrenderer_directstorage_repo_root}/lib/${_basicrenderer_directstorage_arch_dir}/dstorage.lib")
    endif()

    if(EXISTS "${_basicrenderer_directstorage_repo_root}/bin/${_basicrenderer_directstorage_arch_dir}/dstorage.dll")
        set(BASICRENDERER_DIRECTSTORAGE_DLL "${_basicrenderer_directstorage_repo_root}/bin/${_basicrenderer_directstorage_arch_dir}/dstorage.dll")
    endif()

    if(EXISTS "${_basicrenderer_directstorage_repo_root}/bin/${_basicrenderer_directstorage_arch_dir}/dstoragecore.dll")
        set(BASICRENDERER_DIRECTSTORAGE_CORE_DLL "${_basicrenderer_directstorage_repo_root}/bin/${_basicrenderer_directstorage_arch_dir}/dstoragecore.dll")
    endif()

    if(BASICRENDERER_DIRECTSTORAGE_SDK_ROOT)
        list(APPEND _basicrenderer_directstorage_roots "${BASICRENDERER_DIRECTSTORAGE_SDK_ROOT}")
    endif()
    if(DEFINED ENV{DIRECTSTORAGE_SDK_ROOT} AND NOT "$ENV{DIRECTSTORAGE_SDK_ROOT}" STREQUAL "")
        list(APPEND _basicrenderer_directstorage_roots "$ENV{DIRECTSTORAGE_SDK_ROOT}")
    endif()

    foreach(_basicrenderer_directstorage_root IN LISTS _basicrenderer_directstorage_roots)
        if(NOT BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR)
            if(EXISTS "${_basicrenderer_directstorage_root}/include/dstorage.h")
                set(BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR "${_basicrenderer_directstorage_root}/include")
            elseif(EXISTS "${_basicrenderer_directstorage_root}/dstorage.h")
                set(BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR "${_basicrenderer_directstorage_root}")
            endif()
        endif()

        if(NOT BASICRENDERER_DIRECTSTORAGE_LIBRARY)
            find_library(BASICRENDERER_DIRECTSTORAGE_LIBRARY
                NAMES dstorage
                PATHS
                    "${_basicrenderer_directstorage_root}/lib/${_basicrenderer_directstorage_arch_dir}"
                    "${_basicrenderer_directstorage_root}/lib/x64"
                    "${_basicrenderer_directstorage_root}/lib"
                NO_DEFAULT_PATH)
        endif()

        if(NOT BASICRENDERER_DIRECTSTORAGE_DLL)
            find_file(BASICRENDERER_DIRECTSTORAGE_DLL
                NAMES dstorage.dll
                PATHS
                    "${_basicrenderer_directstorage_root}/bin/${_basicrenderer_directstorage_arch_dir}"
                    "${_basicrenderer_directstorage_root}/bin/x64"
                    "${_basicrenderer_directstorage_root}/bin"
                NO_DEFAULT_PATH)
        endif()

        if(NOT BASICRENDERER_DIRECTSTORAGE_CORE_DLL)
            find_file(BASICRENDERER_DIRECTSTORAGE_CORE_DLL
                NAMES dstoragecore.dll
                PATHS
                    "${_basicrenderer_directstorage_root}/bin/${_basicrenderer_directstorage_arch_dir}"
                    "${_basicrenderer_directstorage_root}/bin/x64"
                    "${_basicrenderer_directstorage_root}/bin"
                NO_DEFAULT_PATH)
        endif()
    endforeach()

    if(BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR AND BASICRENDERER_DIRECTSTORAGE_LIBRARY)
        add_library(BasicRenderer_DirectStorage UNKNOWN IMPORTED)
        set_target_properties(BasicRenderer_DirectStorage PROPERTIES
            IMPORTED_LOCATION "${BASICRENDERER_DIRECTSTORAGE_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR}")
        set(BASICRENDERER_HAS_DIRECTSTORAGE TRUE)
        message(STATUS "BasicRenderer: DirectStorage SDK found at ${BASICRENDERER_DIRECTSTORAGE_INCLUDE_DIR}")
    else()
        message(STATUS "BasicRenderer: DirectStorage SDK not found. Runtime support will compile as a fallback-only stub.")
    endif()
endif()

# Build tool for code generation
add_executable(resource_codegen
  "generators/resource_codegen.cpp"
)

target_link_libraries(resource_codegen
  PRIVATE
    nlohmann_json::nlohmann_json
    fmt::fmt
)

set(BASICRENDERER_DEMO_TARGET BasicRendererDemo)

set(SOURCES
    # src
    "src/Scene/Views/DefaultDirection.cpp"
    "src/Runtime/Renderer/RendererGraphConstruction.cpp"
    "src/Runtime/Resources/VideoMemory.cpp"
    "src/Runtime/ProcessEnd.cpp"
    "src/Runtime/Renderer/RendererLifecycle.cpp"
    "src/Runtime/Renderer/RendererFrameRendering.cpp"
    "src/Runtime/Renderer/RendererFrameUpdate.cpp"
    "src/Runtime/Renderer/RendererPipeline.cpp"
    "src/Runtime/Renderer/RendererResources.cpp"
    "src/Runtime/Renderer/RendererSceneSync.cpp"
    "src/Runtime/Renderer/RendererSceneIngestion.cpp"
    "src/Runtime/Renderer/RendererSceneApi.cpp"
    "src/Runtime/Renderer/FrameBuildWorker.cpp"
    # src/Camera
    "src/Camera/Lens/LensManager.cpp"
    "src/Camera/Lens/GhostFlareManager.cpp"
    # src/Animation
    "src/Animation/Playback/AnimationClip.cpp"
    "src/Animation/Playback/AnimationController.cpp"
    "src/Animation/Skeletons/Skeleton.cpp"
    "src/Animation/Skeletons/SkeletonManager.cpp"
    # src/Assets
    "src/Pipeline/ShaderCompilation/ShaderArtifactCompilation.cpp"
    "src/Assets/Textures/Processing/TextureProcessingManager.cpp"
    "src/Assets/Textures/Processing/TextureProcessingRequests.cpp"
    # src/Diagnostics
    "src/Pipeline/Diagnostics/PipelineControl.cpp"
    "src/Diagnostics/Renderer/RendererDiagnostics.cpp"
    "src/Terrain/Diagnostics/TerrainRvtTelemetry.cpp"
    "src/Diagnostics/Renderer/RendererTelemetryRequests.cpp"
    "src/Diagnostics/Menu/ExternalUi.cpp"
    "src/Diagnostics/Renderer/RendererCLodInspection.cpp"
    "src/Diagnostics/Renderer/CLodPixelPick.cpp"
    "src/Diagnostics/Renderer/RendererCLodTelemetryRequests.cpp"
    # src/Factories
    "src/Assets/Textures/TextureFactory.cpp"
    "src/Assets/Textures/RenderPasses/MipmappingPass.cpp"
    "src/Assets/Textures/RenderPasses/BC7CompressionPasses.cpp"
    # src/FidelityFX
    "src/PostProcessing/FidelityFX/Backend/FfxBackendAdapters.cpp"
    "src/PostProcessing/FidelityFX/Backend/FfxBackendDX12.cpp"
    "src/PostProcessing/FidelityFX/Backend/FfxBackendVulkan.cpp"
    # src/Import
    "src/Assets/Import/NIF/BRNiflyClient.cpp"
    "src/Assets/Cache/CLodCacheIdentityUsd.cpp"
    "src/Assets/Import/GlTF/GlTFGeometryExtractor.cpp"
    "src/Assets/Import/GlTF/GlTFLoader.cpp"
    "src/Assets/Import/ModelLoader.cpp"
    "src/Assets/Import/ImportProfile.cpp"
    "src/Assets/Import/SceneCache.cpp"
    "src/Assets/Import/SceneManifest.cpp"
    "src/Assets/Import/NIF/NifLoader.cpp"
    "src/Assets/GeometryProcessing/Reyes/ObjectReyesAtlasBaker.cpp"
    "src/Assets/Import/RenderableAsset.cpp"
    "src/Assets/Cache/Sha256.h"
    "src/Assets/Cache/Skeleton/SkeletonArtifactCache.cpp"
    "src/Assets/Import/AlphaCoverage.cpp"
    "src/Assets/Import/AlphaCoverage.h"
    "src/Assets/Import/USD/USDGeometryExtractor.cpp"
    "src/Assets/Import/USD/USDLoader.cpp"
    "src/Assets/Import/USD/USDStageEntryPoints.cpp"
    "src/Assets/Import/USD/USDFileImport.cpp"
    "src/Assets/Import/USD/USDMaterialConversion.cpp"
    "src/Assets/Import/USD/USDMaterialShaders.cpp"
    "src/Assets/Import/USD/USDSkeletonConversion.cpp"
    "src/Assets/Import/USD/USDGeometryConversion.cpp"
    "src/Assets/Import/USD/USDAssetAssembly.cpp"
    "src/Assets/Import/USD/USDMaterialCache.cpp"
    "src/Assets/Import/USD/USDMaterialNetwork.cpp"
    "src/Assets/Import/ImageHeader.cpp"
    "include/BasicRenderer/Assets/USD/USDPreprocess.h"
    # src/Lighting
    "src/Lighting/Environment/EnvironmentManager.cpp"
    "src/Lighting/Lights/LightManager.cpp"
    "src/Lighting/Lights/LocalShadowSelection.cpp"
    "src/Lighting/PathTracing/PathTracePrograms.cpp"
    "src/Lighting/PathTracing/PathTracePrograms.h"
    "src/Lighting/PathTracing/RenderPasses/PathTracePass.cpp"
    "src/Lighting/PathTracing/RenderPasses/PathTracePass.h"
    "src/Integrations/Materials/MaterialDescriptionGraph.cpp"
    "src/Integrations/Materials/MaterialDescriptionGraph.h"
    "src/Integrations/Stochastic/BrStochastic.cpp"
    "src/Integrations/Stochastic/BrStochastic.h"
    "src/Integrations/Terrain/BrTerrain.cpp"
    "src/Integrations/Terrain/BrTerrain.h"
    "src/Integrations/Terrain/BrTerrainLayerList.cpp"
    "src/Integrations/Terrain/BrTerrainLayerList.h"
    "src/Lighting/Environment/RenderPasses/brdfIntegrationPass.h"
    "src/Lighting/Environment/RenderPasses/EnvironmentConversionPass.h"
    "src/Lighting/Environment/RenderPasses/EnvironmentFilterPass.h"
    "src/Lighting/Environment/RenderPasses/EnvironmentSHPass.h"
    "src/Lighting/Environment/RenderPasses/SkyboxRenderPass.h"
    # src/Integrations/Materials (material store, slab registry; module parts until Materials_Module_Plan.md stage 5/8) and src/Assets/Textures/Streaming
    "src/Integrations/Materials/Store/Material.cpp"
    "src/Integrations/Materials/Store/MaterialManager.cpp"
    "src/Integrations/Materials/Store/MaterialCoverage.cpp"
    "src/Integrations/Materials/Store/MaterialCoverageRow.h"
    "src/Assets/Textures/Streaming/MaterialTextureStreaming.cpp"
    "src/Assets/Textures/Streaming/MaterialTextureTransferService.cpp"
    "src/Assets/Textures/Streaming/TextureStreamingManager.cpp"
    # src/Menu
    "src/Diagnostics/Menu/Panels/FrameTaskGraphPanel.cpp"
    "src/Diagnostics/Menu/Panels/PassTimingPanel.cpp"
    "src/Diagnostics/Menu/Panels/AutoAliasPanel.cpp"
    "src/Diagnostics/Menu/Panels/SceneExplorerPanel.cpp"
    "src/Diagnostics/Menu/RenderPasses/MenuDrawData.cpp"
    "src/Diagnostics/Menu/Panels/EnvironmentPanel.cpp"
    "src/Diagnostics/Menu/Panels/OutputPanel.cpp"
    "src/Diagnostics/Menu/Panels/PostProcessingPanel.cpp"
    "src/Diagnostics/Menu/MenuRuntime.cpp"
    # src/Runtime
    "src/Scene/Objects/IndirectCommandBufferManager.cpp"
    "src/Runtime/IO/DirectStorageManager.cpp"
    "src/Runtime/IO/ReadbackManager.cpp"
    "src/Runtime/IO/ReadbackCaptureService.cpp"
    "src/Runtime/Device/RenderDeviceAccess.cpp"
    "src/Pipeline/PipelineState/CommandSignatureManager.cpp"
    "src/Runtime/Settings/SettingAccess.cpp"
    "src/Runtime/Settings/RendererSettings.cpp"
    # src/PostProcessing
    "src/Integrations/CORTAO/BrCortao.cpp"
    "src/Integrations/DepthPyramid/BrDepthPyramid.cpp"
    "src/PostProcessing/FidelityFX/FFXManager.cpp"
    "src/PostProcessing/Reflections/ScreenSpaceReflectionsGenerationService.cpp"
    "src/PostProcessing/Upscaling/UpscalingGenerationService.cpp"
    "src/PostProcessing/Upscaling/UpscalingManager.cpp"
    # src/Terrain
    "src/Terrain/Residency/TerrainManager.cpp"
    # src/Runtime / src/Assets
    "src/Runtime/Device/DeviceManager.cpp"
    "src/Pipeline/PipelineState/OrgPipelineCompiler.cpp"
    "src/Pipeline/PipelineState/PipelineLibrary.cpp"
    "src/Pipeline/PipelineState/PSOManager.cpp"
    "src/Runtime/Resources/ResourceManager.cpp"
    "src/Pipeline/ShaderCompilation/CompileCostReport.h"
    "src/Pipeline/ShaderCompilation/DxcScalableMalloc.h"
    "src/Pipeline/ShaderCompilation/RendererShaderStore.h"
    "src/Pipeline/ShaderCompilation/RendererShaderStore.cpp"
    "src/Runtime/Scheduling/GraphSchedulerAdapter.cpp"
    "src/Runtime/Scheduling/MemoryBoundedTasks.cpp"
    # src/Mesh
    "src/Assets/Geometry/Mesh.cpp"
    "src/Assets/Import/ClusterLODMergedMesh.cpp"
    "src/Assets/Geometry/MeshInstance.cpp"
    "src/Assets/Geometry/MeshInstanceFactory.cpp"
    "src/Integrations/CLod/MeshManager.cpp"
    # src/Render
    "src/Runtime/StateGraph/AsyncStateGraph.cpp"
    "src/Runtime/StateGraph/RendererGraphAdapters.h"
    "src/Runtime/StateGraph/RendererGraphAdapters.cpp"
    "src/Runtime/StateGraph/GraphDiagnostics.h"
    "src/Runtime/StateGraph/GraphTrace.h"
    "src/Runtime/StateGraph/RendererGraphTrace.cpp"
    "src/Runtime/StateGraph/RendererGraphTraceFormat.h"
    "src/Runtime/StateGraph/RendererGraphTraceReport.cpp"
    "src/Runtime/StateGraph/CapacityProvider.cpp"
    "src/Diagnostics/Scene/DebugSceneSnapshotService.cpp"
    "src/Integrations/CLod/GeometryBufferStateArtifacts.cpp"
    "src/Integrations/CLod/Publication/GeometryResidencyStateArtifacts.cpp"
    "src/Scene/Objects/IndirectStateArtifacts.cpp"
    "src/Lighting/Lights/LightStateArtifacts.cpp"
    "src/Integrations/Materials/Evaluation/BrMaterialEvaluation.cpp"
    "src/Integrations/Materials/Programs/BrMaterialPrograms.cpp"
    "src/Integrations/Materials/Programs/BrMeshStreams.cpp"
    "src/Integrations/Materials/Programs/BrProviderResources.cpp"
    "src/Integrations/Materials/Store/MaterialStateArtifacts.cpp"
    "src/Scene/Objects/ObjectBufferStateArtifacts.cpp"
    "src/Scene/Objects/MovedObjectRows.cpp"
    "src/Scene/Objects/MovedObjectRows.h"
    "src/Runtime/Publication/PersistentRendererPublication.cpp"
    "src/Animation/Pose/PoseInstanceRegistrationService.cpp"
    "src/Animation/Pose/PoseStateArtifacts.cpp"
    "src/Runtime/Publication/PublishedRendererState.cpp"
    "src/Runtime/GraphIntegration/RenderGraphIOService.cpp"
    "src/Runtime/GraphIntegration/FrameBuild.cpp"
    "src/Runtime/GraphIntegration/TextureJobGraph.cpp"
    "src/Runtime/GraphIntegration/EnvironmentJobGraph.cpp"
    "src/Runtime/Publication/RendererStateRequestService.cpp"
    "src/Runtime/Publication/BrModulePublicationService.cpp"
    "src/Scene/Ingestion/SceneAssetRequestService.cpp"
    "src/Scene/Ingestion/SceneEntityMaterializationService.cpp"
    "src/Scene/Ingestion/SceneEntityRenderState.cpp"
    "src/Assets/Geometry/MeshCollisionProxy.cpp"
    "src/Scene/Ingestion/SceneRenderBridge.cpp"
    "src/Scene/Ingestion/SceneRenderableResidencyService.cpp"
    "src/Scene/Ingestion/SceneSourceStateStore.cpp"
    "src/Pipeline/ShaderCompilation/ShaderVariantRequestService.cpp"
    "src/Integrations/CLod/StaticGeometryRequestService.cpp"
    "src/Integrations/Materials/Store/StaticMaterialRequestService.cpp"
    "src/Scene/Objects/StaticObjectRequestService.cpp"
    "src/Runtime/Publication/StaticStateArtifacts.cpp"
    "src/Scene/Objects/StaticWorkloadRequestService.cpp"
    "src/Runtime/Scheduling/TbbTaskService.cpp"
    "src/Terrain/Residency/TerrainStateArtifacts.cpp"
    "src/Assets/Textures/Streaming/TextureBindingArtifacts.cpp"
    "src/Assets/Textures/Streaming/TextureImageTableArtifacts.cpp"
    "src/Runtime/Resources/VersionedBuffers/VersionedGpuBufferArtifacts.cpp"
    "src/Scene/Views/ViewStateArtifacts.cpp"
    # src/Render/GraphExtensions
    # src/Render/Pipeline
    "src/Pipeline/Recipes/PipelineRecipe.cpp"
    # BasicRenderer as an ORGModuleServices module host (include/BasicRenderer/Modules/BrModuleHost.h)
    "src/Modules/BrModuleHost.cpp"
    "include/BasicRenderer/Modules/BrModuleHost.h"
    "src/Modules/BrModuleTextureService.cpp"
    "src/Modules/BrModuleTextureService.h"
    # src/RenderPasses
    "src/Scene/Views/RenderPasses/PrimaryCameraUploadPass.cpp"
    "src/Scene/Objects/RenderPasses/MovedObjectUploadPass.cpp"
    "src/Scene/Objects/RenderPasses/MovedObjectUploadPass.h"
    "src/Lighting/Clustered/RenderPasses/LightCullingPass.h"
    "src/Scene/Views/RenderPasses/ClearVisibilityBufferPass.h"
    "src/Diagnostics/RenderPasses/DebugGridPass.h"
    "src/Lighting/Shading/RenderPasses/DeferredShadingPass.h"
    "src/Lighting/Shading/RenderPasses/SlabTileClassificationPasses.h"
    "src/Lighting/Shading/RenderPasses/RayTracedShadowPass.h"
    "src/Lighting/Subsurface/RenderPasses/RayTracedSubsurfacePass.h"
    "src/Lighting/Subsurface/RenderPasses/ScreenSpaceSubsurfacePass.h"
    "src/Lighting/Transmission/RenderPasses/TransmissionBackgroundPass.h"
    "src/Diagnostics/RenderPasses/DebugSpheresPass.h"
    "src/Diagnostics/RenderPasses/DebugSkeletonPass.h"
    "src/Runtime/Frame/RenderPasses/PresentPass.h"
    "src/Scene/Views/RenderPasses/PrimaryDepthCopyPass.h"
    "src/Scene/Views/RenderPasses/PrimaryCameraUploadPass.h"
    "src/Integrations/DepthPyramid/BrDepthPyramid.h"
    "src/Scene/Views/RenderPasses/LinearDepthHistoryCopyPass.h"
    "src/PostProcessing/AmbientOcclusion/AmbientOcclusionSettings.h"
    "src/Integrations/CORTAO/BrCortao.h"
    "src/PostProcessing/AmbientOcclusion/RenderPasses/XeGTAODenoisePass.h"
    "src/PostProcessing/AmbientOcclusion/RenderPasses/XeGTAOFilterPass.h"
    "src/PostProcessing/AmbientOcclusion/RenderPasses/XeGTAOMainPass.h"
    "src/PostProcessing/Bloom/RenderPasses/BloomBlendPass.h"
    "src/PostProcessing/Bloom/RenderPasses/BloomSamplePass.h"
    "src/Diagnostics/RenderPasses/DebugResolvePass.h"
    "src/PostProcessing/Upscaling/RenderPasses/DilateMotionVectorsPass.h"
    "src/PostProcessing/Exposure/ExposureRange.h"
    "src/PostProcessing/Exposure/RenderPasses/luminanceHistogram.h"
    "src/PostProcessing/Exposure/RenderPasses/luminanceHistogramAverage.h"
    "src/Lighting/Environment/RenderPasses/SpecularIBLPass.h"
    "src/PostProcessing/ToneMapping/RenderPasses/Tonemapping.h"
    # src/Resources
    "src/Assets/Textures/Texture.cpp"
    # src/Resources/Buffers
    "src/Runtime/Resources/Buffers/DynamicStructuredBuffer.cpp"
    "src/Runtime/Resources/Buffers/SortedUnsignedIntBuffer.cpp"
    # src/Scene
    "src/Scene/ECS/ECSManager.cpp"
    "src/Scene/ECS/RendererECSManager.cpp"
    "src/Scene/Environment.cpp"
    "src/Scene/Objects/ObjectManager.cpp"
    "src/Scene/Scene.cpp"
    "src/Scene/Views/ViewManager.cpp"
    # src/StaticImport
    "src/Assets/Textures/Pipeline/TexturePipeline.cpp"
    "src/Assets/Textures/Pipeline/TexturePipelineArtifacts.cpp"
    "src/Assets/Textures/Pipeline/ProvidedTextures.cpp"
    "src/Assets/Textures/Pipeline/Ktx2Textures.cpp"
    "src/StaticImport/ImportedAssetLibrary.cpp"
    "src/StaticImport/StaticImportCoordinator.cpp"
    "src/StaticImport/StaticImportRuntime.cpp"
    "src/StaticImport/MergedMeshAssetSource.cpp"
    "src/StaticImport/StaticImportStreamingPump.cpp"
    "src/StaticImport/StaticSceneRecipe.cpp"
    # src/Telemetry
    "src/Diagnostics/Telemetry/NvPerfIntegration.cpp"
    "src/Diagnostics/Telemetry/SamplingControlServer.cpp"
    "src/Diagnostics/SettingsCommands.cpp"
    "src/Diagnostics/Telemetry/StatisticalSampler.cpp"
    # src/Integrations/Transparency
    "src/Integrations/Transparency/BrOitBindings.h"
    "src/Integrations/Transparency/BrOitBindings.cpp"
    # src/Utilities
    "src/Assets/Textures/Cache/ProcessedTextureCacheCheck.cpp"
    "src/Assets/Textures/Cache/ProcessedTextureCacheIndex.cpp"
    "src/Utilities/MathUtils.cpp"
    "src/Assets/Textures/Import/StbImage.cpp"
    "src/Utilities/Utilities.cpp"
    # src/Integrations
    "src/Integrations/BrModuleFrames.h"
    "src/Integrations/BrModuleFrames.cpp"
    "src/Integrations/BrModuleShaderRoots.h"
    "src/Integrations/BrModuleShaderRoots.cpp"
    "src/Integrations/Materials/BrMaterialsExecutor.h"
    "src/Integrations/Materials/BrMaterialsExecutor.cpp"
    "src/Integrations/CLod/BrCLodSceneInputs.cpp"
    "src/Integrations/CLod/BrCLodPublishedState.cpp"
    "src/Integrations/CLod/BrCLodInstanceChanges.cpp"
    "src/Integrations/CLod/BrCLodBindings.cpp"
    "src/Integrations/VirtualShadows/BrVsmBindings.cpp"
    "src/Integrations/VirtualShadows/BrVsmFrame.cpp"
    "src/Integrations/CLod/BrCLodHost.cpp"
    "src/Integrations/CLod/BrCLodFrameSource.cpp"
    "src/Integrations/CLod/BrCLodRuntime.cpp"
    "src/Integrations/CLod/BrCLodRasterBuckets.cpp"
    "src/Integrations/CLod/BrCLodDebugPanel.cpp"
    "src/Pipeline/PipelineState/RtShaderTable.cpp"
)
set(BASICRENDERER_DEMO_SOURCE "${BASICRENDERER_SOURCE_ROOT}/src/BasicRenderer.cpp")
set(BASICRENDERER_SAMPLING_CONTROL_SOURCE "${BASICRENDERER_SOURCE_ROOT}/src/Diagnostics/Telemetry/StatisticalSamplingControl.cpp")


if(EXISTS "${BASICRENDERER_REPO_ROOT}/xatlas/source/xatlas/xatlas.cpp")
    add_library(xatlas STATIC "${BASICRENDERER_REPO_ROOT}/xatlas/source/xatlas/xatlas.cpp")
    target_include_directories(xatlas PUBLIC "${BASICRENDERER_REPO_ROOT}/xatlas/source/xatlas")
    set_target_properties(xatlas PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON)
endif()

if(EXISTS "${BASICRENDERER_REPO_ROOT}/geometry-central/CMakeLists.txt" AND NOT TARGET geometry-central)
    set(SUITESPARSE OFF CACHE BOOL "Enable SuiteSparse for geometry-central." FORCE)
    add_subdirectory("${BASICRENDERER_REPO_ROOT}/geometry-central" "${CMAKE_CURRENT_BINARY_DIR}/_deps/geometry-central" EXCLUDE_FROM_ALL)
    set_property(TARGET geometry-central PROPERTY INTERFACE_COMPILE_DEFINITIONS "")
endif()

add_library(${PROJECT_NAME} STATIC ${SOURCES})
# The import converters' fingerprints (cmake/SourceFingerprint.cmake): the code that turns a NIF into a cached payload, and the
# code that turns a USD file into a material manifest. Each cache stores its converter's and rejects a file written by other code,
# so a converter change rebuilds it without a hand-bumped version. BRNifly writes the USD stage the NIF path converts, so the stage
# conversion is in both lists; what only a USD file reaches (the importer by path, UsdShade networks and the manifest) is in the
# USD list alone, and an edit to it leaves the NIF payloads warm. NiflyDLL (PyNifly, a runtime DLL) parses the NIF for BRNifly, so
# PyNifly's checked-out commit counts too.
include("${BASICRENDERER_REPO_ROOT}/cmake/SourceFingerprint.cmake")
set(_br_import_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/Assets/Import")
set(_br_import_shared_files
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Assets/Cache/Sha256.h"
    "${_br_import_dir}/AlphaCoverage.cpp"
    "${_br_import_dir}/AlphaCoverage.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Import/VoxelCutOut.h"
    "${_br_import_dir}/USD/USDAssetAssembly.cpp"
    "${_br_import_dir}/USD/USDAssetAssembly.h"
    "${_br_import_dir}/USD/USDGeometryConversion.cpp"
    "${_br_import_dir}/USD/USDGeometryConversion.h"
    "${_br_import_dir}/USD/USDGeometryExtractor.cpp"
    "${_br_import_dir}/USD/USDImportState.h"
    "${_br_import_dir}/USD/USDLoader.cpp"
    "${_br_import_dir}/USD/USDMaterialConversion.cpp"
    "${_br_import_dir}/USD/USDMaterialConversion.h"
    "${_br_import_dir}/USD/USDSkeletonConversion.cpp"
    "${_br_import_dir}/USD/USDSkeletonConversion.h"
    "${_br_import_dir}/USD/USDStageEntryPoints.cpp"
    "${_br_import_dir}/USD/USDStageHelpers.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Import/USDGeometryExtractor.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/USD/USDLoader.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/MaterialDescription.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/MaterialGlint.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Geometry/Mesh.h"
    # Material::ToCacheDescription is what the payload and manifest writers serialize.
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Integrations/Materials/Store/Material.cpp"
    # The material's source they write after it (OP11.2b): MaterialGraphSource and the Skyrim library's argument block.
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Material.h"
    "${BASICRENDERER_REPO_ROOT}/Plugins/Materials/libraries/skyrim/include/ORGMaterials/Skyrim/SkyrimMaterial.h"
    "${BASICRENDERER_REPO_ROOT}/Plugins/Materials/libraries/skyrim/src/SkyrimMaterial.cpp")
set(_br_import_nif_files
    "${BASICRENDERER_REPO_ROOT}/BRNifly/src/main.cpp"
    "${_br_import_dir}/NIF/NifLoader.cpp"
    "${_br_import_dir}/NIF/BRNiflyClient.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Import/NifLoader.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Import/BRNiflyClient.h")
set(_br_import_usd_files
    "${_br_import_dir}/ImageHeader.cpp"
    "${_br_import_dir}/ImageHeader.h"
    "${_br_import_dir}/USD/USDFileImport.cpp"
    "${_br_import_dir}/USD/USDMaterialCache.cpp"
    "${_br_import_dir}/USD/USDMaterialNetwork.cpp"
    "${_br_import_dir}/USD/USDMaterialNetwork.h"
    "${_br_import_dir}/USD/USDMaterialShaders.cpp"
    "${_br_import_dir}/USD/USDMaterialShaders.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/Import/USDMaterialCache.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/BasicRenderer/Assets/USD/USDPreprocess.h")
# A converter file missing from the lists would leave stale caches: every file of the two folders must be in one.
file(GLOB _br_import_present "${_br_import_dir}/USD/*" "${_br_import_dir}/NIF/*")
foreach(_file IN LISTS _br_import_present)
    if(NOT _file IN_LIST _br_import_shared_files AND NOT _file IN_LIST _br_import_nif_files AND NOT _file IN_LIST _br_import_usd_files)
        message(FATAL_ERROR "${_file} is in no import converter fingerprint list: add it to the shared, NIF or USD list above")
    endif()
endforeach()
basicrenderer_add_source_fingerprint(BasicRendererNifConverterFingerprint
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/BasicRenderer/Generated/NifConverterFingerprint.h"
    SYMBOL kNifConverterFingerprint
    ROOT "${BASICRENDERER_REPO_ROOT}"
    FILES ${_br_import_shared_files} ${_br_import_nif_files}
    GIT_CHECKOUTS "${BASICRENDERER_REPO_ROOT}/PyNifly")
basicrenderer_add_source_fingerprint(BasicRendererUsdConverterFingerprint
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/BasicRenderer/Generated/UsdConverterFingerprint.h"
    SYMBOL kUsdConverterFingerprint
    ROOT "${BASICRENDERER_REPO_ROOT}"
    FILES ${_br_import_shared_files} ${_br_import_usd_files})
add_dependencies(${PROJECT_NAME} BasicRendererNifConverterFingerprint BasicRendererUsdConverterFingerprint)
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# The physical lens's CPU reference (prescriptions, exact tracing, pupil and distortion tables): LensManager builds the
# path tracer's lens data with it. lenses/ is linked beside the runtime like shaders/ (below); the source directory is the
# last place LensManager looks.
target_link_libraries(${PROJECT_NAME} PRIVATE LensCore)
# The materials module (Plugins/Materials, docs/material/Materials_Module_Plan.md): Core, without OpenRenderGraph (the slab
# material language Integrations/Materials lowers descriptions to, the program runtime), and Org, the module object and its passes.
# Core is public: MaterialProgramBinding.h names its programs. The Skyrim library (Plugins/Materials/libraries/skyrim, OP11) is public too: MaterialDescriptionGraph.h names its
# argument block.
target_link_libraries(${PROJECT_NAME} PUBLIC ORGMaterials::Core ORGMaterials::MaterialsSkyrim PRIVATE ORGMaterials::Org)
target_compile_definitions(${PROJECT_NAME} PRIVATE BASICRENDERER_LENS_SOURCE_DIR="${BASICRENDERER_REPO_ROOT}/lenses")
include(${BASICRENDERER_REPO_ROOT}/ORGModuleServices/cmake/AsyncStateGraph.cmake)
# The default module publication service (ORGModuleServices::ModulePublication), built with the renderer so it stays compiling.
include(${BASICRENDERER_REPO_ROOT}/ORGModuleServices/cmake/ModulePublication.cmake)
target_link_libraries(${PROJECT_NAME} PRIVATE ORGModuleServices::AsyncStateGraph)
add_library(BasicRendererHeaders INTERFACE)
add_library(BasicRenderer::Headers ALIAS BasicRendererHeaders)
target_include_directories(BasicRendererHeaders INTERFACE
    "${BASICRENDERER_SOURCE_ROOT}/include"
    # CLod's public headers (ORGClusterLOD/..., ThirdParty/meshoptimizer/clusterlod.h), which BasicRenderer's public headers include.
    "${BASICRENDERER_REPO_ROOT}/Plugins/ClusterLOD/include"
    # The VSM's public headers (ORGVirtualShadowMaps/...): the writer contract BasicRenderer's caster header aliases.
    "${BASICRENDERER_REPO_ROOT}/Plugins/VirtualShadows/include"
    # The transparency module's contract (ORGTransparency/...): the AVBOIT passes and CLod's transparent output use it.
    "${BASICRENDERER_REPO_ROOT}/Plugins/Transparency/include"
    # The materials module's public headers (ORGMaterials/...): the shared GPU row types ShaderBuffers.h aliases, and its names.
    "${BASICRENDERER_REPO_ROOT}/Plugins/Materials/include")
target_link_libraries(BasicRendererHeaders INTERFACE ORGModuleServices::AsyncPrimitives)
target_link_libraries(${PROJECT_NAME} PUBLIC BasicRendererHeaders)
# The VSM library: its writer contract and invalidation queue.
target_link_libraries(${PROJECT_NAME} PUBLIC ORGVirtualShadows::Core)
# The CLod runtime (Plugins/ClusterLOD: CLodRuntime), a library of the module's own, compiled without the renderer's headers. The
# root adds the module with CLOD_BUILD_RUNTIME on.
target_link_libraries(${PROJECT_NAME} PRIVATE ORGClusterLOD::Runtime)
# The transparency module's AVBOIT extension (Plugins/Transparency).
target_link_libraries(${PROJECT_NAME} PRIVATE ORGTransparency::Avboit)
# CORTAO screen-space AO (Plugins/CORTAO).
target_link_libraries(${PROJECT_NAME} PRIVATE ORGCORTAO::CORTAO)
# The depth pyramid (Plugins/DepthPyramid).
target_link_libraries(${PROJECT_NAME} PRIVATE ORGDepthPyramid::DepthPyramid)
# Stochastic direct lighting (Plugins/StochasticLighting).
target_link_libraries(${PROJECT_NAME} PRIVATE ORGStochasticLighting::StochasticLighting)
# Terrain texturing (Plugins/Terrain).
target_link_libraries(${PROJECT_NAME} PRIVATE ORGTerrain::Terrain)
# The module host's public header (Modules/BrModuleHost.h) names ORGModuleServices' module services.
target_link_libraries(${PROJECT_NAME} PUBLIC ORGModuleServices::ORGModuleServices)
# TBB::tbb is USD's bundled legacy TBB; BasicRenderer uses the oneTBB headers, whose import library (tbb12) comes from vcpkg.
set(_br_vcpkg_installed_dir "${VCPKG_INSTALLED_DIR}")
if(NOT _br_vcpkg_installed_dir)
    set(_br_vcpkg_installed_dir "${_VCPKG_INSTALLED_DIR}")
endif()
find_library(BASICRENDERER_VCPKG_TBB12_LIBRARY NAMES tbb12
    PATHS "${_br_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/lib" NO_DEFAULT_PATH)
if(BASICRENDERER_VCPKG_TBB12_LIBRARY)
    target_link_libraries(${PROJECT_NAME} PUBLIC "${BASICRENDERER_VCPKG_TBB12_LIBRARY}")
endif()
# The menu draws ORG's memory and schedule inspectors.
foreach(_br_org_ui OpenRenderGraph::MemoryUI OpenRenderGraph::ScheduleUI)
    if(TARGET ${_br_org_ui})
        target_link_libraries(${PROJECT_NAME} PUBLIC ${_br_org_ui})
    endif()
endforeach()
target_sources(${PROJECT_NAME} PRIVATE
    "src/Runtime/Publication/PersistentRendererPublication.h"
    "src/Runtime/Publication/PersistentRendererPublication.cpp")
add_library(BasicRenderer::BasicRenderer ALIAS ${PROJECT_NAME})
foreach(_basicrenderer_api_category IN ITEMS
    Runtime Scene Assets Streaming Pipeline Extensions Diagnostics)
    add_executable(BasicRendererApi${_basicrenderer_api_category}Smoke
        "tests/BuildTreeApiConsumer/${_basicrenderer_api_category}.cpp")
    target_compile_features(BasicRendererApi${_basicrenderer_api_category}Smoke PRIVATE cxx_std_23)
    target_link_libraries(BasicRendererApi${_basicrenderer_api_category}Smoke
        PRIVATE BasicRenderer::BasicRenderer)
endforeach()
add_library(BasicRendererPublicHeaderSmoke OBJECT
    "tests/PublicHeaders/Assets_ClusterLODShaderTypes.cpp"
    "tests/PublicHeaders/Assets_ContributorProgram.cpp"
    "tests/PublicHeaders/Assets_Import_Filetypes.cpp"
    "tests/PublicHeaders/Assets_Import_ImportProfile.cpp"
    "tests/PublicHeaders/Assets_Import_SceneCache.cpp"
    "tests/PublicHeaders/Assets_Import_SceneManifest.cpp"
    "tests/PublicHeaders/Assets_Import_VoxelCutOut.cpp"
    "tests/PublicHeaders/Assets_MaterialBlendState.cpp"
    "tests/PublicHeaders/Assets_MaterialCoverage.cpp"
    "tests/PublicHeaders/Assets_MaterialOverlay.cpp"
    "tests/PublicHeaders/Assets_MaterialTextureStreaming.cpp"
    "tests/PublicHeaders/Assets_TechniqueDescriptor.cpp"
    "tests/PublicHeaders/Assets_TextureResidency.cpp"
    "tests/PublicHeaders/Extensions_Input_InputAction.cpp"
    "tests/PublicHeaders/Extensions_Input_InputContext.cpp"
    "tests/PublicHeaders/Scene_RendererComponents.cpp"
    "tests/PublicHeaders/Pipeline_PipelineKind.cpp"
    "tests/PublicHeaders/Assets_CachePaths.cpp"
    "tests/PublicHeaders/Assets_CLodCacheIdentity.cpp"
    "tests/PublicHeaders/Assets_CLodCacheStore.cpp"
    "tests/PublicHeaders/Scene_SceneFrameSnapshot.cpp"
    "tests/PublicHeaders/Scene_FrustumUtilities.cpp"
    "tests/PublicHeaders/Pipeline_ShaderVariantRequestService.cpp"
    "tests/PublicHeaders/Scene_SceneIngestionServices.cpp"
    "tests/PublicHeaders/Scene_SceneRenderBridge.cpp"
    "tests/PublicHeaders/Extensions_RenderContext.cpp"
    "tests/PublicHeaders/Extensions_DynamicStructuredBuffer.cpp"
    "tests/PublicHeaders/Extensions_Buffers_BufferView.cpp"
    "tests/PublicHeaders/Extensions_Buffers_DynamicBuffer.cpp"
    "tests/PublicHeaders/Extensions_Buffers_LazyDynamicStructuredBuffer.cpp"
    "tests/PublicHeaders/Extensions_Buffers_MemoryBlock.cpp"
    "tests/PublicHeaders/Extensions_Buffers_PagePool.cpp"
    "tests/PublicHeaders/Extensions_Buffers_SortedUnsignedIntBuffer.cpp"
    "tests/PublicHeaders/Extensions_PublishedStateResourceResolver.cpp"
    "tests/PublicHeaders/Extensions_ResourceComponent.cpp"
    "tests/PublicHeaders/Assets_ClusterLODTypes.cpp"
    "tests/PublicHeaders/Assets_MaterialFlags.cpp"
    "tests/PublicHeaders/Assets_ClusterLODUtilities.cpp"
    "tests/PublicHeaders/Assets_SGGX.cpp"
    "tests/PublicHeaders/Assets_DefaultCLodSettings.cpp"
    "tests/PublicHeaders/Assets_MeshData.cpp"
    "tests/PublicHeaders/Assets_MaterialDescription.cpp"
    "tests/PublicHeaders/Assets_DefaultedOptional.cpp"
    "tests/PublicHeaders/Assets_GeometryMesh.cpp"
    "tests/PublicHeaders/Assets_GeometryMeshInstance.cpp"
    "tests/PublicHeaders/Assets_GeometryMeshInstanceFactory.cpp"
    "tests/PublicHeaders/Assets_GeometryVertexLayout.cpp"
    "tests/PublicHeaders/Assets_ImportedAsset.cpp"
    "tests/PublicHeaders/Assets_ImportSettings.cpp"
    "tests/PublicHeaders/Assets_ImportModelLoader.cpp"
    "tests/PublicHeaders/Assets_Import_AssimpGeometryExtractor.cpp"
    "tests/PublicHeaders/Assets_Import_BRNiflyClient.cpp"
    "tests/PublicHeaders/Assets_Import_CLodCache.cpp"
    "tests/PublicHeaders/Assets_Import_CLodOpacityMicromapCache.cpp"
    "tests/PublicHeaders/Assets_Import_ClusterLODMergedMesh.cpp"
    "tests/PublicHeaders/StaticImport_MergedMeshAssetSource.cpp"
    "tests/PublicHeaders/Assets_Import_GlTFGeometryExtractor.cpp"
    "tests/PublicHeaders/Assets_Import_USDGeometryExtractor.cpp"
    "tests/PublicHeaders/Assets_Import_USDMaterialCache.cpp"
    "tests/PublicHeaders/Assets_Import_MeshPreprocessData.cpp"
    "tests/PublicHeaders/Assets_Import_RenderablePrototypeGeometry.cpp"
    "tests/PublicHeaders/Assets_Import_ObjectReyesAtlasCache.cpp"
    "tests/PublicHeaders/Assets_Import_CLodCacheLoader.cpp"
    "tests/PublicHeaders/Assets_Import_VoxelGroupBuilder.cpp"
    "tests/PublicHeaders/Assets_ImportNifLoader.cpp"
    "tests/PublicHeaders/Assets_USDLoader.cpp"
    "tests/PublicHeaders/Assets_USDPreprocess.cpp"
    "tests/PublicHeaders/Assets_RenderableAsset.cpp"
    "tests/PublicHeaders/Assets_TextureTypes.cpp"
    "tests/PublicHeaders/Assets_Texture.cpp"
    "tests/PublicHeaders/Assets_CpuTextureSampler.cpp"
    "tests/PublicHeaders/Assets_Material.cpp"
    "tests/PublicHeaders/Assets_TextureProcessingRequests.cpp"
    "tests/PublicHeaders/Assets_ShaderArtifactCompilation.cpp"
    "tests/PublicHeaders/Diagnostics_SamplingReadinessSnapshot.cpp"
    "tests/PublicHeaders/Diagnostics_MaterialTextureStreamingStats.cpp"
    "tests/PublicHeaders/Diagnostics_MaterialProgramStats.cpp"
    "tests/PublicHeaders/Diagnostics_ModulePublicationStats.cpp"
    "tests/PublicHeaders/Diagnostics_OutputTypes.cpp"
    "tests/PublicHeaders/Diagnostics_TerrainRvtTelemetry.cpp"
    "tests/PublicHeaders/Diagnostics_CLodTelemetry.cpp"
    "tests/PublicHeaders/Diagnostics_PipelineControl.cpp"
    "tests/PublicHeaders/Diagnostics_NvPerfIntegration.cpp"
    "tests/PublicHeaders/Diagnostics_StatisticalSampler.cpp"
    "tests/PublicHeaders/Diagnostics_SamplingControlServer.cpp"
    "tests/PublicHeaders/Diagnostics_ControlCommandRegistry.cpp"
    "tests/PublicHeaders/Diagnostics_SettingsCommands.cpp"
    "tests/PublicHeaders/Runtime_EnvironmentOverrides.cpp"
    "tests/PublicHeaders/Runtime_ProcessEnd.cpp"
    "tests/PublicHeaders/Runtime_VideoMemory.cpp"
    "tests/PublicHeaders/Runtime_Detail_FrameRevisions.cpp"
    "tests/PublicHeaders/Diagnostics_ReadbackCaptures.cpp"
    "tests/PublicHeaders/Pipeline_PipelineDesc.cpp"
    "tests/PublicHeaders/Extensions_Buffers_StructuredBackingFlags.cpp"
    "tests/PublicHeaders/Extensions_RenderGraphExtensionRegistration.cpp"
    "tests/PublicHeaders/Extensions_SceneEntityRenderState.cpp"
    "tests/PublicHeaders/Extensions_MeshCollisionProxy.cpp"
    "tests/PublicHeaders/Extensions_ShaderCompilationTypes.cpp"
    "tests/PublicHeaders/Extensions_SettingAccess.cpp"
    "tests/PublicHeaders/Extensions_InputManager.cpp"
    "tests/PublicHeaders/Extensions_BuiltinResources.cpp"
    "tests/PublicHeaders/Extensions_ShaderBuffers.cpp"
    "tests/PublicHeaders/Extensions_IndirectCommand.cpp"
    "tests/PublicHeaders/Extensions_VirtualShadowCasterProvider.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodCommon.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodGpuTypes.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodModule.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodRayTracing.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodSettings.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodRasterPipelines.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryReyesTessellationTable.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodPagePool.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodRuntime.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodOptions.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodGeometryTypes.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodResourceNames.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodShaderInterfaces.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodFrame.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodHost.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometryCLodBuildContext.cpp"
    "tests/PublicHeaders/Extensions_ProducerPersistentState.cpp"
    "tests/PublicHeaders/Pipeline_PipelineRecipe.cpp"
    "tests/PublicHeaders/Modules_BrModuleHost.cpp"
    "tests/PublicHeaders/Pipeline_PSOFlags.cpp"
    "tests/PublicHeaders/Pipeline_RenderPhase.cpp"
    "tests/PublicHeaders/Pipeline_DrawWorkload.cpp"
    "tests/PublicHeaders/Pipeline_MaterialBinKeys.cpp"
    "tests/PublicHeaders/Pipeline_MeshDrawWorkload.cpp"
    "tests/PublicHeaders/Pipeline_RendererSettings.cpp"
    "tests/PublicHeaders/Pipeline_CLodOptions.cpp"
    "tests/PublicHeaders/Pipeline_CLodRasterBucketTraits.cpp"
    "tests/PublicHeaders/Pipeline_UpscalingTypes.cpp"
    "tests/PublicHeaders/Renderer.cpp"
    "tests/PublicHeaders/Scene_Components.cpp"
    "tests/PublicHeaders/Scene_AnimationAnimation.cpp"
    "tests/PublicHeaders/Scene_AnimationAnimationClip.cpp"
    "tests/PublicHeaders/Scene_AnimationAnimationController.cpp"
    "tests/PublicHeaders/Scene_AnimationDynamicWindMetadata.cpp"
    "tests/PublicHeaders/Scene_AnimationKeyframe.cpp"
    "tests/PublicHeaders/Scene_AnimationSkeleton.cpp"
    "tests/PublicHeaders/Scene_AnimationSkeletonArtifact.cpp"
    "tests/PublicHeaders/Scene_VertexFlags.cpp"
    "tests/PublicHeaders/Scene_Environment.cpp"
    "tests/PublicHeaders/Scene_Scene.cpp"
    "tests/PublicHeaders/Scene_TerrainTypes.cpp"
    "tests/PublicHeaders/Streaming_ArtifactTypes.cpp"
    "tests/PublicHeaders/Streaming_CLodGeometryTypes.cpp"
    "tests/PublicHeaders/Streaming_DirectStorageRequest.cpp"
    "tests/PublicHeaders/Streaming_GeometryRequests.cpp"
    "tests/PublicHeaders/Streaming_MaterialRequests.cpp"
    "tests/PublicHeaders/Streaming_ObjectRequests.cpp"
    "tests/PublicHeaders/Streaming_PublishedTypes.cpp"
    "tests/PublicHeaders/Streaming_PoseState.cpp"
    "tests/PublicHeaders/Streaming_PublishedRendererState.cpp"
    "tests/PublicHeaders/Streaming_SkinnedAssemblySlots.cpp"
    "tests/PublicHeaders/Streaming_StaticObjectRequestService.cpp"
    "tests/PublicHeaders/Streaming_StaticSceneArtifacts.cpp"
    "tests/PublicHeaders/Streaming_RendererStateArtifacts.cpp"
    "tests/PublicHeaders/Streaming_SceneAssetRequestService.cpp"
    "tests/PublicHeaders/Streaming_StaticGeometryRequestService.cpp"
    "tests/PublicHeaders/Streaming_StaticMaterialRequestService.cpp"
    "tests/PublicHeaders/Streaming_StaticWorkloadRequestService.cpp"
    "tests/PublicHeaders/Streaming_WorkloadRequests.cpp"
    "tests/PublicHeaders/Streaming_VersionedGpuBuffer.cpp"
    "tests/PublicHeaders/Streaming_RendererStateRequestService.cpp"
    "tests/PublicHeaders/Streaming_MemoryBoundedTasks.cpp"
    "tests/PublicHeaders/Streaming_TaskScheduler.cpp"
    "tests/PublicHeaders/Streaming_SerializedTaskPump.cpp"
    "tests/PublicHeaders/Extensions_EnvironmentWorkService.cpp"
    "tests/PublicHeaders/Extensions_WindPaletteService.cpp"
    "tests/PublicHeaders/Pipeline_RasterBucketFlags.cpp"
    "tests/PublicHeaders/Streaming_LightStateArtifacts.cpp"
    "tests/PublicHeaders/Streaming_ViewStateArtifacts.cpp"
    "tests/PublicHeaders/Runtime_Detail_DepthHistoryService.cpp"
    "tests/PublicHeaders/Runtime_Detail_PoseInstanceRegistrationService.cpp"
    "tests/PublicHeaders/Runtime_Detail_SceneEntityMaterializationService.cpp"
    "tests/PublicHeaders/Runtime_Detail_SceneRenderableResidencyService.cpp"
    "tests/PublicHeaders/Runtime_Detail_SceneSourceStateStore.cpp"
    "tests/PublicHeaders/Runtime_Detail_FrameTimer.cpp"
    "tests/PublicHeaders/Runtime_Detail_MaterialEvaluationBuildInputs.cpp"
    "tests/PublicHeaders/Assets_CLodPageDecoder.cpp"
    "tests/PublicHeaders/Assets_CachePack.cpp"
    "tests/PublicHeaders/Assets_ClusterLODNormalSpread.cpp"
    "tests/PublicHeaders/Assets_ClusterLODTextureColor.cpp"
    "tests/PublicHeaders/Assets_ClusterLODTextureDecode.cpp"
    "tests/PublicHeaders/Assets_ClusterLODUvRemap.cpp"
    "tests/PublicHeaders/Assets_Import_ClusterLODMergeHierarchy.cpp"
    "tests/PublicHeaders/Assets_MaterialGlint.cpp"
    "tests/PublicHeaders/Assets_MaterialProgramBinding.cpp"
    "tests/PublicHeaders/Assets_TexturePipeline.cpp"
    "tests/PublicHeaders/Assets_VoxelSurfaceTrace.cpp"
    "tests/PublicHeaders/Diagnostics_CLodPixelPick.cpp"
    "tests/PublicHeaders/Diagnostics_ExternalUi.cpp"
    "tests/PublicHeaders/Extensions_DynamicWindField.cpp"
    "tests/PublicHeaders/Extensions_FrameEpochs.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometry_CLodAnchors.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometry_CLodDiagnostics.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometry_CLodInstances.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometry_CLodSceneInput.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometry_CLodTelemetry.cpp"
    "tests/PublicHeaders/Extensions_VirtualGeometry_CLodVisKeySpace.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportAdvancedAccess.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportCapacityBroker.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportIdentity.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportMessages.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportPreparation.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportRequests.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportSupport.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticImportWorkScheduler.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StaticRootUses.cpp"
    "tests/PublicHeaders/StaticImport_Advanced_StreamingQueues.cpp"
    "tests/PublicHeaders/StaticImport_ImportedAssetLibrary.cpp"
    "tests/PublicHeaders/StaticImport_StaticAssetSource.cpp"
    "tests/PublicHeaders/StaticImport_StaticImportExtension.cpp"
    "tests/PublicHeaders/StaticImport_StaticImportRuntime.cpp"
    "tests/PublicHeaders/StaticImport_StaticImportSettings.cpp"
    "tests/PublicHeaders/StaticImport_StaticImportShared.cpp"
    "tests/PublicHeaders/StaticImport_StaticSceneRecipe.cpp"
    "tests/PublicHeaders/StaticImport_StaticStreamCounters.cpp"
    "tests/PublicHeaders/Streaming_GraphSchedulerAdapter.cpp"
    "tests/PublicHeaders/Streaming_RootHandle.cpp"
)
target_link_libraries(BasicRendererPublicHeaderSmoke PRIVATE ${PROJECT_NAME})
add_dependencies(BasicRendererPublicHeaderSmoke Generate_BuiltinResources)
target_compile_features(BasicRendererPublicHeaderSmoke PRIVATE cxx_std_23)
if(BASICRENDERER_BUILD_INTEROP_VALIDATION)
    add_library(SARPInteropValidation STATIC
        "${BASICRENDERER_SOURCE_ROOT}/validation/SARPInteropValidation.cpp")
    target_compile_features(SARPInteropValidation PRIVATE cxx_std_23)
    target_include_directories(SARPInteropValidation PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
    target_link_libraries(SARPInteropValidation PRIVATE OpenRenderGraph::OpenRenderGraph ${BASICRENDERER_SPDLOG_TARGET})
    target_link_libraries(${PROJECT_NAME} PRIVATE SARPInteropValidation)
    target_compile_definitions(${PROJECT_NAME} PUBLIC BASICRENDERER_HAS_INTEROP_VALIDATION=1)
else()
    target_compile_definitions(${PROJECT_NAME} PUBLIC BASICRENDERER_HAS_INTEROP_VALIDATION=0)
endif()
add_executable(${BASICRENDERER_DEMO_TARGET} WIN32 "${BASICRENDERER_DEMO_SOURCE}" "${BASICRENDERER_SOURCE_ROOT}/src/BasicRendererDemo.manifest")
target_include_directories(${BASICRENDERER_DEMO_TARGET} PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
# C# scenarios (--script); see Scripting/ and docs/scripting.md.
if(BASICRENDERER_SCRIPTING_AVAILABLE)
    target_link_libraries(${BASICRENDERER_DEMO_TARGET} PRIVATE BasicRenderer::ScriptingRenderer)
    target_compile_definitions(${BASICRENDERER_DEMO_TARGET} PRIVATE BASICRENDERER_HAS_SCRIPTING=1)
    # Beside the exe, and in the runtime root it is run from (D3D\, shaders\ and the rest live there).
    basicrenderer_scripting_deploy(${BASICRENDERER_DEMO_TARGET}
        DESTINATIONS "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>" "${BASICRENDERER_OUTPUT_ROOT}")
else()
    target_compile_definitions(${BASICRENDERER_DEMO_TARGET} PRIVATE BASICRENDERER_HAS_SCRIPTING=0)
endif()
# The demo's material.program command loads MaterialX documents (docs/material/Materials_Program_Bins.md): an importer, so it
# links the loader. The renderer library links it too since OP9.4 (owner answer Q1: the materials module's loader may load
# .mtlx at run time): the terrain's material is the terrain module's document (BrTerrain.cpp). The loader's target is defined
# after this directory, so link by name.
if(BASICRENDERER_WITH_MATERIALX AND TARGET MaterialXCore)
    target_link_libraries(${PROJECT_NAME} PRIVATE ORGMaterialsMtlx)
    target_compile_definitions(${PROJECT_NAME} PRIVATE BASICRENDERER_HAS_MTLX=1)
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE BASICRENDERER_HAS_MTLX=0)
endif()
if(BASICRENDERER_WITH_MATERIALX AND TARGET MaterialXCore)
    # The MaterialX libraries, orgmlib and the terrain module's libraries (its nodes and the land blend's bodies, OP9.4) load
    # beside every program document from the staged module folders (DemoMtlxLibraries, BasicRenderer.cpp).
    target_link_libraries(${BASICRENDERER_DEMO_TARGET} PRIVATE ORGMaterialsMtlx ORGTerrain::Terrain)
    target_compile_definitions(${BASICRENDERER_DEMO_TARGET} PRIVATE BASICRENDERER_DEMO_HAS_MTLX=1)
else()
    target_compile_definitions(${BASICRENDERER_DEMO_TARGET} PRIVATE BASICRENDERER_DEMO_HAS_MTLX=0)
endif()
add_executable(GraphTraceReport
    "${BASICRENDERER_SOURCE_ROOT}/src/Diagnostics/Telemetry/GraphTraceReport.cpp"
    "${BASICRENDERER_SOURCE_ROOT}/src/Runtime/StateGraph/RendererGraphTraceReport.cpp")
target_compile_features(GraphTraceReport PRIVATE cxx_std_23)
target_include_directories(GraphTraceReport PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_link_libraries(GraphTraceReport PRIVATE BasicRendererHeaders)
target_compile_definitions(GraphTraceReport PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
# PSOManager's BRSL step (prune and slot rewrite) as a tool, for timing shader compiles offline
# (scripts/material_program_compile_time.py).
if(TARGET ORGModuleServices::ShaderSlots)
    add_executable(ShaderSlotsRewrite "${BASICRENDERER_SOURCE_ROOT}/src/Pipeline/ShaderCompilation/ShaderSlotsRewriteTool.cpp")
    target_compile_features(ShaderSlotsRewrite PRIVATE cxx_std_20)
    target_link_libraries(ShaderSlotsRewrite PRIVATE ORGModuleServices::ShaderSlots)
endif()
# In-process DXC scaling (one compiler on many threads, as the preprocess compiles) against separate dxc.exe processes.
add_executable(DxcCompileBench "${BASICRENDERER_SOURCE_ROOT}/src/Pipeline/ShaderCompilation/DxcCompileBenchTool.cpp")
target_compile_features(DxcCompileBench PRIVATE cxx_std_20)
target_include_directories(DxcCompileBench PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include")
add_executable(StatisticalSamplingControl "${BASICRENDERER_SAMPLING_CONTROL_SOURCE}")
target_compile_features(StatisticalSamplingControl PRIVATE cxx_std_23)
target_link_libraries(StatisticalSamplingControl PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(StatisticalSamplingControl PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
set_target_properties(${BASICRENDERER_DEMO_TARGET} PROPERTIES
    OUTPUT_NAME ${PROJECT_NAME}
    ARCHIVE_OUTPUT_NAME ${BASICRENDERER_DEMO_TARGET}
)
add_executable(ShaderPreprocessTests "tests/ShaderPreprocessTests.cpp")
add_executable(SkeletonArtifactCacheTests "tests/SkeletonArtifactCacheTests.cpp")
# White-box tests of CLod runtime internals (CLodUploadStream, the culling and raster passes) see the runtime's private sources.
set(BASICRENDERER_CLOD_RUNTIME_PRIVATE_DIR "$<TARGET_PROPERTY:CLodRuntime,SOURCE_DIR>/src/Runtime")
add_executable(PipelineRecipeTests "tests/PipelineRecipeTests.cpp")
add_executable(RendererShaderStoreTests "tests/RendererShaderStoreTests.cpp")
add_executable(MaterialBinTests "tests/MaterialBinTests.cpp")
add_executable(MaterialOwnershipGuardTests "tests/MaterialOwnershipGuardTests.cpp")
add_executable(MaterialDescriptionGraphTests "tests/MaterialDescriptionGraphTests.cpp")
add_executable(VirtualShadowBudgetTests "tests/VirtualShadowBudgetTests.cpp")
add_executable(BoundedSpscQueueTests "tests/BoundedSpscQueueTests.cpp")
add_executable(TextureStreamingPolicyTests "tests/TextureStreamingPolicyTests.cpp")
target_include_directories(TextureStreamingPolicyTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_compile_features(TextureStreamingPolicyTests PRIVATE cxx_std_20)
add_executable(TaskSchedulerManagerTests "tests/TaskSchedulerManagerTests.cpp")
target_link_libraries(TaskSchedulerManagerTests PRIVATE ${PROJECT_NAME})
target_compile_features(TaskSchedulerManagerTests PRIVATE cxx_std_23)
add_executable(MemoryBoundedTasksTests "tests/MemoryBoundedTasksTests.cpp")
target_link_libraries(MemoryBoundedTasksTests PRIVATE ${PROJECT_NAME})
target_compile_features(MemoryBoundedTasksTests PRIVATE cxx_std_23)

add_executable(Ktx2TextureTests "tests/Ktx2TextureTests.cpp")
target_link_libraries(Ktx2TextureTests PRIVATE ${PROJECT_NAME} KTX::ktx)
target_compile_features(Ktx2TextureTests PRIVATE cxx_std_23)

add_executable(CachePackTests "tests/CachePackTests.cpp")
target_link_libraries(CachePackTests PRIVATE ${PROJECT_NAME})
target_compile_features(CachePackTests PRIVATE cxx_std_23)

add_executable(MergeHierarchyTests "tests/MergeHierarchyTests.cpp")
target_link_libraries(MergeHierarchyTests PRIVATE CLodBuildCore CLodBrSupport)
target_include_directories(MergeHierarchyTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(MergeHierarchyTests PRIVATE cxx_std_23)
target_compile_definitions(MergeHierarchyTests PRIVATE NOMINMAX)

add_executable(CLodCacheFormatTests "tests/CLodCacheFormatTests.cpp")
target_link_libraries(CLodCacheFormatTests PRIVATE CLodBuildCore CLodBrSupport KTX::ktx)  # libktx writes the KTX2 decoder test's files
target_compile_features(CLodCacheFormatTests PRIVATE cxx_std_23)
target_include_directories(CLodCacheFormatTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "$<TARGET_PROPERTY:CLodBuildCore,SOURCE_DIR>/src")
target_compile_definitions(CLodCacheFormatTests PRIVATE NOMINMAX)

add_executable(AsyncStateGraphTests "tests/AsyncStateGraphTests.cpp")
target_link_libraries(AsyncStateGraphTests PRIVATE ${PROJECT_NAME})
target_compile_features(AsyncStateGraphTests PRIVATE cxx_std_23)
target_include_directories(AsyncStateGraphTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src" "${BASICRENDERER_CLOD_RUNTIME_PRIVATE_DIR}")
# The rendering modules with a host that offers less than BasicRenderer: no settings, late settings, frames of the wrong size.
add_executable(RenderingModuleHostTests "tests/RenderingModuleHostTests.cpp")
target_link_libraries(RenderingModuleHostTests PRIVATE ${PROJECT_NAME} ORGCORTAO::CORTAO ORGStochasticLighting::StochasticLighting)
target_compile_features(RenderingModuleHostTests PRIVATE cxx_std_23)
target_include_directories(RenderingModuleHostTests PRIVATE "${BASICRENDERER_REPO_ROOT}/Plugins/CORTAO/src"
    "${BASICRENDERER_REPO_ROOT}/Plugins/StochasticLighting/src")
# The module publication service's groups stay atomic over the renderer's state graph and publisher (no device).
add_executable(ModulePublicationTests "tests/ModulePublicationTests.cpp")
target_link_libraries(ModulePublicationTests PRIVATE ${PROJECT_NAME})
target_compile_features(ModulePublicationTests PRIVATE cxx_std_23)
target_include_directories(ModulePublicationTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
if(WIN32)
    add_executable(GraphJobTests "tests/GraphJobTests.cpp")
    target_link_libraries(GraphJobTests PRIVATE ${PROJECT_NAME} ORGModuleServices::AsyncStateGraph
        ORGModuleServices::ORGModuleServices dxgi)
    target_compile_features(GraphJobTests PRIVATE cxx_std_23)
    target_compile_definitions(GraphJobTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    # slabClosureEval.hlsli on WARP against SlabCore's f64 reference (docs/material/Slab_Implementation_Plan.md P1.5).
    add_executable(SlabGpuTests "tests/SlabGpuTests.cpp")
    target_link_libraries(SlabGpuTests PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(SlabGpuTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include")
    target_compile_features(SlabGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(SlabGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_GPU_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_gpu_test.hlsl\""
        "SLAB_STORAGE_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_storage_test.hlsl\""
        "SLAB_BINDING_SPAN_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_binding_span_test.hlsl\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    # slabCompose.hlsli on WARP against SlabCore's f64 composition reference (P2.3).
    add_executable(SlabComposeGpuTests "tests/SlabComposeGpuTests.cpp")
    target_link_libraries(SlabComposeGpuTests PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(SlabComposeGpuTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include")
    target_compile_features(SlabComposeGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(SlabComposeGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_COMPOSE_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_compose_test.hlsl\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    # slabSurface.hlsli (the shared closure lighting API, P4.0) on WARP against SlabCore's SlabSurfaceModel.
    add_executable(SlabSurfaceGpuTests "tests/SlabSurfaceGpuTests.cpp")
    target_link_libraries(SlabSurfaceGpuTests PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(SlabSurfaceGpuTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include")
    target_compile_features(SlabSurfaceGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(SlabSurfaceGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_SURFACE_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_surface_test.hlsl\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    # The rendering modules' compute shaders on the GPU, without a graph: the depth pyramid's mips against a CPU reduction, the
    # terrain RVT's frame reset, the terrain's dielectric F0.
    add_executable(RenderingModuleGpuTests "tests/RenderingModuleGpuTests.cpp")
    target_link_libraries(RenderingModuleGpuTests PRIVATE ORGDepthPyramid::DepthPyramid ORGTerrain::Terrain Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(RenderingModuleGpuTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include" "${BASICRENDERER_REPO_ROOT}/Plugins/DepthPyramid/src")
    target_compile_features(RenderingModuleGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(RenderingModuleGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "DEPTH_PYRAMID_SHADER=L\"${CMAKE_BINARY_DIR}/BasicRenderer/DepthPyramidShaders/DepthPyramid.hlsl\""
        "TERRAIN_RVT_FRAME_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/terrain_rvt_frame_test.hlsl\""
        "TERRAIN_DIELECTRIC_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/terrain_dielectric_test.hlsl\""
        "TERRAIN_HOST_STUB_DIR=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/terrain_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\""
        # The module ABI headers as the VSM stages them.
        "MODULE_ABI_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer/VsmShaders\"")
    # Every slab kind's HLSL through the generated dispatch on WARP against its SlabCore model, the example kind from outside
    # the materials module registered (P5b.5).
    add_executable(SlabKindGenericGpuTests "tests/SlabKindGenericGpuTests.cpp")
    target_link_libraries(SlabKindGenericGpuTests PRIVATE ORGExampleMaterialKinds::ExampleMaterialKinds Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(SlabKindGenericGpuTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include" "${BASICRENDERER_REPO_ROOT}/Plugins/ExampleMaterialKinds/tests")
    target_compile_features(SlabKindGenericGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(SlabKindGenericGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_KIND_GENERIC_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_kind_generic_test.hlsl\""
        "EXAMPLE_KINDS_SHADER_DIR=\"${BASICRENDERER_REPO_ROOT}/Plugins/ExampleMaterialKinds/shaders\""
        "TEST_KINDS_SHADER_DIR=\"${BASICRENDERER_REPO_ROOT}/Plugins/ExampleMaterialKinds/tests/TestKinds\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    # W170's canary: DXC compiling a kind method that calls a sibling method, in a child process (the crash takes it down).
    # Passes while DXC crashes there; fails once a DXC update compiles it, when the kinds' free-function workaround can go.
    add_executable(DxcSiblingMethodTests "tests/DxcSiblingMethodTests.cpp")
    target_link_libraries(DxcSiblingMethodTests PRIVATE ORGExampleMaterialKinds::ExampleMaterialKinds Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(DxcSiblingMethodTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include" "${BASICRENDERER_REPO_ROOT}/Plugins/ExampleMaterialKinds/tests")
    target_compile_features(DxcSiblingMethodTests PRIVATE cxx_std_23)
    target_compile_definitions(DxcSiblingMethodTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_KIND_GENERIC_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/slab_kind_generic_test.hlsl\""
        "EXAMPLE_KINDS_SHADER_DIR=\"${BASICRENDERER_REPO_ROOT}/Plugins/ExampleMaterialKinds/shaders\""
        "TEST_KINDS_SHADER_DIR=\"${BASICRENDERER_REPO_ROOT}/Plugins/ExampleMaterialKinds/tests/TestKinds\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    # The imported MaterialX node functions (mxStdlib.hlsli, Materials_Overhaul_Plan.md §4.3) on WARP against their C++ twins in
    # SlabCore, every function through the generated dispatch; also compiled at cs_6_6. Reads the staged MaterialsShaders/
    # (the root CMakeLists makes it depend on the staging).
    add_executable(MaterialsNodeImportGpuTests "tests/MaterialsNodeImportGpuTests.cpp")
    target_link_libraries(MaterialsNodeImportGpuTests PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(MaterialsNodeImportGpuTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/include")
    target_compile_features(MaterialsNodeImportGpuTests PRIVATE cxx_std_23)
    target_compile_definitions(MaterialsNodeImportGpuTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "MX_STDLIB_TEST_SHADER=L\"${BASICRENDERER_SOURCE_ROOT}/tests/data/mx_stdlib_test.hlsl\""
        "SLAB_GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
endif()
target_include_directories(BoundedSpscQueueTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src" "${BASICRENDERER_REPO_ROOT}/Plugins/ClusterLOD/include")
target_compile_features(BoundedSpscQueueTests PRIVATE cxx_std_23)
add_executable(CLodCoordinatorTests "tests/CLodCoordinatorTests.cpp")
add_executable(StatisticalSamplerTests "tests/StatisticalSamplerTests.cpp")
target_compile_features(StatisticalSamplerTests PRIVATE cxx_std_23)
target_compile_definitions(StatisticalSamplerTests PRIVATE
    STATISTICAL_SAMPLER_TEST_CONFIG="${BASICRENDERER_SOURCE_ROOT}/tests/data/statistical_sampler.json")
target_link_libraries(StatisticalSamplerTests PRIVATE ${PROJECT_NAME})
target_include_directories(CLodCoordinatorTests PRIVATE
    "${BASICRENDERER_SOURCE_ROOT}/include"
    "${BASICRENDERER_SOURCE_ROOT}/src"
    "${BASICRENDERER_REPO_ROOT}/OpenRenderGraph/include")
target_compile_features(CLodCoordinatorTests PRIVATE cxx_std_23)
target_include_directories(CLodCoordinatorTests PRIVATE "${BASICRENDERER_CLOD_RUNTIME_PRIVATE_DIR}")
target_link_libraries(CLodCoordinatorTests PRIVATE ${PROJECT_NAME})

set(BASICRENDERER_IMGUI_SOURCE_VERSION "1.91.9" CACHE STRING "ImGui source release used when vcpkg's transient build tree is unavailable.")
set(_basicrenderer_imgui_vulkan_backend_candidates)
if(DEFINED VCPKG_INSTALLED_DIR)
    file(GLOB _basicrenderer_imgui_vulkan_backend_candidates CONFIGURE_DEPENDS
        "${VCPKG_INSTALLED_DIR}/vcpkg/blds/imgui/src/*/backends/imgui_impl_vulkan.cpp")
endif()
if(NOT _basicrenderer_imgui_vulkan_backend_candidates)
    file(GLOB _basicrenderer_imgui_vulkan_backend_candidates CONFIGURE_DEPENDS
        "${CMAKE_BINARY_DIR}/vcpkg_installed/vcpkg/blds/imgui/src/*/backends/imgui_impl_vulkan.cpp")
endif()
if(NOT _basicrenderer_imgui_vulkan_backend_candidates)
    file(GLOB _basicrenderer_imgui_vulkan_backend_candidates CONFIGURE_DEPENDS
        "${BASICRENDERER_REPO_ROOT}/out/build/*/vcpkg_installed/vcpkg/blds/imgui/src/*/backends/imgui_impl_vulkan.cpp")
endif()
if(NOT _basicrenderer_imgui_vulkan_backend_candidates)
    set(_basicrenderer_imgui_archive "${CMAKE_BINARY_DIR}/_deps/ocornut-imgui-v${BASICRENDERER_IMGUI_SOURCE_VERSION}.tar.gz")
    set(_basicrenderer_imgui_source_dir "${CMAKE_BINARY_DIR}/_deps/imgui-${BASICRENDERER_IMGUI_SOURCE_VERSION}")

    set(_basicrenderer_imgui_cached_archives)
    if(DEFINED ENV{VCPKG_DOWNLOADS})
        list(APPEND _basicrenderer_imgui_cached_archives "$ENV{VCPKG_DOWNLOADS}/ocornut-imgui-v${BASICRENDERER_IMGUI_SOURCE_VERSION}.tar.gz")
    endif()
    if(DEFINED ENV{LOCALAPPDATA})
        list(APPEND _basicrenderer_imgui_cached_archives "$ENV{LOCALAPPDATA}/vcpkg/downloads/ocornut-imgui-v${BASICRENDERER_IMGUI_SOURCE_VERSION}.tar.gz")
    endif()

    foreach(_basicrenderer_imgui_cached_archive IN LISTS _basicrenderer_imgui_cached_archives)
        if(EXISTS "${_basicrenderer_imgui_cached_archive}")
            set(_basicrenderer_imgui_archive "${_basicrenderer_imgui_cached_archive}")
            break()
        endif()
    endforeach()

    if(NOT EXISTS "${_basicrenderer_imgui_archive}")
        file(DOWNLOAD
            "https://github.com/ocornut/imgui/archive/refs/tags/v${BASICRENDERER_IMGUI_SOURCE_VERSION}.tar.gz"
            "${_basicrenderer_imgui_archive}"
            EXPECTED_HASH SHA512=c9393bd9f6b49b036ad6ab3ba4d972876c6f60ce7f5c13a7a56ff11b3559ea3211b0caa03eed10b4f4fbe9c371e14f7f24866bd476652f543f3ed3aa878ea930
            TLS_VERIFY ON
            STATUS _basicrenderer_imgui_download_status)
        list(GET _basicrenderer_imgui_download_status 0 _basicrenderer_imgui_download_result)
        if(NOT _basicrenderer_imgui_download_result EQUAL 0)
            list(GET _basicrenderer_imgui_download_status 1 _basicrenderer_imgui_download_message)
            message(FATAL_ERROR "BasicRenderer: failed to download ImGui ${BASICRENDERER_IMGUI_SOURCE_VERSION} source archive: ${_basicrenderer_imgui_download_message}")
        endif()
    endif()

    if(NOT EXISTS "${_basicrenderer_imgui_source_dir}/backends/imgui_impl_vulkan.cpp")
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E tar xzf "${_basicrenderer_imgui_archive}"
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/_deps"
            RESULT_VARIABLE _basicrenderer_imgui_extract_result)
        if(NOT _basicrenderer_imgui_extract_result EQUAL 0)
            message(FATAL_ERROR "BasicRenderer: failed to extract ImGui source archive '${_basicrenderer_imgui_archive}'.")
        endif()
    endif()

    if(EXISTS "${_basicrenderer_imgui_source_dir}/backends/imgui_impl_vulkan.cpp")
        list(APPEND _basicrenderer_imgui_vulkan_backend_candidates
            "${_basicrenderer_imgui_source_dir}/backends/imgui_impl_vulkan.cpp")
    endif()
endif()
if(_basicrenderer_imgui_vulkan_backend_candidates)
    list(SORT _basicrenderer_imgui_vulkan_backend_candidates)
    list(GET _basicrenderer_imgui_vulkan_backend_candidates 0 _basicrenderer_imgui_vulkan_backend)
    target_sources(${PROJECT_NAME} PRIVATE "${_basicrenderer_imgui_vulkan_backend}")
    set_source_files_properties("${_basicrenderer_imgui_vulkan_backend}" PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON
        COMPILE_DEFINITIONS "IMGUI_IMPL_VULKAN_NO_PROTOTYPES;VK_USE_PLATFORM_WIN32_KHR"
        COMPILE_OPTIONS "$<IF:$<BOOL:${MSVC}>,/w,-w>")
else()
    message(FATAL_ERROR "BasicRenderer: imgui_impl_vulkan.cpp source was not found. Vulkan ImGui must compile the backend locally with IMGUI_IMPL_VULKAN_NO_PROTOTYPES instead of using the prebuilt imgui library backend.")
endif()

target_precompile_headers(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/pch.h")

if (CMAKE_VERSION VERSION_GREATER 3.14)
  set_property(TARGET ${PROJECT_NAME} PROPERTY CXX_STANDARD 23)
  set_property(TARGET ${BASICRENDERER_DEMO_TARGET} PROPERTY CXX_STANDARD 23)
  set_property(TARGET ShaderPreprocessTests PROPERTY CXX_STANDARD 23)
  set_property(TARGET SkeletonArtifactCacheTests PROPERTY CXX_STANDARD 23)
endif()

# br_generate_header(
#   TARGET <target to depend on>
#   NAME   <BaseName>                      # e.g. BuiltinResources (no extension)
#   JSON   <path/to/Generator.json>
#   OUT_DIR            <dir for .h>        # default: ${CMAKE_SOURCE_DIR}/BasicRenderer/generated
#   SHADER_OUT_DIR     <dir for .hlsli>    # default: ${CMAKE_SOURCE_DIR}/BasicRenderer/shaders/Generated
#   CODEGEN_TARGET     <target name>       # default: resource_codegen
#   NO_HLSL                                # optional: don't generate .hlsli
# )

set_target_properties(resource_codegen PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON )

function(br_generate_header)
  set(options NO_HLSL)
  set(oneValueArgs TARGET NAME JSON OUT_DIR SHADER_OUT_DIR CODEGEN_TARGET)
  cmake_parse_arguments(BRG "${options}" "${oneValueArgs}" "" ${ARGV})

  if(NOT BRG_TARGET) 
  message(FATAL_ERROR "br_generate_header: TARGET is required") 
  endif()
  if(NOT BRG_NAME)   
  message(FATAL_ERROR "br_generate_header: NAME is required")   
  endif()
  if(NOT BRG_JSON)   
  message(FATAL_ERROR "br_generate_header: JSON is required")   
  endif()

  # Defaults (match your existing layout)
  if(NOT BRG_OUT_DIR)
        set(BRG_OUT_DIR "${BASICRENDERER_SOURCE_ROOT}/generated")
  endif()
  if(NOT BRG_SHADER_OUT_DIR)
        set(BRG_SHADER_OUT_DIR "${BASICRENDERER_SOURCE_ROOT}/shaders/Generated")
  endif()
  if(NOT BRG_CODEGEN_TARGET)
    set(BRG_CODEGEN_TARGET resource_codegen)
  endif()

  # Paths
  set(_hdr "${BRG_OUT_DIR}/${BRG_NAME}.h")
  if(NOT BRG_NO_HLSL)
    set(_hlsli "${BRG_SHADER_OUT_DIR}/${BRG_NAME}.hlsli")
  endif()

  # Ensure output dirs exist at configure time (nice when building in a fresh tree)
  file(MAKE_DIRECTORY "${BRG_OUT_DIR}")
  if(_hlsli)
    file(MAKE_DIRECTORY "${BRG_SHADER_OUT_DIR}")
  endif()

  # Build the command and outputs
  set(_outputs "${_hdr}")
  if(_hlsli)
    list(APPEND _outputs "${_hlsli}")
  endif()

  # Use the built codegen executable path; also depend on the target + json
  add_custom_command(
    OUTPUT ${_outputs}
    COMMAND $<TARGET_FILE:${BRG_CODEGEN_TARGET}>
            "${BRG_JSON}"
            "${_hdr}"
            "$<IF:$<BOOL:${_hlsli}>,${_hlsli},>"
    DEPENDS ${BRG_CODEGEN_TARGET} "${BRG_JSON}"
    COMMENT "Generating ${BRG_NAME} from ${BRG_JSON}"
    VERBATIM
    USES_TERMINAL
  )

  # A named custom target to group the generation step
  set(_gen_target "Generate_${BRG_NAME}")
  add_custom_target(${_gen_target} DEPENDS ${_outputs})

  # Hook into the consuming target and include path
  add_dependencies(${BRG_TARGET} ${_gen_target})
  target_include_directories(${BRG_TARGET} PRIVATE "${BRG_OUT_DIR}")

endfunction()

br_generate_header(
  TARGET ${PROJECT_NAME}
  NAME   BuiltinResources
    JSON   "${BASICRENDERER_SOURCE_ROOT}/Generators/Templates/BuiltinResources.h.json"
    OUT_DIR        "${BASICRENDERER_SOURCE_ROOT}/generated"
    SHADER_OUT_DIR "${BASICRENDERER_SOURCE_ROOT}/shaders/Generated"
  NO_HLSL
)

br_generate_header(
  TARGET ${PROJECT_NAME}
  NAME   BuiltinRenderPasses
    JSON   "${BASICRENDERER_SOURCE_ROOT}/Generators/Templates/BuiltinRenderPasses.h.json"
    OUT_DIR        "${BASICRENDERER_SOURCE_ROOT}/generated"
    SHADER_OUT_DIR "${BASICRENDERER_SOURCE_ROOT}/shaders/Generated"
  NO_HLSL
)

#set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /Zi") # For MSVC
#set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /DEBUG /OPT:REF /OPT:ICF")

function(add_symlink_or_copy_per_config source destination IS_DIRECTORY target_name)
    cmake_parse_arguments(_args "" "" "IS_DIRECTORY;TARGET_NAME" ${ARGN})

    if (NOT target_name)
        get_filename_component(target_name "${destination}" NAME)
    endif()

    if (IS_DIRECTORY)
        add_custom_target("${target_name}_sync"
            COMMENT "Syncing directory ${destination} <- ${source}"
            VERBATIM
            COMMAND ${CMAKE_COMMAND} -E remove_directory "${destination}"
            COMMAND ${CMAKE_COMMAND} -E $<IF:$<CONFIG:Release>,copy_directory,create_symlink> "${source}" "${destination}"
        )
    else()
        add_custom_target("${target_name}_sync"
            COMMENT "Syncing file ${destination} <- ${source}"
            VERBATIM
            COMMAND ${CMAKE_COMMAND} -E remove "${destination}"
            COMMAND ${CMAKE_COMMAND} -E $<IF:$<CONFIG:Release>,copy,create_symlink> "${source}" "${destination}"
        )
    endif()
    add_dependencies(${PROJECT_NAME} "${target_name}_sync")
    add_dependencies(${BASICRENDERER_DEMO_TARGET} "${target_name}_sync")
endfunction()

set(SHADERS_SOURCE_DIR "${BASICRENDERER_SOURCE_ROOT}/shaders")
set(SHADERS_DEST_DIR "${BASICRENDERER_OUTPUT_ROOT}/shaders")

add_symlink_or_copy_per_config(
    "${SHADERS_SOURCE_DIR}"
    "${SHADERS_DEST_DIR}"
    TRUE  # IS_DIRECTORY
    "shaders"
)

add_symlink_or_copy_per_config(
    "${BASICRENDERER_REPO_ROOT}/lenses"
    "${BASICRENDERER_OUTPUT_ROOT}/lenses"
    TRUE  # IS_DIRECTORY
    "lenses"
)

set(MODELS_SRC_DIR "${BASICRENDERER_ASSETS_ROOT}/models")
set(MODELS_DEST_PATH "${BASICRENDERER_OUTPUT_ROOT}/models")

add_symlink_or_copy_per_config(
    "${MODELS_SRC_DIR}"
    "${MODELS_DEST_PATH}"
    TRUE  # IS_DIRECTORY
    "models"
)

set(TEXTURES_SRC_DIR "${BASICRENDERER_ASSETS_ROOT}/textures")
set(TEXTURES_DEST_PATH "${BASICRENDERER_OUTPUT_ROOT}/textures")

add_symlink_or_copy_per_config(
    "${TEXTURES_SRC_DIR}"
    "${TEXTURES_DEST_PATH}"
    TRUE  # IS_DIRECTORY
    "textures"
)

set(BUILTIN_TEXTURES_SRC_DIR "${BASICRENDERER_SOURCE_ROOT}/BuiltinTextures")
set(BUILTIN_TEXTURES_DEST_PATH "${BASICRENDERER_OUTPUT_ROOT}/BuiltinTextures")

add_symlink_or_copy_per_config(
    "${BUILTIN_TEXTURES_SRC_DIR}"
    "${BUILTIN_TEXTURES_DEST_PATH}"
    TRUE  # IS_DIRECTORY
    "builtin_textures"
)


set(tex_dir "${BASICRENDERER_OUTPUT_ROOT}/Textures")
set(tex_link "${BASICRENDERER_OUTPUT_ROOT}/textures")

INSTALL(CODE "execute_process( \
    COMMAND ${CMAKE_COMMAND} -E create_symlink \
    ${tex_dir} \
    ${tex_link}   \
    )"
)

set(COMPILER_BINARY_DIR "${BASICRENDERER_SOURCE_ROOT}/dxcompiler.dll")
set(COMPILER_DEST_FILE "${BASICRENDERER_OUTPUT_ROOT}/dxcompiler.dll")

add_symlink_or_copy_per_config(
    "${COMPILER_BINARY_DIR}"
    "${COMPILER_DEST_FILE}"
    FALSE  # IS_DIRECTORY
    "dxcompiler_dll"
)

set(SIGNING_BINARY_DIR "${BASICRENDERER_SOURCE_ROOT}/dxil.dll")
set(SIGNING_DEST_FILE "${BASICRENDERER_OUTPUT_ROOT}/dxil.dll")

add_symlink_or_copy_per_config(
    "${SIGNING_BINARY_DIR}"
    "${SIGNING_DEST_FILE}"
    FALSE  # IS_DIRECTORY
    "dxil_dll"
)

set(PIX_BINARY_DIR "${BASICRENDERER_SOURCE_ROOT}/WinPixEventRuntime.dll")
set(PIX_DEST_FILE "${BASICRENDERER_OUTPUT_ROOT}/WinPixEventRuntime.dll")

add_symlink_or_copy_per_config(
    "${PIX_BINARY_DIR}"
    "${PIX_DEST_FILE}"
    FALSE  # IS_DIRECTORY
    "winpix_dll"
)

set(D3D_SRC_DIR "${BASICRENDERER_SOURCE_ROOT}/D3D")
set(D3D_DEST_PATH "${BASICRENDERER_OUTPUT_ROOT}/D3D")

add_symlink_or_copy_per_config(
    "${D3D_SRC_DIR}"
    "${D3D_DEST_PATH}"
    TRUE  # IS_DIRECTORY
    "d3d"
)

set(SL_BINARY_DIR "${BASICRENDERER_SOURCE_ROOT}/sl.interposer.dll")
set(SL_DEST_FILE "${BASICRENDERER_OUTPUT_ROOT}/sl.interposer.dll")

add_symlink_or_copy_per_config(
    "${SL_BINARY_DIR}"
    "${SL_DEST_FILE}"
    FALSE  # IS_DIRECTORY
    "sl_interposer_dll"
)

set(NVSL_DIR "${BASICRENDERER_SOURCE_ROOT}/NVSL")
set(NVSL_FILE "${BASICRENDERER_OUTPUT_ROOT}/NVSL")

add_symlink_or_copy_per_config(
    "${NVSL_DIR}"
    "${NVSL_FILE}"
    TRUE  # IS_DIRECTORY
    "NVSL_DIR"
)

set(FFX_BIN_DIR "${BASICRENDERER_SOURCE_ROOT}/FFX/amd_fidelityfx_dx12.dll")
set(FFX_BIN_FILE "${BASICRENDERER_OUTPUT_ROOT}/amd_fidelityfx_dx12.dll")

add_symlink_or_copy_per_config(
    "${FFX_BIN_DIR}"
    "${FFX_BIN_FILE}"
    FALSE  # IS_DIRECTORY
    "FFX_dx12"
)

set(FFX_VK_BIN_DIR "${BASICRENDERER_SOURCE_ROOT}/FFX/amd_fidelityfx_vk.dll")
set(FFX_VK_BIN_FILE "${BASICRENDERER_OUTPUT_ROOT}/amd_fidelityfx_vk.dll")

add_symlink_or_copy_per_config(
    "${FFX_VK_BIN_DIR}"
    "${FFX_VK_BIN_FILE}"
    FALSE  # IS_DIRECTORY
    "FFX_vk"
)

set(FFX_BACKEND_DIR "${BASICRENDERER_SOURCE_ROOT}/FFX/ffx_backend_dx12_x64drel.dll")
set(FFX_BACKEND_FILE "${BASICRENDERER_OUTPUT_ROOT}/ffx_backend_dx12_x64drel.dll")

add_symlink_or_copy_per_config(
    "${FFX_BACKEND_DIR}"
    "${FFX_BACKEND_FILE}"
    FALSE  # IS_DIRECTORY
    "FFX_backend_dx12"
)

set(FFX_BACKEND_VK_DIR "${BASICRENDERER_SOURCE_ROOT}/FFX/ffx_backend_vk_x64drel.dll")
set(FFX_BACKEND_VK_FILE "${BASICRENDERER_OUTPUT_ROOT}/ffx_backend_vk_x64drel.dll")

add_symlink_or_copy_per_config(
    "${FFX_BACKEND_VK_DIR}"
    "${FFX_BACKEND_VK_FILE}"
    FALSE  # IS_DIRECTORY
    "FFX_backend_vk"
)

set(FFX_SSSR_DIR "${BASICRENDERER_SOURCE_ROOT}/FFX/ffx_sssr_x64drel.dll")
set(FFX_SSSR_FILE "${BASICRENDERER_OUTPUT_ROOT}/ffx_sssr_x64drel.dll")

add_symlink_or_copy_per_config(
    "${FFX_SSSR_DIR}"
    "${FFX_SSSR_FILE}"
    FALSE  # IS_DIRECTORY
    "FFX_sssr_dx12"
)

set(FFX_DENOISER_DIR "${BASICRENDERER_SOURCE_ROOT}/FFX/ffx_denoiser_x64drel.dll")
set(FFX_DENOISER_FILE "${BASICRENDERER_OUTPUT_ROOT}/ffx_denoiser_x64drel.dll")

add_symlink_or_copy_per_config(
    "${FFX_DENOISER_DIR}"
    "${FFX_DENOISER_FILE}"
    FALSE  # IS_DIRECTORY
    "FFX_denoiser_dx12"
)

set(HLSL_PARSER_DIR "${BASICRENDERER_SOURCE_ROOT}/hlsl.dll")
set(HLSL_PARSER_FILE "${BASICRENDERER_OUTPUT_ROOT}/hlsl.dll")

add_symlink_or_copy_per_config(
    "${HLSL_PARSER_DIR}"
    "${HLSL_PARSER_FILE}"
    FALSE  # IS_DIRECTORY
    "HLSL_Parser"
)

set(USD_DIR "${BASICRENDERER_USD_ROOT}/usd_$<IF:$<CONFIG:Debug>,dbg,rel>")
 
add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_usd.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_usd.dll"
    FALSE  # IS_DIRECTORY
    "USD_USD"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_sdf.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_sdf.dll"
    FALSE  # IS_DIRECTORY
    "USD_SDF"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_tf.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_tf.dll"
    FALSE  # IS_DIRECTORY
    "USD_TF"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_kind.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_kind.dll"
    FALSE  # IS_DIRECTORY
    "USD_KIND"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_pcp.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_pcp.dll"
    FALSE  # IS_DIRECTORY
    "USD_PCP"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_ar.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_ar.dll"
    FALSE  # IS_DIRECTORY
    "USD_AR"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_plug.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_plug.dll"
    FALSE  # IS_DIRECTORY
    "USD_PLUG"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_vt.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_vt.dll"
    FALSE  # IS_DIRECTORY
    "USD_VT"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_ts.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_ts.dll"
    FALSE  # IS_DIRECTORY
    "USD_TS"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_work.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_work.dll"
    FALSE  # IS_DIRECTORY
    "USD_WORK"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_gf.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_gf.dll"
    FALSE  # IS_DIRECTORY
    "USD_GF"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_trace.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_trace.dll"
    FALSE  # IS_DIRECTORY
    "USD_TRACE"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_arch.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_arch.dll"
    FALSE  # IS_DIRECTORY
    "USD_ARCH"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_js.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_js.dll"
    FALSE  # IS_DIRECTORY
    "USD_JS"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_usdShade.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_usdShade.dll"
    FALSE  # IS_DIRECTORY
    "USD_USDSHADE"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_usdGeom.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_usdGeom.dll"
    FALSE  # IS_DIRECTORY
    "USD_USDGEOM"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_usdSkel.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_usdSkel.dll"
    FALSE  # IS_DIRECTORY
    "USD_USDSKEL"
)

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd_sdr.dll"
    "${BASICRENDERER_OUTPUT_ROOT}/usd_sdr.dll"
    FALSE  # IS_DIRECTORY
    "USD_SDR"
)

set(_tbb_config_sync_stamp "${CMAKE_CURRENT_BINARY_DIR}/runtime_sync/$<CONFIG>/tbb_config.stamp")
add_custom_command(
    OUTPUT "${_tbb_config_sync_stamp}"
    COMMENT "Syncing config-specific TBB runtime"
    VERBATIM
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/runtime_sync/$<CONFIG>"
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE_DIR=${BASICRENDERER_USD_ROOT}/usd_$<IF:$<CONFIG:Debug>,dbg,rel>/bin"
        "-DDESTINATION_DIR=${BASICRENDERER_OUTPUT_ROOT}"
        "-DCONFIG=$<CONFIG>"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/SyncTbbRuntime.cmake"
    COMMAND ${CMAKE_COMMAND} -E touch "${_tbb_config_sync_stamp}"
    DEPENDS "${BASICRENDERER_USD_ROOT}/usd_$<IF:$<CONFIG:Debug>,dbg,rel>/bin/tbb.dll" "${CMAKE_CURRENT_LIST_DIR}/cmake/SyncTbbRuntime.cmake"
)
add_custom_target(tbb_config_sync DEPENDS "${_tbb_config_sync_stamp}")
add_dependencies(${PROJECT_NAME} tbb_config_sync)
add_dependencies(${BASICRENDERER_DEMO_TARGET} tbb_config_sync)
# tbbmalloc.dll beside each executable that compiles shaders with DXC in process, wherever it is built (the multi-config build
# puts them in a per-config folder, not the runtime root above): PSOManager's DxcScalableMalloc and DxcCompileBench load it by
# name, and without it DXC compiles on the process heap, whose lock serializes concurrent compiles (about 2.6x slower).
set(_br_tbbmalloc_dll "${BASICRENDERER_USD_ROOT}/usd_rel/bin/tbbmalloc.dll")
if(EXISTS "${_br_tbbmalloc_dll}")
    foreach(_br_dxc_target ${BASICRENDERER_DEMO_TARGET} DxcCompileBench PipelineRecipeTests)
        if(TARGET ${_br_dxc_target})
            add_custom_command(TARGET ${_br_dxc_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:${_br_dxc_target}>" -P "${BASICRENDERER_REPO_ROOT}/ORGModuleServices/cmake/StageFiles.cmake" "${_br_tbbmalloc_dll}"
                VERBATIM)
        endif()
    endforeach()
endif()

add_symlink_or_copy_per_config(
    "${USD_DIR}/lib/usd"
    "${BASICRENDERER_OUTPUT_ROOT}/usd"
    TRUE  # IS_DIRECTORY
    "USD_PLUGINS"
)

if (MSVC)
  target_compile_options(${PROJECT_NAME} PRIVATE /Zc:preprocessor)
  target_compile_options(${BASICRENDERER_DEMO_TARGET} PRIVATE /Zc:preprocessor)
  target_compile_options(ShaderPreprocessTests PRIVATE /Zc:preprocessor)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(${PROJECT_NAME} PRIVATE /WX)
    target_compile_options(${BASICRENDERER_DEMO_TARGET} PRIVATE /WX)
    target_compile_options(ShaderPreprocessTests PRIVATE /WX)
  endif()
  target_compile_options(${PROJECT_NAME} PRIVATE 
      /wd4828 
      /wd4514 
      /wd5038 
      /wd4100 
      /wd5219 
      /wd4625 
      /wd4626 
      /wd4820 
      /wd4365 
      /wd4464 
      /wd4062 
      /wd5026 
      /wd5027 
      /wd5246
      /wd4191
      /wd4061
      /wd4623
      /wd4710
      /wd4324
      /wd5267
      /wd5045
  )
  target_compile_options(${BASICRENDERER_DEMO_TARGET} PRIVATE 
      /wd4828 
      /wd4514 
      /wd5038 
      /wd4100 
      /wd5219 
      /wd4625 
      /wd4626 
      /wd4820 
      /wd4365 
      /wd4464 
      /wd4062 
      /wd5026 
      /wd5027 
      /wd5246
      /wd4191
      /wd4061
      /wd4623
      /wd4710
      /wd4324
      /wd5267
      /wd5045
  )
  #target_compile_options(${PROJECT_NAME} PRIVATE /Wall)
  target_compile_options(${PROJECT_NAME} PRIVATE /external:anglebrackets /external:W0) # Disable warnings in external headers
  target_compile_options(${BASICRENDERER_DEMO_TARGET} PRIVATE /external:anglebrackets /external:W0)
  # Clang (via clang-cl) warns about MSVC-specific flags it ignores; suppress those warnings-as-errors
  target_compile_options(${PROJECT_NAME} PRIVATE $<$<CXX_COMPILER_ID:Clang>:
      -Wno-unused-command-line-argument
      -Wno-unused-function
      -Wno-error=switch
      -Wno-error=reorder-ctor
      -Wno-error=unused-variable
      -Wno-error=unused-but-set-variable
      -Wno-error=unused-private-field
      -Wno-error=misleading-indentation
      -Wno-error=nonportable-include-path
      -Wno-error=inconsistent-missing-override
      -Wno-error=format
      -Wno-error=implicit-float-conversion
      -Wno-error=missing-braces
      -Wno-error=braced-scalar-init
      -Wno-error=pessimizing-move
      -Wno-error=self-assign-field
      -Wno-error=unused-lambda-capture
  >)
  target_compile_options(${BASICRENDERER_DEMO_TARGET} PRIVATE $<$<CXX_COMPILER_ID:Clang>:
      -Wno-unused-command-line-argument
      -Wno-unused-function
      -Wno-error=switch
      -Wno-error=reorder-ctor
      -Wno-error=unused-variable
      -Wno-error=unused-but-set-variable
      -Wno-error=unused-private-field
      -Wno-error=misleading-indentation
      -Wno-error=nonportable-include-path
      -Wno-error=inconsistent-missing-override
      -Wno-error=format
      -Wno-error=implicit-float-conversion
      -Wno-error=missing-braces
      -Wno-error=braced-scalar-init
      -Wno-error=pessimizing-move
      -Wno-error=self-assign-field
      -Wno-error=unused-lambda-capture
  >)
  target_compile_options(ShaderPreprocessTests PRIVATE
      /wd4828
      /wd4514
      /wd5038
      /wd4100
      /wd5219
      /wd4625
      /wd4626
      /wd4820
      /wd4365
      /wd4464
      /wd4062
      /wd5026
      /wd5027
      /wd5246
      /wd4191
      /wd4061
      /wd4623
      /wd4710
      /wd4324
      /wd5267
      /wd5045
  )
  target_compile_options(ShaderPreprocessTests PRIVATE /external:anglebrackets /external:W0)
  target_compile_options(ShaderPreprocessTests PRIVATE $<$<CXX_COMPILER_ID:Clang>:
      -Wno-unused-command-line-argument
      -Wno-unused-function
      -Wno-error=switch
      -Wno-error=reorder-ctor
      -Wno-error=unused-variable
      -Wno-error=unused-but-set-variable
      -Wno-error=unused-private-field
      -Wno-error=misleading-indentation
      -Wno-error=nonportable-include-path
      -Wno-error=inconsistent-missing-override
      -Wno-error=format
      -Wno-error=implicit-float-conversion
      -Wno-error=missing-braces
      -Wno-error=braced-scalar-init
      -Wno-error=pessimizing-move
      -Wno-error=self-assign-field
      -Wno-error=unused-lambda-capture
  >)
endif()

target_include_directories(${PROJECT_NAME} BEFORE PUBLIC ${DIRECTX_HEADERS_INCLUDE_DIR} generated/)
target_include_directories(${PROJECT_NAME} PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
if(BASICRENDERER_DETECTED_VULKAN_INCLUDE_DIR)
    target_include_directories(${PROJECT_NAME} BEFORE PRIVATE "${BASICRENDERER_DETECTED_VULKAN_INCLUDE_DIR}")
endif()
target_include_directories(${PROJECT_NAME} BEFORE PUBLIC "${BASICRENDERER_USD_ROOT}/usd_$<IF:$<CONFIG:Debug>,dbg,rel>/include/")
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE "${BASICRENDERER_REPO_ROOT}/ThirdParty")
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE "${BASICRENDERER_REPO_ROOT}/volk")
target_include_directories(${BASICRENDERER_DEMO_TARGET} BEFORE PRIVATE "${BASICRENDERER_REPO_ROOT}/ThirdParty")
target_include_directories(${BASICRENDERER_DEMO_TARGET} BEFORE PRIVATE "${BASICRENDERER_REPO_ROOT}/volk")
target_include_directories(ShaderPreprocessTests BEFORE PRIVATE "${BASICRENDERER_SOURCE_ROOT}" "${BASICRENDERER_SOURCE_ROOT}/src" include/)
# Heck off Microsoft
add_compile_definitions(NOMINMAX)
target_compile_definitions(ShaderPreprocessTests PRIVATE NOMINMAX)

# Disable warnings for signed/unsigned mismatch
if(MSVC)
    add_compile_options("/wd4267")
endif()

# Link-only: /DEBUG on Debug/RelWithDebInfo. clang++ links with debug info from -g already.
set(BASICRENDERER_MSVC_PDB_LINK_OPTIONS)
if(MSVC)
    list(APPEND BASICRENDERER_MSVC_PDB_LINK_OPTIONS $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:/DEBUG>)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND NOT CMAKE_CROSSCOMPILING)
    # Use larger PDB pages for native MSVC to avoid "limit exceeded for program
    # database" when debug symbols grow large.
    list(APPEND BASICRENDERER_MSVC_PDB_LINK_OPTIONS
        $<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:/PDBPAGESIZE:16384>
    )
endif()

target_link_options(${PROJECT_NAME} PRIVATE
    ${BASICRENDERER_MSVC_PDB_LINK_OPTIONS}
)
target_link_options(${BASICRENDERER_DEMO_TARGET} PRIVATE
    ${BASICRENDERER_MSVC_PDB_LINK_OPTIONS}
)
target_link_options(ShaderPreprocessTests PRIVATE
    ${BASICRENDERER_MSVC_PDB_LINK_OPTIONS}
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
  # first, define integer codes for each build flavor
  BUILD_TYPE_DEBUG=0
  BUILD_TYPE_RELEASE=1
  BUILD_TYPE_RELEASE_DEBUG=2

  # then set BUILD_TYPE to one of those codes based on CMAKE_BUILD_TYPE:
  $<$<CONFIG:Debug>:BUILD_TYPE=BUILD_TYPE_DEBUG>
  $<$<CONFIG:Release>:BUILD_TYPE=BUILD_TYPE_RELEASE>
  $<$<CONFIG:RelWithDebInfo>:BUILD_TYPE=BUILD_TYPE_RELEASE_DEBUG>
    BASICRENDERER_HAS_DIRECTSTORAGE=$<IF:$<BOOL:${BASICRENDERER_HAS_DIRECTSTORAGE}>,1,0>
    BASICRENDERER_ENABLE_NVPERF=$<IF:$<AND:$<BOOL:${BASICRENDERER_ENABLE_NVPERF}>,$<TARGET_EXISTS:NVPerf::Host>>,1,0>
)
target_compile_definitions(${BASICRENDERER_DEMO_TARGET} PRIVATE
  BUILD_TYPE_DEBUG=0
  BUILD_TYPE_RELEASE=1
  BUILD_TYPE_RELEASE_DEBUG=2
  $<$<CONFIG:Debug>:BUILD_TYPE=BUILD_TYPE_DEBUG>
  $<$<CONFIG:Release>:BUILD_TYPE=BUILD_TYPE_RELEASE>
  $<$<CONFIG:RelWithDebInfo>:BUILD_TYPE=BUILD_TYPE_RELEASE_DEBUG>
)
target_compile_definitions(ShaderPreprocessTests PRIVATE
  BUILD_TYPE_DEBUG=0
  BUILD_TYPE_RELEASE=1
  BUILD_TYPE_RELEASE_DEBUG=2
  $<$<CONFIG:Debug>:BUILD_TYPE=BUILD_TYPE_DEBUG>
  $<$<CONFIG:Release>:BUILD_TYPE=BUILD_TYPE_RELEASE>
  $<$<CONFIG:RelWithDebInfo>:BUILD_TYPE=BUILD_TYPE_RELEASE_DEBUG>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  if(TARGET Microsoft::DirectXTex)
    get_target_property(_basicrenderer_directxtex_debug_lib Microsoft::DirectXTex IMPORTED_LOCATION_DEBUG)
    get_target_property(_basicrenderer_directxtex_release_lib Microsoft::DirectXTex IMPORTED_LOCATION_RELEASE)
    if(_basicrenderer_directxtex_release_lib
        AND _basicrenderer_directxtex_debug_lib
        AND NOT "${_basicrenderer_directxtex_debug_lib}" STREQUAL "${_basicrenderer_directxtex_release_lib}")
      set_property(TARGET Microsoft::DirectXTex PROPERTY MAP_IMPORTED_CONFIG_DEBUG Release)
      set_property(TARGET Microsoft::DirectXTex PROPERTY MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release)
      set_property(TARGET Microsoft::DirectXTex PROPERTY IMPORTED_LOCATION_DEBUG "${_basicrenderer_directxtex_release_lib}")
    endif()
  endif()
endif()

target_link_libraries(${PROJECT_NAME} 
PRIVATE 
    dxgi.lib 
    bcrypt.lib
    lz4::lz4
    KTX::ktx
    zstd::libzstd
    xatlas
    geometry-central
    ${BASICRENDERER_SPDLOG_TARGET} 
    Microsoft::DirectXTex 
    imgui::imgui 
    Microsoft.GSL::GSL
    meshoptimizer
    Eigen3::Eigen
    embree
    flecs::flecs 
    flecs::flecs_static 
    ORGModuleServices::ShaderSlots
    Streamline::headers
    Pix::headers
    usd
    sdf
    tf
    vt
    arch
    plug
    ar
    usdShade
    usdSkel
    implot::implot
    CLodBuildCore
    CLodBrSupport
    OpenRenderGraph::OpenRenderGraph
    BasicScene::BasicScene
    BasicRHI::BasicRHI
    ORGModuleServices::ORGModuleServices
    Boost::container_hash
    Boost::interprocess
    TBB::tbb
    Tracy::TracyClient
    unofficial::sqlite3::sqlite3
    slang::slang
    "${BASICRENDERER_SOURCE_ROOT}/WinPixEventRuntime.lib" 
    "${BASICRENDERER_SOURCE_ROOT}/sl.interposer.lib" 
    "${BASICRENDERER_SOURCE_ROOT}/ffx_sssr_x64drel.lib"
)

target_link_libraries(${PROJECT_NAME}
PUBLIC
    ${BASICRENDERER_SPDLOG_TARGET}
    Microsoft::DirectX-Headers
    meshoptimizer
    flecs::flecs
    OpenRenderGraph::OpenRenderGraph
    BasicScene::BasicScene
    BasicRHI::BasicRHI
    BasicTelemetry::Core
    nlohmann_json::nlohmann_json
)

if(TARGET BasicRenderer_DirectStorage)
    target_link_libraries(${PROJECT_NAME} PRIVATE BasicRenderer_DirectStorage)
endif()

if(BASICRENDERER_ENABLE_NVPERF)
    if(TARGET NVPerf::Host)
        target_link_libraries(${PROJECT_NAME} PRIVATE NVPerf::Host)
        target_link_libraries(${BASICRENDERER_DEMO_TARGET} PRIVATE NVPerf::Host)
        message(STATUS "BasicRenderer: NVIDIA Nsight Perf SDK integration enabled")
    else()
        message(WARNING "BasicRenderer: BASICRENDERER_ENABLE_NVPERF was requested, but NVPerf::Host is unavailable")
    endif()
endif()

target_link_libraries(${BASICRENDERER_DEMO_TARGET}
PRIVATE
    ${PROJECT_NAME}
    BasicRenderer::HairPlugin
    BasicRenderer::ProceduralWindPlugin
    ORGTransparency::Samples  # BR_DEMO_OIT_SAMPLE
    ORGExampleMaterialKinds::ExampleMaterialKinds  # registered at startup (RegisterExampleKinds)
    BasicRenderer::ExampleProvidersPlugin  # the example material providers (OP8.3), registered at startup or by example.providers
    BasicRenderer::ExampleContributorPlugin  # the example surface contributor (OP8.4), BR_DEMO_EXAMPLE_CONTRIBUTOR=1
    BasicRenderer::DemoSplatsPlugin  # the record list provider demo.splats (OP9.2), BR_DEMO_SPLATS=1
    ${BASICRENDERER_SPDLOG_TARGET}
    imgui::imgui
    Pix::headers
    "${BASICRENDERER_SOURCE_ROOT}/WinPixEventRuntime.lib"
)

if(BASICRENDERER_DIRECTSTORAGE_DLL)
    set(DIRECTSTORAGE_DEST_FILE "${BASICRENDERER_OUTPUT_ROOT}/dstorage.dll")
    add_symlink_or_copy_per_config(
        "${BASICRENDERER_DIRECTSTORAGE_DLL}"
        "${DIRECTSTORAGE_DEST_FILE}"
        FALSE
        "directstorage_dll"
    )
endif()

if(BASICRENDERER_DIRECTSTORAGE_CORE_DLL)
    set(DIRECTSTORAGE_CORE_DEST_FILE "${BASICRENDERER_OUTPUT_ROOT}/dstoragecore.dll")
    add_symlink_or_copy_per_config(
        "${BASICRENDERER_DIRECTSTORAGE_CORE_DLL}"
        "${DIRECTSTORAGE_CORE_DEST_FILE}"
        FALSE
        "directstoragecore_dll"
    )
endif()

if(BASICRENDERER_ENABLE_NVPERF AND NVPERF_GRFX_HOST_DLL)
    add_custom_command(TARGET ${BASICRENDERER_DEMO_TARGET} POST_BUILD
        COMMENT "Copying NVIDIA Nsight Perf SDK host DLL"
        COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>" -P "${BASICRENDERER_REPO_ROOT}/ORGModuleServices/cmake/StageFiles.cmake"
            "${NVPERF_GRFX_HOST_DLL}"
        VERBATIM
    )
endif()

if(BASICRHI_ENABLE_RESHAPE AND (TARGET GRS.Backends.DX12.Layer OR TARGET GRS.Backends.Vulkan.Layer))
    target_link_directories(${PROJECT_NAME} PRIVATE
        "${CMAKE_BINARY_DIR}/External/lib"
    )
    target_link_directories(${BASICRENDERER_DEMO_TARGET} PRIVATE
        "${CMAKE_BINARY_DIR}/External/lib"
    )

    set(_basicrenderer_stage_reshape_debug_backend OFF)
    set(_basicrenderer_stage_reshape_waterfall_backend OFF)
    set(_basicrenderer_stage_reshape_device_commands_backend OFF)
    set(_basicrenderer_stage_reshape_loop_backend OFF)
    set(_basicrenderer_stage_reshape_export_stability_backend OFF)

    set(_basicrenderer_reshape_plugins)
    set(_basicrenderer_reshape_plugin_copy_commands)

    function(br_add_reshape_plugin plugin_target plugin_manifest)
        if(TARGET ${plugin_target})
            get_filename_component(plugin_manifest_name "${plugin_manifest}" NAME)
            list(APPEND _basicrenderer_reshape_plugins ${plugin_target})
            list(APPEND _basicrenderer_reshape_plugin_copy_commands
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:${plugin_target}>"
                    "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/$<TARGET_FILE_NAME:${plugin_target}>"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${plugin_manifest}"
                    "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/${plugin_manifest_name}"
            )
            set(_basicrenderer_reshape_plugins "${_basicrenderer_reshape_plugins}" PARENT_SCOPE)
            set(_basicrenderer_reshape_plugin_copy_commands "${_basicrenderer_reshape_plugin_copy_commands}" PARENT_SCOPE)
        endif()
    endfunction()

    br_add_reshape_plugin(GRS.Features.Descriptor.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/Descriptor/Descriptor.xml")
    br_add_reshape_plugin(GRS.Features.ResourceBounds.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/ResourceBounds/ResourceBounds.xml")
    br_add_reshape_plugin(GRS.Features.Initialization.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/Initialization/Initialization.xml")
    br_add_reshape_plugin(GRS.Features.Concurrency.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/Concurrency/Concurrency.xml")
    if(_basicrenderer_stage_reshape_loop_backend)
        br_add_reshape_plugin(GRS.Features.Loop.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/Loop/Loop.xml")
    endif()
    if(_basicrenderer_stage_reshape_debug_backend)
        br_add_reshape_plugin(GRS.Features.Debug.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/Debug/Debug.xml")
    endif()
    if(_basicrenderer_stage_reshape_waterfall_backend)
        br_add_reshape_plugin(GRS.Features.Waterfall.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/Waterfall/Waterfall.xml")
    endif()
    if(_basicrenderer_stage_reshape_device_commands_backend)
        br_add_reshape_plugin(GRS.Features.DeviceCommands.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/DeviceCommands/DeviceCommands.xml")
    endif()
    if(_basicrenderer_stage_reshape_export_stability_backend)
        br_add_reshape_plugin(GRS.Features.ExportStability.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/ExportStability/ExportStability.xml")
    endif()
    br_add_reshape_plugin(GRS.Features.ExportIndices.Backend "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Features/ExportIndices/ExportIndices.xml")

    set(_basicrenderer_reshape_backend_targets ${_basicrenderer_reshape_plugins})
    set(_basicrenderer_reshape_backend_copy_commands)
    if(TARGET GRS.Backends.DX12.Layer)
        list(APPEND _basicrenderer_reshape_backend_targets GRS.Backends.DX12.Layer)
        list(APPEND _basicrenderer_reshape_backend_copy_commands
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:GRS.Backends.DX12.Layer>"
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/$<TARGET_FILE_NAME:GRS.Backends.DX12.Layer>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE_DIR:GRS.Backends.DX12.Layer>/Dependencies/DXC/GRS.dxil.dll"
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Dependencies/DXC/GRS.dxil.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE_DIR:GRS.Backends.DX12.Layer>/Dependencies/DXC/GRS.dxcompiler.dll"
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Dependencies/DXC/GRS.dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE_DIR:GRS.Backends.DX12.Layer>/Dependencies/DXC/GRS.dxilconv.dll"
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Dependencies/DXC/GRS.dxilconv.dll"
        )
    endif()
    if(TARGET GRS.Backends.Vulkan.Layer)
        list(APPEND _basicrenderer_reshape_backend_targets GRS.Backends.Vulkan.Layer)
        list(APPEND _basicrenderer_reshape_backend_copy_commands
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:GRS.Backends.Vulkan.Layer>"
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/$<TARGET_FILE_NAME:GRS.Backends.Vulkan.Layer>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${BASICRENDERER_REPO_ROOT}/GPU-Reshape/Source/Backends/Vulkan/Layer/Resources/VK_LAYER_GPUOPEN_GRS.json"
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/VK_LAYER_GPUOPEN_GRS.json"
        )
    endif()

    add_dependencies(${BASICRENDERER_DEMO_TARGET}
        ${_basicrenderer_reshape_backend_targets}
    )

    add_custom_command(TARGET ${BASICRENDERER_DEMO_TARGET} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins"
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Dependencies/DXC"
        ${_basicrenderer_reshape_backend_copy_commands}
        ${_basicrenderer_reshape_plugin_copy_commands}
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/GRS.Features.Debug.Backend.dll"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/Debug.xml"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/GRS.Features.Waterfall.Backend.dll"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/Waterfall.xml"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/GRS.Features.DeviceCommands.Backend.dll"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/DeviceCommands.xml"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/GRS.Features.Loop.Backend.dll"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/Loop.xml"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/GRS.Features.ExportStability.Backend.dll"
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:${BASICRENDERER_DEMO_TARGET}>/Plugins/ExportStability.xml"
    )
endif()

target_link_libraries(ShaderPreprocessTests
PRIVATE
    ORGModuleServices::ShaderSlots
    BasicRHI::BasicRHI
)

target_link_libraries(SkeletonArtifactCacheTests PRIVATE ${PROJECT_NAME})
target_include_directories(SkeletonArtifactCacheTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_link_libraries(PipelineRecipeTests PRIVATE ${PROJECT_NAME})
# Its material pass headers name the terrain module's sampling declarations (Integrations/Terrain/BrTerrain.h).
target_link_libraries(PipelineRecipeTests PRIVATE ORGTerrain::Terrain)
# The materials module's classification and evaluation passes (ORGMaterials/MaterialEvaluation.h).
target_link_libraries(PipelineRecipeTests PRIVATE ORGMaterials::Org)
target_link_libraries(RendererShaderStoreTests PRIVATE ${PROJECT_NAME})
target_include_directories(RendererShaderStoreTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_compile_features(RendererShaderStoreTests PRIVATE cxx_std_23)
target_include_directories(PipelineRecipeTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src" "${BASICRENDERER_CLOD_RUNTIME_PRIVATE_DIR}")
target_link_libraries(MaterialBinTests PRIVATE ${PROJECT_NAME})
target_include_directories(MaterialBinTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_link_libraries(MaterialOwnershipGuardTests PRIVATE ${PROJECT_NAME})
target_link_libraries(MaterialDescriptionGraphTests PRIVATE ${PROJECT_NAME} ORGMaterials::Core ORGExampleMaterialKinds::ExampleMaterialKinds ORGTerrain::Terrain)
target_include_directories(MaterialDescriptionGraphTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_include_directories(MaterialDescriptionGraphTests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(MaterialDescriptionGraphTests PRIVATE cxx_std_23)
target_compile_definitions(MaterialDescriptionGraphTests PRIVATE
    "TERRAIN_PROVIDER_LIBRARY=\"$<TARGET_PROPERTY:ORGTerrain,SOURCE_DIR>/shaders/terrain_providers.mtlx\""
    # The terrain material's document and its libraries, from the source trees (BrTerrain.h SetBrTerrainMaterialSources).
    "TERRAIN_SHADERS_DIR=\"$<TARGET_PROPERTY:ORGTerrain,SOURCE_DIR>/shaders\""
    "TERRAIN_ORGMLIB_DIR=\"${BASICRENDERER_REPO_ROOT}/Plugins/Materials/libraries/orgmlib\"")
if(BASICRENDERER_WITH_MATERIALX AND TARGET MaterialXCore)
    get_target_property(_terrain_test_mtlx_libraries MaterialXCore MATERIALX_LIBRARIES_DIR)
    target_compile_definitions(MaterialDescriptionGraphTests PRIVATE "TERRAIN_MTLX_LIBRARIES=\"${_terrain_test_mtlx_libraries}\""
        # The terrain examples (OP9.4, TerrainExamples.cs): both load over the terrain module's libraries and compile.
        "TERRAIN_EXAMPLES_DOCUMENT=\"${BASICRENDERER_REPO_ROOT}/Scripting/Scenarios/Materials/terrain_examples.mtlx\"")
    target_link_libraries(MaterialDescriptionGraphTests PRIVATE ORGMaterialsMtlx)
endif()
target_include_directories(MaterialOwnershipGuardTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
target_compile_features(MaterialOwnershipGuardTests PRIVATE cxx_std_23)
target_link_libraries(VirtualShadowBudgetTests PRIVATE ${PROJECT_NAME})
target_include_directories(VirtualShadowBudgetTests PRIVATE "${BASICRENDERER_SOURCE_ROOT}/src")
if(MSVC)
    target_compile_options(SkeletonArtifactCacheTests PRIVATE /std:c++latest)
    target_compile_options(PipelineRecipeTests PRIVATE /std:c++latest)
    target_compile_options(MaterialBinTests PRIVATE /std:c++latest)
    target_compile_options(VirtualShadowBudgetTests PRIVATE /std:c++latest)
else()
    set_target_properties(SkeletonArtifactCacheTests PipelineRecipeTests MaterialBinTests VirtualShadowBudgetTests
        PROPERTIES CXX_STANDARD 26)
endif()

enable_testing()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME RendererBoundaryAudit
    COMMAND "${Python3_EXECUTABLE}" "${BASICRENDERER_REPO_ROOT}/scripts/Audit-RendererBoundaries.py")
add_test(NAME RendererBoundaryAuditTests
    COMMAND "${Python3_EXECUTABLE}" "${BASICRENDERER_REPO_ROOT}/scripts/TestRendererBoundaries.py")
add_test(NAME RendererBuildInputAudit
    COMMAND "${Python3_EXECUTABLE}" "${BASICRENDERER_REPO_ROOT}/scripts/Audit-RendererBuildInputs.py")
# Report-only ratchet on how often the CLod runtime includes BasicRenderer (cmake/CLodRuntimeBoundaryAudit.cmake): fails only
# when the count rises above the ceiling set in the script.
add_test(NAME CLodRuntimeBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DCLOD_BR_ROOT=${BASICRENDERER_SOURCE_ROOT}"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/CLodRuntimeBoundaryAudit.cmake")
# BasicRenderer reaches CLod only through its public headers (cmake/CLodConsumerBoundaryAudit.cmake): fails on any include of CLod's
# implementation outside src/Integrations/CLod/, whose own count is a ratchet.
add_test(NAME CLodConsumerBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DCLOD_BR_ROOT=${BASICRENDERER_SOURCE_ROOT}"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/CLodConsumerBoundaryAudit.cmake")
# The same ratchet on CLod's shaders (cmake/CLodShaderBoundaryAudit.cmake): BasicRenderer shader includes and Builtin:: slot reads.
add_test(NAME CLodShaderBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DCLOD_BR_ROOT=${BASICRENDERER_SOURCE_ROOT}"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/CLodShaderBoundaryAudit.cmake")
# BasicRenderer's shaders and the other modules' read CLod's parts only through its accessors (CLod's own: CLodPartAccessAudit).
set(CLOD_PART_ACCESS_SHADER_ROOTS "${BASICRENDERER_SOURCE_ROOT}/shaders")
foreach(_module CORTAO DepthPyramid ExampleContributor ExampleMaterialKinds ExampleMaterialProviders Hair Materials ProceduralWind
        StochasticLighting Terrain Transparency VirtualShadows)
    list(APPEND CLOD_PART_ACCESS_SHADER_ROOTS "${BASICRENDERER_REPO_ROOT}/Plugins/${_module}")
endforeach()
add_test(NAME CLodHostPartAccessAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DCLOD_SHADER_ROOTS=${CLOD_PART_ACCESS_SHADER_ROOTS}"
        -P "${BASICRENDERER_REPO_ROOT}/Plugins/ClusterLOD/cmake/CLodPartAccessAudit.cmake")
# The materials module's boundary, strict (cmake/MaterialsModuleBoundaryAudit.cmake, docs/material/Materials_Module_Plan.md):
# no BR include line reaches the module's private parts (src/, SlabCore/src/, its entry shaders), and no module file includes BR.
add_test(NAME MaterialsModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DMATERIALS_BR_ROOT=${BASICRENDERER_SOURCE_ROOT}"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/MaterialsModuleBoundaryAudit.cmake")
# The transparency module's own boundary (its shaders and C++) is Plugins/Transparency's OitModuleBoundaryAudit.
add_test(NAME ShaderPreprocessTests COMMAND ShaderPreprocessTests)
add_test(NAME SkeletonArtifactCacheTests COMMAND SkeletonArtifactCacheTests)
add_test(NAME PipelineRecipeTests COMMAND PipelineRecipeTests)
add_test(NAME RendererShaderStoreTests COMMAND RendererShaderStoreTests)
add_test(NAME MaterialBinTests COMMAND MaterialBinTests)
add_test(NAME MaterialDescriptionGraphTests COMMAND MaterialDescriptionGraphTests)
# The terrain module's provider library's tests (TerrainProviderLibraryValidate, MaterialsProviderLibrariesCheck) are registered
# in the root CMakeLists.txt, after the materials module defines their tools.
add_test(NAME MaterialOwnershipGuardTests COMMAND MaterialOwnershipGuardTests)
add_test(NAME VirtualShadowBudgetTests COMMAND VirtualShadowBudgetTests)
add_test(NAME BoundedSpscQueueTests COMMAND BoundedSpscQueueTests)
add_test(NAME TextureStreamingPolicyTests COMMAND TextureStreamingPolicyTests)
add_test(NAME TaskSchedulerManagerTests COMMAND TaskSchedulerManagerTests)
add_test(NAME MemoryBoundedTasksTests COMMAND MemoryBoundedTasksTests)
add_test(NAME CachePackTests COMMAND CachePackTests)
add_test(NAME Ktx2TextureTests COMMAND Ktx2TextureTests)
add_test(NAME CLodCacheFormatTests COMMAND CLodCacheFormatTests)
# One ctest test per case, each its own process, so they run side by side. MergeHierarchyTests.List fails when this list and the executable's disagree.
set(MERGE_HIERARCHY_TEST_NAMES
    TestFailureInLoops
    TestMergedMeshCache
    TestEmbedding
    TestEntryLevels
    TestAssembly
    TestAssemblyEntry
    TestJoinedMesh
    TestAssemblyPalette
    TestMergedBones
    TestMergedBonesOfTwoSkeletons
    TestMergedUvSets
    TestLinkPages
    TestVoxelLevels
    TestVoxelMergeCost
    TestVoxelsWait
    TestClusterBones
    TestPlacesOnce
    TestThinnedFoliage
    TestThinSolids
    TestHierarchy)
list(JOIN MERGE_HIERARCHY_TEST_NAMES "," _merge_hierarchy_list)
add_test(NAME MergeHierarchyTests.List COMMAND MergeHierarchyTests --list "${_merge_hierarchy_list}")
set(_merge_hierarchy_tests MergeHierarchyTests.List)
foreach(_test IN LISTS MERGE_HIERARCHY_TEST_NAMES)
    add_test(NAME MergeHierarchyTests.${_test} COMMAND MergeHierarchyTests --test ${_test})
    list(APPEND _merge_hierarchy_tests MergeHierarchyTests.${_test})
endforeach()
# These take all cores for some 10 to 30 s: beside each other each would only take longer.
foreach(_test TestEntryLevels TestMergedBones TestLinkPages TestVoxelLevels TestVoxelsWait TestClusterBones TestPlacesOnce)
    set_tests_properties(MergeHierarchyTests.${_test} PROPERTIES PROCESSORS 4)
endforeach()
add_test(NAME AsyncStateGraphTests COMMAND AsyncStateGraphTests)
add_test(NAME RenderingModuleHostTests COMMAND RenderingModuleHostTests)
add_test(NAME ModulePublicationTests COMMAND ModulePublicationTests)
if(WIN32)
    add_test(NAME GraphJobTests COMMAND GraphJobTests)
    add_test(NAME SlabGpuTests COMMAND SlabGpuTests)
    add_test(NAME SlabComposeGpuTests COMMAND SlabComposeGpuTests)
    add_test(NAME SlabSurfaceGpuTests COMMAND SlabSurfaceGpuTests)
    add_test(NAME SlabKindGenericGpuTests COMMAND SlabKindGenericGpuTests)
    add_test(NAME RenderingModuleGpuTests.depth-pyramid COMMAND RenderingModuleGpuTests depth-pyramid)
    add_test(NAME RenderingModuleGpuTests.terrain-reset COMMAND RenderingModuleGpuTests terrain-reset)
    add_test(NAME RenderingModuleGpuTests.terrain-dielectric COMMAND RenderingModuleGpuTests terrain-dielectric)
    add_test(NAME DxcSiblingMethodTests COMMAND DxcSiblingMethodTests)
    add_test(NAME MaterialsNodeImportGpuTests COMMAND MaterialsNodeImportGpuTests)
endif()
add_test(NAME CLodCoordinatorTests COMMAND CLodCoordinatorTests)
add_test(NAME StatisticalSamplerTests COMMAND StatisticalSamplerTests)

if(WIN32)
    # SARP tests use the deployed runtime, including optional SDK DLLs and
    # relative runtime assets. Standalone BasicRenderer uses its output root.
    set(_basicrenderer_runtime_tests
        ShaderPreprocessTests
        SkeletonArtifactCacheTests
        PipelineRecipeTests
        RendererShaderStoreTests
        MaterialBinTests
        MaterialDescriptionGraphTests
        SlabGpuTests
        SlabComposeGpuTests
        SlabSurfaceGpuTests
        SlabKindGenericGpuTests
        RenderingModuleGpuTests.depth-pyramid
        RenderingModuleGpuTests.terrain-reset
        RenderingModuleGpuTests.terrain-dielectric
        DxcSiblingMethodTests
        MaterialsNodeImportGpuTests
        VirtualShadowBudgetTests
        BoundedSpscQueueTests
        TaskSchedulerManagerTests
        MemoryBoundedTasksTests
        CachePackTests
        Ktx2TextureTests
        CLodCacheFormatTests
        ${_merge_hierarchy_tests}
        AsyncStateGraphTests
        RenderingModuleHostTests
        ModulePublicationTests
        GraphJobTests
        CLodCoordinatorTests
        StatisticalSamplerTests)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_basicrenderer_runtime_tests} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(${_basicrenderer_runtime_tests} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    endif()
    # Metadata-only publication preparation tests need no deployed assets.
    foreach(_pipeline_runtime_dll WinPixEventRuntime.dll dxcompiler.dll dxil.dll hlsl.dll)
        if(EXISTS "${BASICRENDERER_SOURCE_ROOT}/${_pipeline_runtime_dll}")
            add_custom_command(TARGET PipelineRecipeTests POST_BUILD
                COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:PipelineRecipeTests>" -P "${BASICRENDERER_REPO_ROOT}/ORGModuleServices/cmake/StageFiles.cmake"
                    "${BASICRENDERER_SOURCE_ROOT}/${_pipeline_runtime_dll}"
                VERBATIM)
        endif()
    endforeach()
    set_tests_properties(PipelineRecipeTests PROPERTIES
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:PipelineRecipeTests>"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_ENABLE_NVPERF AND NVPERF_GRFX_HOST_DLL)
        add_custom_command(TARGET PipelineRecipeTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:PipelineRecipeTests>" -P "${BASICRENDERER_REPO_ROOT}/ORGModuleServices/cmake/StageFiles.cmake"
                "${NVPERF_GRFX_HOST_DLL}"
            VERBATIM)
    endif()
endif()
