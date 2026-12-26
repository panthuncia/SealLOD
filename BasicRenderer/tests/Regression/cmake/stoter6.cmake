# Tests of the 2026-12-26 review, round 6, area stoter (stochastic lighting and terrain). Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/{pshader,pfiles}.cmake and, for the terrain
# host stub, RenderingModuleGpuTests in BasicRenderer/BasicRenderer/CMakeLists.txt.
set(_regression_stoter6_br "${BR_REGRESSION_ROOT}")
set(_regression_stoter6_output "${CMAKE_BINARY_DIR}/BasicRenderer")
set(_regression_stoter6_all "")

# F2, F3 and F5: GPU, WARP by default; unset BR_GPU_TESTS_WARP to run on the hardware adapter.
if(WIN32)
    set(_regression_stoter6_tests "${_regression_stoter6_br}/BasicRenderer/tests/Regression")
    set(_regression_stoter6_regression "${_regression_stoter6_br}/BasicRenderer/tests/Regression")
    add_executable(Regression_stoter6_gpu "${_regression_stoter6_tests}/stoter6_gpu.cpp")
    target_link_libraries(Regression_stoter6_gpu PRIVATE ORGTerrain::Terrain Microsoft::DirectX-Headers d3d12 dxgi)
    # pshader_support.h, SlabGpuHarness.h and the renderer's headers it includes.
    target_include_directories(Regression_stoter6_gpu PRIVATE "${_regression_stoter6_regression}" "${_regression_stoter6_br}/BasicRenderer/tests"
        "${_regression_stoter6_br}/BasicRenderer/include")
    target_compile_features(Regression_stoter6_gpu PRIVATE cxx_std_23)
    target_compile_definitions(Regression_stoter6_gpu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "STOTER_RVT_SHADER=L\"${_regression_stoter6_tests}/stoter6_rvt.hlsl\""
        "PSHADER_STOCHASTIC_SHADER=L\"${_regression_stoter6_regression}/pshader_stochastic.hlsl\""
        "PSHADER_TEST_DIR=L\"${_regression_stoter6_regression}\""
        "PSHADER_DATA_DIR=L\"${_regression_stoter6_br}/BasicRenderer/tests/data\""
        "PSHADER_BR_SHADERS_DIR=L\"${_regression_stoter6_br}/BasicRenderer/shaders\""
        "TERRAIN_HOST_STUB_DIR=L\"${_regression_stoter6_br}/BasicRenderer/tests/data/terrain_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${_regression_stoter6_output}\""
        "MODULE_ABI_INCLUDE_DIR=L\"${_regression_stoter6_output}/VsmShaders\""
        "HAIR_INCLUDE_DIR=L\"${_regression_stoter6_br}/Plugins/Hair/include\"")
    # The staged module shaders are made when BasicRenderer builds.
    add_dependencies(Regression_stoter6_gpu BasicRenderer)
    add_test(NAME Regression_stoter6_F2_height_window COMMAND Regression_stoter6_gpu window)
    add_test(NAME Regression_stoter6_F3_mip_offset COMMAND Regression_stoter6_gpu mipoffset)
    add_test(NAME Regression_stoter6_F5_sequence COMMAND Regression_stoter6_gpu sequence)
    list(APPEND _regression_stoter6_all Regression_stoter6_F2_height_window Regression_stoter6_F3_mip_offset Regression_stoter6_F5_sequence)
    set_tests_properties(${_regression_stoter6_all} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
endif()

if(_regression_stoter6_all)
    set_tests_properties(${_regression_stoter6_all} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    # dxcompiler.dll and the renderer's DLLs.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression_stoter6_all} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(${_regression_stoter6_all} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_stoter6_output}")
    endif()
endif()
