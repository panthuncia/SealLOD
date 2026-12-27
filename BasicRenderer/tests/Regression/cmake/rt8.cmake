# Round 8 of the 2026-12-26 review, area rt. Modelled on Regression_drows' dw220 (BasicRenderer/BasicRenderer/tests/Regression/cmake/drows_tools.cmake).
# GPU test on WARP; unset BR_GPU_TESTS_WARP to run it on the hardware adapter. It creates no ray tracing object.
if(WIN32)
    set(_rt8_br "${BR_REGRESSION_ROOT}")
    set(_rt8_tests "${_rt8_br}/BasicRenderer/tests/Regression")
    set(_rt8_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    # The shared headers the shaders include under the "ORGModuleServices/" prefix.
    set(_rt8_stage "${CMAKE_BINARY_DIR}/review8_rt_shaders")
    file(COPY "${_rt8_br}/ORGModuleServices/shaders/Modules" DESTINATION "${_rt8_stage}/ORGModuleServices")

    set(_target Regression_rt8_F1_masked_transmission_cutoff)
    add_executable(${_target} "${_rt8_tests}/rt8_masked_transmission_cutoff.cpp")
    target_link_libraries(${_target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(${_target} PRIVATE "${_rt8_br}/BasicRenderer/tests" "${_rt8_br}/BasicRenderer/include")
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "RT8_SHADER=L\"${_rt8_tests}/rt8_masked_transmission_cutoff.hlsl\""
        "RT8_BR_SHADERS_DIR=L\"${_rt8_br}/BasicRenderer/shaders\""
        "RT8_STAGE_DIR=L\"${_rt8_stage}\""
        "GPU_TEST_INCLUDE_DIR=L\"${_rt8_output}\"")
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
    endif()
    # CLodShaders is staged when BasicRenderer builds.
    add_dependencies(${_target} BasicRenderer)
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
    # dxcompiler.dll is in the renderer's runtime directory.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_rt8_output}")
    endif()
endif()
