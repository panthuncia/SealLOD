# Round 6 of the 2026-12-26 review, area slab. GPU test on WARP; unset BR_GPU_TESTS_WARP to run it on the hardware adapter.
if(WIN32)
    set(_slab_br "${BR_REGRESSION_ROOT}")
    set(_slab_tests "${_slab_br}/BasicRenderer/tests/Regression")
    set(_slab_output "${CMAKE_BINARY_DIR}/BasicRenderer")

    add_executable(Regression_slab6_simple_projection "${_slab_tests}/slab6_simple_projection.cpp")
    target_link_libraries(Regression_slab6_simple_projection PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    # SlabGpuHarness.h and the renderer's headers it includes.
    target_include_directories(Regression_slab6_simple_projection PRIVATE "${_slab_br}/BasicRenderer/tests" "${_slab_br}/BasicRenderer/include")
    target_compile_features(Regression_slab6_simple_projection PRIVATE cxx_std_23)
    target_compile_definitions(Regression_slab6_simple_projection PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_SIMPLE_PROJECTION_SHADER=L\"${_slab_tests}/slab6_simple_projection.hlsl\""
        "GPU_TEST_INCLUDE_DIR=L\"${_slab_output}\"")
    # The staged module shaders are made when BasicRenderer builds.
    add_dependencies(Regression_slab6_simple_projection BasicRenderer)
    add_test(NAME Regression_slab6_simple_projection COMMAND Regression_slab6_simple_projection)
    set_tests_properties(Regression_slab6_simple_projection PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 120)
    # dxcompiler.dll is in the renderer's runtime directory.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_slab6_simple_projection PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_slab6_simple_projection PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_slab_output}")
    endif()
endif()
