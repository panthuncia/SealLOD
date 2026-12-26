# Review round 7, area vsm. Modelled on Regression_vsm_Kernels in BasicRenderer/BasicRenderer/tests/Regression/cmake/vsm.cmake.
if(WIN32)
    set(_regression_vsm7_br "${BR_REGRESSION_ROOT}/BasicRenderer")
    set(_regression_vsm7_module "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows")
    set(_regression_vsm7_output "${CMAKE_BINARY_DIR}/BasicRenderer") # BASICRENDERER_OUTPUT_ROOT there

    add_executable(Regression_vsm7_invalidate_wrap_seam "${_regression_vsm7_module}/tests/Regression/vsm7_invalidate_wrap_seam_gpu.cpp")
    target_link_libraries(Regression_vsm7_invalidate_wrap_seam PRIVATE ORGVirtualShadows::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_vsm7_invalidate_wrap_seam PRIVATE "${_regression_vsm7_br}/tests" "${_regression_vsm7_br}/include")
    target_compile_features(Regression_vsm7_invalidate_wrap_seam PRIVATE cxx_std_23)
    target_compile_definitions(Regression_vsm7_invalidate_wrap_seam PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "VSM_REVIEW_SHADER=L\"${_regression_vsm7_module}/tests/Regression/vsm7_invalidate_wrap_seam_test.hlsl\""
        "VSM_REVIEW_STUB_DIR=L\"${_regression_vsm7_module}/tests/Regression/vsm_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${_regression_vsm7_output}\""
        "MODULE_ABI_INCLUDE_DIR=L\"${_regression_vsm7_output}/VsmShaders\"")
    # It compiles the staged VsmShaders/, which building BasicRenderer copies.
    add_dependencies(Regression_vsm7_invalidate_wrap_seam BasicRenderer)
    add_test(NAME Regression_vsm7_invalidate_wrap_seam COMMAND Regression_vsm7_invalidate_wrap_seam)
    set_tests_properties(Regression_vsm7_invalidate_wrap_seam PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1"
        SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_vsm7_invalidate_wrap_seam PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_vsm7_invalidate_wrap_seam PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_vsm7_output}")
    endif()
endif()

# Kernels cut from the production shaders, modelled on drows_shadows.cmake; links BasicRenderer as Regression_vsm_Setup does.
if(WIN32)
    set(_regression_vsm7_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")
    set(_regression_vsm7_stage "${CMAKE_CURRENT_BINARY_DIR}/regression_vsm7_shaders")
    configure_file("${_regression_vsm7_module}/shaders/vsmClipmap.hlsli" "${_regression_vsm7_stage}/VsmShaders/vsmClipmap.hlsli" COPYONLY)

    add_executable(Regression_vsm7_sun_displacement_fade "${_regression_vsm7_br}/tests/Regression/vsm7_sun_displacement_fade_gpu.cpp")
    target_link_libraries(Regression_vsm7_sun_displacement_fade PRIVATE BasicRenderer Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_vsm7_sun_displacement_fade PRIVATE
        "${_regression_vsm7_br}/src"
        "${_regression_vsm7_br}/tests"
        "${_regression_vsm7_br}/tests/Regression" # limits_args_kernel.h
        "${_regression_vsm7_clod}/tests/Regression") # vsm6_shader_text.h
    if(MSVC)
        target_compile_options(Regression_vsm7_sun_displacement_fade PRIVATE /std:c++latest)
    else()
        set_target_properties(Regression_vsm7_sun_displacement_fade PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
    endif()
    target_compile_definitions(Regression_vsm7_sun_displacement_fade PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "STAGED_SHADERS_DIR=L\"${_regression_vsm7_stage}\""
        "CLOD_SCENE_TYPES=\"${_regression_vsm7_clod}/shaders/include/clodSceneTypes.hlsli\""
        "CLOD_REYES_TRANSITION=\"${_regression_vsm7_clod}/shaders/include/clodReyesTransition.hlsli\"")
    add_test(NAME Regression_vsm7_sun_displacement_fade COMMAND Regression_vsm7_sun_displacement_fade)
    set_tests_properties(Regression_vsm7_sun_displacement_fade PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1"
        SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_vsm7_sun_displacement_fade PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_vsm7_sun_displacement_fade PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_vsm7_output}")
    endif()
endif()
