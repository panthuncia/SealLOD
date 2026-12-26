# Tests of the open defect rows, area tools.
if(WIN32)
    set(_drows_tools_br "${BR_REGRESSION_ROOT}")
    set(_drows_tools_tests "${_drows_tools_br}/BasicRenderer/tests/Regression")

    # The shared header the shaders include under the hosts' "ORGModuleServices/" prefix.
    set(_drows_tools_stage "${CMAKE_CURRENT_BINARY_DIR}/regression_drows_tools_shaders")
    configure_file("${_drows_tools_br}/ORGModuleServices/shaders/Modules/orgDispatch.hlsli"
        "${_drows_tools_stage}/ORGModuleServices/Modules/orgDispatch.hlsli" COPYONLY)

    # GPU test on WARP; unset BR_GPU_TESTS_WARP to run it on the hardware adapter.
    add_executable(Regression_dw220_subsurface_frame_stamp "${_drows_tools_tests}/dw220_subsurface_frame_stamp.cpp")
    target_link_libraries(Regression_dw220_subsurface_frame_stamp PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    # SlabGpuHarness.h and the renderer's headers it includes.
    target_include_directories(Regression_dw220_subsurface_frame_stamp PRIVATE "${_drows_tools_br}/BasicRenderer/tests"
        "${_drows_tools_br}/BasicRenderer/include")
    target_compile_features(Regression_dw220_subsurface_frame_stamp PRIVATE cxx_std_23)
    target_compile_definitions(Regression_dw220_subsurface_frame_stamp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "DW220_SHADER=L\"${_drows_tools_tests}/dw220_subsurface_frame_stamp.hlsl\""
        "DW220_BR_SHADERS_DIR=L\"${_drows_tools_br}/BasicRenderer/shaders\""
        "DW220_STAGE_DIR=L\"${_drows_tools_stage}\""
        "GPU_TEST_INCLUDE_DIR=L\"${CMAKE_BINARY_DIR}/BasicRenderer\"")
    # The staged module shaders are made when BasicRenderer builds.
    add_dependencies(Regression_dw220_subsurface_frame_stamp BasicRenderer)
    add_test(NAME Regression_dw220_subsurface_frame_stamp COMMAND Regression_dw220_subsurface_frame_stamp)
    set_tests_properties(Regression_dw220_subsurface_frame_stamp PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1"
        SKIP_RETURN_CODE 77 TIMEOUT 120)
    # dxcompiler.dll is in the renderer's runtime directory.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_dw220_subsurface_frame_stamp PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_dw220_subsurface_frame_stamp PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endif()
