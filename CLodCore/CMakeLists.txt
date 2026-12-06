# BasicRenderer's side of CLod's GPU-free code. CLod's own libraries (CLodCacheFormat, CLodBuildCore) and CLodEval live in the
# module, Plugins/ClusterLOD (the ORG-ClusterLOD repository); this directory holds what BasicRenderer adds to them:
#
#   CLodBrSupport    the CLod host services (MeshIngestBuilder.cpp: task runner over TaskSchedulerManager, skeleton artifact
#                    check), BasicRenderer's cache source identity (NormalizeCacheSourcePath), and sources the renderer and
#                    its CLod tests share (TaskSchedulerManager, its telemetry, the skeleton artifact check, the Reyes
#                    tessellation tables). CLodBuildCore does not link it: BasicRenderer and the CLod tests link both.
#   CLodEvalTests    CLodEval's tests, which build caches through BasicRenderer's task scheduler and vertex layouts.
#
# All are compiled once here and linked by the renderer rather than being compiled again in each executable.

cmake_minimum_required(VERSION 3.16)

get_filename_component(BR_ROOT "${CMAKE_CURRENT_LIST_DIR}/../BasicRenderer" ABSOLUTE)
set(BR_SRC "${BR_ROOT}/src")

find_package(Boost REQUIRED CONFIG COMPONENTS container_hash)
find_package(DirectX-Headers CONFIG REQUIRED)
find_package(Ktx CONFIG REQUIRED)
find_package(Tracy REQUIRED CONFIG)
find_package(flecs CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
find_package(nlohmann_json REQUIRED CONFIG)
find_package(spdlog REQUIRED CONFIG)
if(NOT TARGET TBB::tbb)
    find_package(TBB CONFIG REQUIRED)
endif()

add_library(CLodBrSupport STATIC
    "${BR_SRC}/Assets/Cache/CachePathUtilities.cpp"
    "${BR_SRC}/Assets/Geometry/MeshIngestBuilder.cpp"
    "${BR_SRC}/Assets/Cache/Skeleton/SkeletonArtifactValidation.cpp"
    "${BR_SRC}/Diagnostics/Telemetry/FrameTaskGraphTelemetry.cpp"
    "${BR_SRC}/Runtime/Scheduling/TaskSchedulerManager.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../Plugins/ClusterLOD/src/Runtime/VirtualGeometry/Reyes/Tessellation/ReyesTessellationGeneratedReferenceSource.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../Plugins/ClusterLOD/src/Runtime/VirtualGeometry/Reyes/Tessellation/ReyesTessellationTable.cpp"
)
set_target_properties(CLodBrSupport PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(CLodBrSupport PRIVATE NOMINMAX _UNICODE UNICODE)
if(MSVC)
    target_compile_options(CLodBrSupport PRIVATE
        /Zc:preprocessor /EHsc /bigobj
        /wd4828 /wd4514 /wd5038 /wd4100 /wd5219
        /wd4625 /wd4626 /wd4820 /wd4365 /wd4464
        /wd4062 /wd5026 /wd5027 /wd5246 /wd4191
        /wd4061 /wd4623 /wd4710 /wd4324 /wd5267
        /wd5045
        /external:anglebrackets /external:W0
    )
endif()
target_include_directories(CLodBrSupport PRIVATE
    "${BR_ROOT}/include"
    "${BR_SRC}"
    "${BR_ROOT}"
    "${BR_ROOT}/shaders"
    "${BR_ROOT}/generated"
    # CLodCommon.h takes the VSM's limits and state from the VSM library's plain types (VSM/VsmTypes.h).
    "${CMAKE_CURRENT_LIST_DIR}/../Plugins/VirtualShadows/include"
    # The Reyes tables live with the CLod runtime's sources.
    "${CMAKE_CURRENT_LIST_DIR}/../Plugins/ClusterLOD/src/Runtime"
)
# Headers reached through the Reyes tables' includes. Include paths only: nothing here links the RHI or graph.
foreach(_clod_core_headers BasicRHI::BasicRHI OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
    target_include_directories(CLodBrSupport PRIVATE $<TARGET_PROPERTY:${_clod_core_headers},INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(CLodBrSupport PRIVATE $<TARGET_PROPERTY:${_clod_core_headers},INTERFACE_COMPILE_DEFINITIONS>)
endforeach()
target_link_libraries(CLodBrSupport
    PUBLIC
        CLodCacheFormat  # CLod's headers and its cache root, which BasicRenderer's caches share
    PRIVATE
        Boost::container_hash
        Tracy::TracyClient
        flecs::flecs_static
        lz4::lz4
        meshoptimizer
        Microsoft::DirectX-Headers
        nlohmann_json::nlohmann_json
        ${BASICRENDERER_SPDLOG_TARGET}
        BasicTelemetry::Core
        TBB::tbb
        bcrypt.lib
)

# oneTBB headers with vcpkg's import library: see the note at the top of CLodCacheTool/CMakeLists.txt (TaskSchedulerManager).
if(BASICRENDERER_VCPKG_TBB12_LIBRARY)
    target_link_libraries(CLodBrSupport PUBLIC "${BASICRENDERER_VCPKG_TBB12_LIBRARY}")
endif()

add_executable(CLodEvalTests "tests/CLodEvalTests.cpp")
target_link_libraries(CLodEvalTests PRIVATE CLodEvalCore CLodBuildCore CLodBrSupport KTX::ktx)  # the tests write KTX2 sources
target_include_directories(CLodEvalTests PRIVATE "${BR_ROOT}/include")
set_target_properties(CLodEvalTests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(CLodEvalTests PRIVATE NOMINMAX _UNICODE UNICODE)
if(MSVC)
    target_compile_options(CLodEvalTests PRIVATE /Zc:preprocessor /EHsc /bigobj)
endif()
# One ctest test per test (CLodEvalTests --test <name>), each its own process, so ctest -j runs them in parallel: they are
# single-threaded where they spend their time (CLodEval's analyzers). CLodEvalTests.List fails when this list and the
# executable's (tests/CLodEvalTests.cpp, kTests) disagree.
set(CLOD_EVAL_TEST_NAMES
    TestImageKernels
    TestVoxelSurfaceTrace
    TestCompare
    TestResultsRoundTrip
    TestBadInputsAreErrors
    TestTriangleHierarchy
    TestNormalQuality
    TestAppearanceMeasure
    TestAppearanceCuts
    TestVoxelHierarchy
    TestVoxelFork
    TestLeafGeometryHash
    TestValidationFlags
    TestReplacementVerticesOffAndDeterminism
    TestReplacementVerticesOnPlane
    TestReplacementVerticesOnGrooves
    TestOptimalOffAndDeterminism
    TestOptimalOnRoughPanels
    TestErrorChannelsOffAndWeightZero
    TestErrorChannelsMonotone
    TestAppearanceDelaysMisShadedLevels
    TestTopologyOffAndDeterminism
    TestTopologyOnFacetedDome
    TestSloppyLastResort
    TestTopologyTextureCheck
    TestUpdateUvTransfer
    TestOptimalTopology
    TestTopologyTextureChartsAndTexels
    TestTextureChannel
    TestSourceTextures
    TestSourceTexturesKtx2
    TestTextureColor
    TestTopologyTextureColor
    TestUvRemapBlock
    TestTextureRemap
    TestUvRemapRegions
    TestTextureRemapRegions
    TestNormalSpreadBlock
    TestNormalSpread)
# The generator it links needs oneTBB's DLL, which is synced to the runtime root.
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_clod_eval_test_runtime "${BASICRENDERER_TEST_RUNTIME_DIR}")
else()
    set(_clod_eval_test_runtime "${CMAKE_BINARY_DIR}/BasicRenderer")
endif()
string(REPLACE ";" "," _clod_eval_test_list "${CLOD_EVAL_TEST_NAMES}")
add_test(NAME CLodEvalTests.List COMMAND CLodEvalTests --check-list "${_clod_eval_test_list}")
set(_clod_eval_tests CLodEvalTests.List)
foreach(_name IN LISTS CLOD_EVAL_TEST_NAMES)
    add_test(NAME CLodEvalTests.${_name} COMMAND CLodEvalTests --test ${_name})
    list(APPEND _clod_eval_tests CLodEvalTests.${_name})
endforeach()
set_tests_properties(${_clod_eval_tests} PROPERTIES
    LABELS CLodEval
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_clod_eval_test_runtime}")
