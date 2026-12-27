# Round 8 of the 2026-12-26 review, area shadows.
# - Regression_shadows8_dynamic_clip_radius: modelled on Regression_vsm_Setup in BasicRenderer/BasicRenderer/tests/Regression/cmake/vsm.cmake.
# - Regression_shadows8_negative_bias: modelled on Regression_vsm7_sun_displacement_fade in vsm7.cmake, same folder. WARP.
if(WIN32)
    set(_shadows8_br "${BR_REGRESSION_ROOT}/BasicRenderer")
    set(_shadows8_module "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows")
    set(_shadows8_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    set(_shadows8_stage "${CMAKE_CURRENT_BINARY_DIR}/review8_shadows_shaders")
    configure_file("${_shadows8_module}/shaders/vsmClipmap.hlsli" "${_shadows8_stage}/VsmShaders/vsmClipmap.hlsli" COPYONLY)

    add_executable(Regression_shadows8_dynamic_clip_radius "${_shadows8_module}/tests/Regression/shadows8_dynamic_clip_radius.cpp")
    target_link_libraries(Regression_shadows8_dynamic_clip_radius PRIVATE ORGVirtualShadows::Core BasicRenderer Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_shadows8_dynamic_clip_radius PRIVATE "${_shadows8_module}/src")
    target_compile_features(Regression_shadows8_dynamic_clip_radius PRIVATE cxx_std_23)

    add_executable(Regression_shadows8_negative_bias "${_shadows8_br}/tests/Regression/shadows8_negative_bias_gpu.cpp")
    target_link_libraries(Regression_shadows8_negative_bias PRIVATE ORGVirtualShadows::Core BasicRenderer Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_shadows8_negative_bias PRIVATE
        "${_shadows8_br}/src"
        "${_shadows8_br}/tests"
        "${_shadows8_br}/tests/Regression") # limits_args_kernel.h
    target_compile_definitions(Regression_shadows8_negative_bias PRIVATE "STAGED_SHADERS_DIR=L\"${_shadows8_stage}\"")
    if(MSVC)
        target_compile_options(Regression_shadows8_dynamic_clip_radius PRIVATE /Zc:preprocessor /EHsc)
        target_compile_options(Regression_shadows8_negative_bias PRIVATE /std:c++latest)
    else()
        set_target_properties(Regression_shadows8_negative_bias PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
    endif()

    foreach(_target Regression_shadows8_dynamic_clip_radius Regression_shadows8_negative_bias)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        add_test(NAME ${_target} COMMAND ${_target})
        set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
        # The renderer's DLLs, dxcompiler.dll among them.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_shadows8_output}")
        endif()
    endforeach()
    set_tests_properties(Regression_shadows8_negative_bias PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
endif()
