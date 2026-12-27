# Round 8 of the 2026-12-26 review, area slab. As BasicRenderer/BasicRenderer/tests/Regression/cmake/slab7.cmake, with ORGMaterials::Core for the
# registered kinds' dispatch and the generated program (as SlabKindGenericGpuTests and MaterialsCodegenGpuTests). GPU tests on WARP; unset
# BR_GPU_TESTS_WARP to run them on the hardware adapter.
if(WIN32)
    set(_slab8_br "${BR_REGRESSION_ROOT}")
    set(_slab8_tests "${_slab8_br}/BasicRenderer/tests/Regression")
    set(_slab8_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    foreach(_name coated_rough_transmission)
        set(_target "Regression_slab8_${_name}")
        add_executable(${_target} "${_slab8_tests}/slab8_${_name}.cpp")
        target_link_libraries(${_target} PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_target} PRIVATE "${_slab8_br}/BasicRenderer/tests" "${_slab8_br}/BasicRenderer/include")
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "SLAB_COATED_ROUGH_TRANSMISSION_SHADER=L\"${_slab8_tests}/slab8_coated_rough_transmission.hlsl\""
            "GPU_TEST_INCLUDE_DIR=L\"${_slab8_output}\"")
        if(MSVC)
            target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
        endif()
        # The staged module shaders are made when BasicRenderer builds.
        add_dependencies(${_target} BasicRenderer)
        add_test(NAME ${_target} COMMAND ${_target})
        set_tests_properties(${_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        # dxcompiler.dll is in the renderer's runtime directory.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_slab8_output}")
        endif()
    endforeach()
endif()
