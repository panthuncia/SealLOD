# Regression tests of the 2026-12-26 review, area stoter (stochastic lighting and terrain).
# Modelled on BasicRenderer/BasicRenderer/CMakeLists.txt: ModulePublicationTests (F1) and RenderingModuleGpuTests (F2, F3), with
# the runtime directory handling of its "_basicrenderer_runtime_tests" block and of SARP's CMakeLists.txt.

set(_regression_stoter_br "${BR_REGRESSION_ROOT}")

# F1: CPU, no device.
add_executable(Regression_stoter_TerrainState "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/stoter_TerrainState.cpp")
target_link_libraries(Regression_stoter_TerrainState PRIVATE BasicRenderer ORGTerrain::Terrain)
target_include_directories(Regression_stoter_TerrainState PRIVATE "${_regression_stoter_br}/BasicRenderer/src")
target_compile_features(Regression_stoter_TerrainState PRIVATE cxx_std_23)
add_test(NAME Regression_stoter_F1_LateNormalMapChannels COMMAND Regression_stoter_TerrainState)
set(_regression_stoter_tests Regression_stoter_F1_LateNormalMapChannels)

# F2 and F3: one small compute dispatch at a time on the GPU (WARP with BR_GPU_TESTS_WARP=1), over the staged shaders.
if(WIN32)
    set(_regression_stoter_stochastic "${_regression_stoter_br}/Plugins/StochasticLighting/tests/Regression")
    add_executable(Regression_stoter_StochasticGpu "${_regression_stoter_stochastic}/stoter_StochasticGpu.cpp")
    target_link_libraries(Regression_stoter_StochasticGpu PRIVATE ORGStochasticLighting::StochasticLighting Microsoft::DirectX-Headers d3d12 dxgi)
    # SlabGpuHarness.h, and the renderer's headers it includes.
    target_include_directories(Regression_stoter_StochasticGpu PRIVATE "${_regression_stoter_br}/BasicRenderer/tests" "${_regression_stoter_br}/BasicRenderer/include")
    target_compile_features(Regression_stoter_StochasticGpu PRIVATE cxx_std_23)
    target_compile_definitions(Regression_stoter_StochasticGpu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "STOTER_TRACE_ARGS_SHADER=L\"${_regression_stoter_stochastic}/stoter_trace_args.hlsl\""
        "STOTER_SEQUENCE_SHADER=L\"${_regression_stoter_stochastic}/stoter_sequence.hlsl\""
        "GPU_TEST_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
        # The module ABI headers as the VSM stages them.
        "MODULE_ABI_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}/VsmShaders\"")
    # The staged shaders are made when BasicRenderer builds.
    add_dependencies(Regression_stoter_StochasticGpu BasicRenderer)
    add_test(NAME Regression_stoter_F2_TraceDispatchLimit COMMAND Regression_stoter_StochasticGpu F2)
    add_test(NAME Regression_stoter_F3_SequencePrecision COMMAND Regression_stoter_StochasticGpu F3)
    list(APPEND _regression_stoter_tests Regression_stoter_F2_TraceDispatchLimit Regression_stoter_F3_SequencePrecision)
endif()

set_tests_properties(${_regression_stoter_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32 AND BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${_regression_stoter_tests} PROPERTIES
        WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
# The renderer's DLLs.
set_tests_properties(Regression_stoter_F1_LateNormalMapChannels PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
