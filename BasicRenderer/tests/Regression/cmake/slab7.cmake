# Round 7 of the 2026-12-26 review, area slab. As BasicRenderer/BasicRenderer/tests/Regression/cmake/slab6.cmake, with ORGMaterials::Core for the
# registered kinds' dispatch and the generated program (as SlabKindGenericGpuTests and MaterialsCodegenGpuTests). GPU tests on WARP; unset
# BR_GPU_TESTS_WARP to run them on the hardware adapter.
if(WIN32)
    set(_slab7_br "${BR_REGRESSION_ROOT}")
    set(_slab7_tests "${_slab7_br}/BasicRenderer/tests/Regression")
    set(_slab7_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    foreach(_name coated_transmission thin_glass_throughput)
        set(_target "Regression_slab7_${_name}")
        add_executable(${_target} "${_slab7_tests}/slab7_${_name}.cpp")
        target_link_libraries(${_target} PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_target} PRIVATE "${_slab7_br}/BasicRenderer/tests" "${_slab7_br}/BasicRenderer/include")
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "SLAB_COATED_TRANSMISSION_SHADER=L\"${_slab7_tests}/slab7_coated_transmission.hlsl\""
            "SLAB_THIN_GLASS_SHADER=L\"${_slab7_tests}/slab7_thin_glass_throughput.hlsl\""
            "MATERIALS_CODEGEN_DATA_DIR=L\"${_slab7_br}/BasicRenderer/tests/data/MaterialsCodegen\""
            "GPU_TEST_INCLUDE_DIR=L\"${_slab7_output}\"")
        if(MSVC)
            target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
        endif()
        # The staged module shaders are made when BasicRenderer builds.
        add_dependencies(${_target} BasicRenderer)
        add_test(NAME ${_target} COMMAND ${_target})
        set_tests_properties(${_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 120)
        # dxcompiler.dll is in the renderer's runtime directory.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_slab7_output}")
        endif()
    endforeach()
endif()
